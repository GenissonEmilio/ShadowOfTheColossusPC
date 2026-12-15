package com.genisson.sotc;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.util.JsonReader;
import android.util.JsonToken;
import android.util.Log;

import java.io.BufferedWriter;
import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.DirectoryStream;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.UUID;
import java.util.regex.Pattern;

/** Imports a folder into an immutable, app-private copy used for the next game launch. */
final class TexturePack {
    static final String EXTRA_PACK_ID = "sotc_texture_pack_id";
    static final String MAP = "replacements.tsv";
    private static final String MANIFEST = "texture-map.json";
    private static final String SELECTION = "selected";
    private static final String DIRECTORY = DocumentsContract.Document.MIME_TYPE_DIR;
    private static final long MAX_PACK = 4L * 1024 * 1024 * 1024;
    private static final long DISK_RESERVE = 512L * 1024 * 1024;
    private static final long MAX_IMAGE = 64L * 1024 * 1024;
    private static final int MAX_MANIFEST = 4 * 1024 * 1024;
    private static final int MAX_IMAGES = 16_384;
    private static final int MAX_DOCUMENTS = 50_000;
    private static final int MAX_METADATA_CHARS = 4 * 1024 * 1024;
    private static final Pattern PACK_ID = Pattern.compile("pack-[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}");
    private static final Pattern TEXTURE_ID = Pattern.compile("[0-9A-Fa-f]{16}");
    private static final LinkOption NO_LINKS = LinkOption.NOFOLLOW_LINKS;

    interface Check { void run() throws IOException; }

    static final class LimitExceeded extends IOException {}
    static final class InvalidPack extends IOException {
        InvalidPack() { super("Invalid texture pack"); }
    }

    record Selection(String id, int images) {}

    static Path root(File filesDir) { return filesDir.toPath().resolve("texture-packs"); }

    static Path directory(Path root, String id) {
        if (id == null || !PACK_ID.matcher(id).matches()) return null;
        Path folder = root.resolve(id);
        return Files.isDirectory(folder, NO_LINKS) ? folder : null;
    }

    static Selection selected(Path root) {
        Path selected = root.resolve(SELECTION);
        try {
            if (!Files.isRegularFile(selected, NO_LINKS) || Files.size(selected) > 64) return null;
            String[] fields = new String(Files.readAllBytes(selected), StandardCharsets.US_ASCII).split("\n");
            if (fields.length != 2 || directory(root, fields[0]) == null) return null;
            int images = Integer.parseInt(fields[1]);
            return images > 0 && images <= MAX_IMAGES ? new Selection(fields[0], images) : null;
        } catch (IOException | NumberFormatException error) {
            return null;
        }
    }

    static Selection stage(ContentResolver resolver, Uri uri, Path root, Check check) throws IOException {
        Files.createDirectories(root);
        long budget = Math.min(MAX_PACK, root.toFile().getUsableSpace() - DISK_RESERVE);
        if (budget <= 0) throw new LimitExceeded();
        String id = "pack-" + UUID.randomUUID();
        Path target = Files.createDirectory(root.resolve(id));
        boolean complete = false;
        try {
            Documents source = new Documents(resolver, uri, check);
            Map<String, Document> top = source.children(source.rootId);
            Document manifest = top.get(MANIFEST);
            int count = manifest == null ? copyNamedImages(source, top, target, budget)
                    : copyMappedImages(source, manifest, target, budget);
            check.run();
            complete = true;
            return new Selection(id, count);
        } finally {
            if (!complete) removeCopy(target);
        }
    }

    static void select(Path root, Selection pack) throws IOException {
        if (directory(root, pack.id()) == null) throw new InvalidPack();
        Path pending = Files.createTempFile(root, "selection-", ".tmp");
        try {
            Files.write(pending, (pack.id() + "\n" + pack.images() + "\n").getBytes(StandardCharsets.US_ASCII));
            Files.move(pending, root.resolve(SELECTION), StandardCopyOption.ATOMIC_MOVE,
                    StandardCopyOption.REPLACE_EXISTING);
        } finally {
            Files.deleteIfExists(pending);
        }
    }

