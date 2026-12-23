package com.genisson.sotc;

import java.io.EOFException;
import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.channels.ReadableByteChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HashSet;
import java.util.Locale;
import java.util.Set;

/** Bounded ISO9660 extraction of the user's disc; no external storage permission. */
public final class DiscImageImporter {
    public static final String BOOT_FILE = "SCUS_974.72";
    static final long MAX_IMAGE_BYTES = 8L * 1024 * 1024 * 1024;
    private static final int SECTOR = 2048;
    public interface Progress { void update(long bytes, int files) throws IOException; }
    static final class SizeLimitExceeded extends IOException {
        SizeLimitExceeded() { super("O conteúdo do disco excede o limite."); }
    }
    private record Extent(long sector, long size) {}
    private final FileChannel image;
    private final long imageStart;
    private final long imageLength;
    private final long outputLimit;
    private final File root;
    private final Progress progress;
    private final byte[] buffer = new byte[256 * 1024];
    private final Set<String> entries = new HashSet<>();
    private long copied;
    private int files;

    private DiscImageImporter(FileChannel image, long imageStart, long imageLength,
                              long outputLimit, File root, Progress progress) {
        this.image = image;
        this.imageStart = imageStart;
        this.imageLength = imageLength;
        this.outputLimit = outputLimit;
        this.root = root;
        this.progress = progress;
    }

    static boolean canReadDirectly(FileChannel channel, long length) {
        if (length < 0) return false;
        try {
            channel.position();
            return true;
        } catch (IOException error) {
            return false;
        }
    }

    /** Stages a provider stream with no reliable random access in a private temporary file. */
    static void stage(ReadableByteChannel input, long length, long limit, File copy,
                      Progress progress) throws IOException {
        long maximum = Math.min(limit, MAX_IMAGE_BYTES);
        if (maximum <= 0 || length > maximum) throw new SizeLimitExceeded();
        checkCancelled();
        ByteBuffer block = ByteBuffer.allocate(256 * 1024);
        long copied = 0;
        try (OutputStream output = Files.newOutputStream(copy.toPath(), StandardOpenOption.CREATE_NEW)) {
            while (length < 0 || copied < length) {
                checkCancelled();
                block.clear();
                if (length >= 0) block.limit((int) Math.min(block.capacity(), length - copied));
                int count = input.read(block);
                if (count < 0) break;
                if (count == 0) throw new IOException("Não foi possível ler a imagem ISO.");
                if (count > maximum - copied) throw new SizeLimitExceeded();
                output.write(block.array(), 0, count);
                copied += count;
                if (progress != null) progress.update(copied, 0);
            }
        }
        if (length >= 0 && copied != length) throw new EOFException("Imagem ISO incompleta.");
    }

    public static File extract(File iso, File destination, String expectedBootHash,
                               Progress progress) throws IOException {
        return extract(iso, destination, expectedBootHash, MAX_IMAGE_BYTES, progress);
    }

    static File extract(File iso, File destination, String expectedBootHash,
                        long outputLimit, Progress progress) throws IOException {
        try (FileChannel image = FileChannel.open(iso.toPath())) {
            return extract(image, 0, image.size(), destination, expectedBootHash, outputLimit, progress);
        }
    }

    /** Extracts an asset range from a seekable channel owned by the caller. */
    static File extract(FileChannel image, long start, long length, File destination,
                        String expectedBootHash, long outputLimit, Progress progress) throws IOException {
        checkCancelled();
        if (destination.exists()) throw new IOException("A pasta de destino já existe.");
        if (length > MAX_IMAGE_BYTES || outputLimit <= 0) throw new SizeLimitExceeded();
        long available = image.size();
        if (start < 0 || start > available || length < 17L * SECTOR || length > available - start) {
            throw new IOException("Imagem ISO incompleta.");
        }
        DiscImageImporter importer = new DiscImageImporter(image, start, length,
                Math.min(outputLimit, MAX_IMAGE_BYTES), destination, progress);
        Extent directory = importer.rootDirectory();
        Files.createDirectory(destination.toPath());
        importer.directory(directory, "", 0);
        for (String name : new String[] { BOOT_FILE, "KERNEL.XFF", "MANAGER.XFF", "GAMECORE.XFF" }) {
            if (!new File(destination, name).isFile()) {
                throw new IOException("Use a edição americana de PS2 SCUS-97472. Falta: " + name);
            }
        }
        File boot = new File(destination, BOOT_FILE);
        try (RandomAccessFile executable = new RandomAccessFile(boot, "r")) {
            if (executable.length() < 4 || executable.readInt() != 0x7f454c46) {
                throw new IOException("O executável do disco não é um ELF válido.");
            }
        }
        if (expectedBootHash != null && !expectedBootHash.isEmpty()
                && !sha256(boot).equalsIgnoreCase(expectedBootHash)) {
            throw new IOException("Esta edição do disco difere da compilação instalada.");
        }
        return destination;
    }