    static void clear(Path root) throws IOException {
        Files.deleteIfExists(root.resolve(SELECTION));
    }

    static void discard(Path root, Selection pack) {
        Path folder = directory(root, pack.id());
        if (folder != null) removeCopy(folder);
    }

    // Called only on the launcher's disk worker while the game is stopped.
    static void recover(Path root) {
        if (!Files.isDirectory(root, NO_LINKS)) return;
        Selection selected = selected(root);
        try (DirectoryStream<Path> entries = Files.newDirectoryStream(root)) {
            for (Path entry : entries) {
                String name = entry.getFileName().toString();
                if (PACK_ID.matcher(name).matches() && (selected == null || !name.equals(selected.id()))) {
                    removeCopy(entry);
                } else if (name.startsWith("selection-") && name.endsWith(".tmp")) {
                    Files.deleteIfExists(entry);
                }
            }
        } catch (IOException error) {
            Log.w("SOTC", "Could not remove unused texture pack data", error);
        }
    }

    private static void removeCopy(Path folder) {
        try {
            // All staged images have generated names and sit directly under the pack.
            if (Files.isDirectory(folder, NO_LINKS)) {
                try (DirectoryStream<Path> files = Files.newDirectoryStream(folder)) {
                    for (Path file : files) Files.deleteIfExists(file);
                }
            }
            Files.deleteIfExists(folder);
        } catch (IOException error) {
            Log.w("SOTC", "Could not remove an unused texture pack copy", error);
        }
    }

    private static int copyNamedImages(Documents source, Map<String, Document> top, Path target,
                                       long budget) throws IOException {
        Set<String> imported = new HashSet<>();
        for (var item : top.entrySet()) {
            String name = item.getKey();
            Document file = item.getValue();
            if (file.directory() || name.length() != 20 || extension(name) == null ||
                    !validId(name.substring(0, 16))) continue;
            String normalized = name.toLowerCase(Locale.ROOT);
            if (imported.size() >= MAX_IMAGES) throw new LimitExceeded();
            if (!imported.add(normalized)) throw new InvalidPack();
            budget -= copyImage(source, file, target.resolve(normalized), budget);
        }
        if (imported.isEmpty()) throw new InvalidPack();
        return imported.size();
    }

    private static int copyMappedImages(Documents source, Document manifest, Path target, long budget)
            throws IOException {
        if (manifest.directory() || manifest.size() > MAX_MANIFEST) throw new InvalidPack();
        Map<String, List<String>> entries;
        try (InputStream input = source.open(manifest); ByteArrayOutputStream bytes = new ByteArrayOutputStream()) {
            copy(input, bytes, MAX_MANIFEST, source.buffer, source.check);
            entries = readManifest(bytes.toByteArray());
        }
        Map<String, String> staged = new HashMap<>();
        try (BufferedWriter map = Files.newBufferedWriter(target.resolve(MAP), StandardCharsets.US_ASCII,
                                                          StandardOpenOption.CREATE_NEW)) {
            map.write("SOTC_TEXTURE_MAP_V1\n");
            for (var entry : entries.entrySet()) {
                for (String relative : entry.getValue()) {
                    String normalized = staged.get(relative);
                    if (normalized == null) {
                        normalized = entry.getKey() + extension(relative);
                        budget -= copyImage(source, source.findFile(relative), target.resolve(normalized), budget);
                        staged.put(relative, normalized);
                    }
                    map.write(entry.getKey());
                    map.write('\t');
                    map.write(normalized);
                    map.write('\n');
                }
            }
        }
        return staged.size();
    }

    static Map<String, List<String>> readManifest(byte[] bytes) throws IOException {
        if (bytes.length > MAX_MANIFEST) throw new LimitExceeded();
        var reader = new InputStreamReader(new ByteArrayInputStream(bytes),
                StandardCharsets.UTF_8.newDecoder());
        try (JsonReader json = new JsonReader(reader)) {
            Set<String> properties = new HashSet<>();
            Map<String, List<String>> textures = new LinkedHashMap<>();
            json.beginObject();
            int count = 0;
            while (json.hasNext()) {
                String key = json.nextName();
                if (!properties.add(key)) throw new InvalidPack();
                switch (key) {
                    case "version" -> {
                        if (json.peek() != JsonToken.NUMBER || !json.nextString().equals("1"))
                            throw new InvalidPack();
                    }
                    case "serial" -> {
                        if (!readString(json).equals("SCUS-97472")) throw new InvalidPack();
                    }
                    case "textures" -> {
                        json.beginObject();
                        while (json.hasNext()) {
                            String id = json.nextName().toLowerCase(Locale.ROOT);
                            if (!validId(id) || textures.containsKey(id)) throw new InvalidPack();
                            List<String> paths = new ArrayList<>(2);
                            if (json.peek() == JsonToken.BEGIN_ARRAY) {
                                json.beginArray();
                                while (json.hasNext() && paths.size() < 2) paths.add(readString(json));
                                if (json.hasNext()) throw new InvalidPack();
                                json.endArray();
                            } else {
                                paths.add(readString(json));
                            }
                            Set<String> formats = new HashSet<>(2);
                            if (paths.isEmpty()) throw new InvalidPack();
                            for (String path : paths) {
                                String format = extension(path);
                                if (!safeRelative(path) || format == null || !formats.add(format))
                                    throw new InvalidPack();
                            }
                            count += paths.size();
                            if (count > MAX_IMAGES) throw new LimitExceeded();
                            textures.put(id, paths);
                        }
                        json.endObject();
                    }
                    default -> throw new InvalidPack();
                }
            }
            json.endObject();
            if (json.peek() != JsonToken.END_DOCUMENT || properties.size() != 3 || textures.isEmpty())
                throw new InvalidPack();
            return textures;
        } catch (InvalidPack | LimitExceeded error) {
            throw error;
        } catch (IOException | IllegalStateException error) {
            throw new InvalidPack();
        }
    }

    private static String readString(JsonReader json) throws IOException {
        if (json.peek() != JsonToken.STRING) throw new InvalidPack();
        return json.nextString();
    }

    private static boolean validId(String id) {
        return TEXTURE_ID.matcher(id).matches() && !id.equals("0000000000000000");
    }

    static boolean safeRelative(String path) {
        if (path.length() > 1024 || !StandardCharsets.UTF_8.newEncoder().canEncode(path))
            return false;
        for (int offset = 0; offset < path.length(); offset++) {
            char c = path.charAt(offset);
            if (c < 32 || c == 127 || "\\:<>|?*\"".indexOf(c) >= 0) return false;
        }
        String[] segments = path.split("/", -1);
        if (segments.length > 24) return false;
        for (String segment : segments) {
            if (segment.isEmpty() || segment.endsWith(".") || segment.endsWith(" ")
                    || segment.getBytes(StandardCharsets.UTF_8).length > 255) return false;
        }
        return true;
    }

    private static String extension(String name) {
        if (name.length() < 5) return null;
        String suffix = name.substring(name.length() - 4).toLowerCase(Locale.ROOT);
        return suffix.equals(".png") || suffix.equals(".dds") ? suffix : null;
    }

    private static long copyImage(Documents source, Document image, Path destination,
                                  long budget) throws IOException {
        long limit = Math.min(MAX_IMAGE, budget);
        int headerLength = destination.toString().endsWith(".png") ? 33 : 128;
        if (limit < headerLength || image.size() > limit) throw new LimitExceeded();
        if (image.size() >= 0 && image.size() < headerLength) throw new InvalidPack();
        try (InputStream input = source.open(image);
             OutputStream output = Files.newOutputStream(destination, StandardOpenOption.CREATE_NEW)) {
            byte[] header = new byte[headerLength];
            int offset = 0;
            while (offset < header.length) {
                source.check.run();
                int count = input.read(header, offset, header.length - offset);
                if (count <= 0) throw new InvalidPack();
                offset += count;
            }
            if (!validImageHeader(header, headerLength == 33)) throw new InvalidPack();
            output.write(header);
            long size = headerLength + copy(input, output, limit - headerLength, source.buffer, source.check);
            if (image.size() >= 0 && size != image.size()) throw new InvalidPack();
            return size;
        }
    }