    private void readFully(long offset, byte[] bytes, int count) throws IOException {
        ByteBuffer target = ByteBuffer.wrap(bytes, 0, count);
        long start = imageStart + offset;
        while (target.hasRemaining()) {
            checkCancelled();
            if (image.read(target, start + target.position()) <= 0) {
                throw new EOFException("Imagem ISO incompleta.");
            }
        }
    }

    private Extent rootDirectory() throws IOException {
        byte[] descriptor = new byte[SECTOR];
        for (int sector = 16; sector < 80; sector++) {
            if ((sector + 1L) * SECTOR > imageLength) break;
            readFully((long) sector * SECTOR, descriptor, SECTOR);
            if (!new String(descriptor, 1, 5, StandardCharsets.US_ASCII).equals("CD001")
                    || descriptor[6] != 1) throw new IOException("Use uma imagem ISO9660 de PS2.");
            int type = descriptor[0] & 255;
            if (type == 255) break;
            if (type == 1) return extent(descriptor, 156);
        }
        throw new IOException("Diretório ISO9660 não encontrado.");
    }

    private Extent extent(byte[] record, int offset) throws IOException {
        long sector = little32(record, offset + 2);
        long size = little32(record, offset + 10);
        if (sector * SECTOR > imageLength || size > imageLength - sector * SECTOR) {
            throw new IOException("O disco contém um arquivo incompleto ou inválido.");
        }
        return new Extent(sector, size);
    }

    private void directory(Extent directory, String relative, int depth) throws IOException {
        if (depth > 12 || directory.size > 32 * 1024 * 1024L) {
            throw new IOException("Estrutura de diretórios inválida.");
        }
        byte[] block = new byte[SECTOR];
        for (long base = 0; base < directory.size; base += SECTOR) {
            checkCancelled();
            int available = (int) Math.min(SECTOR, directory.size - base);
            readFully(directory.sector * SECTOR + base, block, available);
            for (int offset = 0; offset < available;) {
                int length = block[offset] & 255;
                if (length == 0) break;
                if (length < 34 || length > available - offset) throw new IOException("Registro ISO inválido.");
                int nameLength = block[offset + 32] & 255;
                if (nameLength == 0 || nameLength > length - 33) throw new IOException("Nome ISO inválido.");
                int special = block[offset + 33] & 255;
                if (!(nameLength == 1 && special <= 1)) {
                    String name = new String(block, offset + 33, nameLength, StandardCharsets.US_ASCII);
                    int version = name.indexOf(';');
                    if (version >= 0) name = name.substring(0, version);
                    if (name.endsWith(".")) name = name.substring(0, name.length() - 1);
                    if (!name.matches("[A-Za-z0-9_.$-]+") || name.equals(".") || name.equals("..")) {
                        throw new IOException("Nome inseguro no disco.");
                    }
                    String path = relative + name;
                    if (!entries.add(path.toUpperCase(Locale.ROOT)) || entries.size() > 100000) {
                        throw new IOException("Diretórios duplicados ou excessivos no disco.");
                    }
                    Extent item = extent(block, offset);
                    int flags = block[offset + 25] & 255;
                    if ((flags & 128) != 0) throw new IOException("Arquivo ISO com múltiplas extensões não suportado.");
                    File target = new File(root, path);
                    if (!target.getCanonicalPath().startsWith(root.getCanonicalPath() + File.separator)) {
                        throw new IOException("Arquivo fora da pasta do jogo.");
                    }
                    if ((flags & 2) != 0) {
                        Files.createDirectory(target.toPath());
                        directory(item, path + File.separator, depth + 1);
                    } else {
                        file(item, target);
                    }
                }
                offset += length;
            }
        }
    }

    private void file(Extent item, File target) throws IOException {
        if (item.size > outputLimit - copied) throw new SizeLimitExceeded();
        long position = item.sector * SECTOR;
        try (OutputStream output = Files.newOutputStream(target.toPath())) {
            long left = item.size;
            while (left > 0) {
                int count = (int) Math.min(buffer.length, left);
                readFully(position, buffer, count);
                output.write(buffer, 0, count);
                position += count;
                copied += count;
                left -= count;
                if (progress != null) progress.update(copied, files);
            }
        }
        files++;
    }

    private static void checkCancelled() throws IOException {
        if (Thread.currentThread().isInterrupted()) throw new IOException("Importação cancelada.");
    }
    private static long little32(byte[] bytes, int offset) {
        return (bytes[offset] & 255L) | (bytes[offset + 1] & 255L) << 8
                | (bytes[offset + 2] & 255L) << 16 | (bytes[offset + 3] & 255L) << 24;
    }
    public static String sha256(File file) throws IOException {
        try {
            MessageDigest digest = MessageDigest.getInstance("SHA-256");
            byte[] block = new byte[256 * 1024];
            try (var stream = Files.newInputStream(file.toPath())) {
                int count;
                while ((count = stream.read(block)) != -1) {
                    checkCancelled();
                    digest.update(block, 0, count);
                }
            }
            StringBuilder text = new StringBuilder(64);
            for (byte value : digest.digest()) text.append(String.format(Locale.ROOT, "%02x", value & 255));
            return text.toString();
        } catch (NoSuchAlgorithmException error) { throw new AssertionError(error); }
    }
}