    static boolean validImageHeader(byte[] header, boolean png) {
        if (header.length < (png ? 33 : 128)) return false;
        ByteBuffer data = ByteBuffer.wrap(header).order(png ? ByteOrder.BIG_ENDIAN : ByteOrder.LITTLE_ENDIAN);
        if (png) {
            if (data.getLong(0) != 0x89504e470d0a1a0aL || data.getInt(8) != 13
                    || data.getInt(12) != 0x49484452) return false;
        } else if (data.getInt(0) != 0x20534444 || data.getInt(4) != 124 || data.getInt(76) != 32) {
            return false;
        }
        int width = data.getInt(16);
        int height = data.getInt(png ? 20 : 12);
        return width > 0 && width <= 4096 && height > 0 && height <= 4096;
    }

    private static long copy(InputStream input, OutputStream output, long limit, byte[] buffer,
                             Check check) throws IOException {
        long copied = 0;
        while (true) {
            check.run();
            int count = input.read(buffer);
            if (count < 0) return copied;
            if (count == 0) throw new IOException("Texture source returned no data");
            if (count > limit - copied) throw new LimitExceeded();
            output.write(buffer, 0, count);
            copied += count;
        }
    }

    private record Document(String id, boolean directory, long size) {}

    private static final class Documents {
        private final ContentResolver resolver;
        private final Uri tree;
        private final Check check;
        private final String rootId;
        private final Map<String, Map<String, Document>> cache = new HashMap<>();
        private final byte[] buffer = new byte[128 * 1024];
        private int count;
        private int metadataChars;

        Documents(ContentResolver resolver, Uri tree, Check check) throws InvalidPack {
            if (!ContentResolver.SCHEME_CONTENT.equals(tree.getScheme()) || !DocumentsContract.isTreeUri(tree))
                throw new InvalidPack();
            this.resolver = resolver;
            this.tree = tree;
            this.check = check;
            rootId = DocumentsContract.getTreeDocumentId(tree);
        }

        Map<String, Document> children(String id) throws IOException {
            Map<String, Document> entries = cache.get(id);
            if (entries != null) return entries;
            entries = new HashMap<>();
            Uri uri = DocumentsContract.buildChildDocumentsUriUsingTree(tree, id);
            String[] columns = {DocumentsContract.Document.COLUMN_DOCUMENT_ID,
                    DocumentsContract.Document.COLUMN_DISPLAY_NAME, DocumentsContract.Document.COLUMN_MIME_TYPE,
                    DocumentsContract.Document.COLUMN_SIZE};
            try (Cursor cursor = resolver.query(uri, columns, null, null, null)) {
                if (cursor == null) throw new IOException("Texture folder could not be listed");
                while (cursor.moveToNext()) {
                    check.run();
                    if (++count > MAX_DOCUMENTS) throw new LimitExceeded();
                    String documentId = cursor.getString(0);
                    String name = cursor.getString(1);
                    if (name == null || name.length() > 255 || documentId == null || documentId.length() > 4096)
                        continue;
                    metadataChars += name.length() + documentId.length();
                    if (metadataChars > MAX_METADATA_CHARS) throw new LimitExceeded();
                    boolean directory = DIRECTORY.equals(cursor.getString(2));
                    long size = cursor.isNull(3) ? -1 : cursor.getLong(3);
                    if (entries.putIfAbsent(name, new Document(documentId, directory, size)) != null)
                        throw new InvalidPack();
                }
            }
            cache.put(id, entries);
            return entries;
        }

        Document findFile(String relative) throws IOException {
            String parent = rootId;
            String[] segments = relative.split("/");
            for (int index = 0; index < segments.length; index++) {
                boolean directory = index + 1 < segments.length;
                Document child = children(parent).get(segments[index]);
                if (child == null || child.directory() != directory) throw new InvalidPack();
                if (!directory) return child;
                parent = child.id();
            }
            throw new InvalidPack();
        }

        InputStream open(Document file) throws IOException {
            check.run();
            InputStream input = resolver.openInputStream(DocumentsContract.buildDocumentUriUsingTree(tree, file.id()));
            if (input == null) throw new IOException("Texture file could not be opened");
            return input;
        }
    }
}
