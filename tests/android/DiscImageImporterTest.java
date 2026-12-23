package com.genisson.sotc;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.channels.Channels;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

public final class DiscImageImporterTest {
    private static final String BOOT_HASH = "3bdbb4fe8397cd2b842430b39ccff01a8663c751945ef5e9a09e267fb8b1d359";
    private static int checks;
    public static void main(String[] args) throws Exception {
        Path scratch = Files.createTempDirectory("sotc-disc-tests-");
        byte[] valid = image("SCUS_974.72;1");
        File iso = scratch.resolve("own-disc.iso").toFile();
        Files.write(iso.toPath(), valid);
        File output = scratch.resolve("disc").toFile();
        DiscImageImporter.extract(iso, output, "", null);
        check(new File(output, "SCUS_974.72").isFile(), "American boot extracted");
        check(new File(output, "GAMECORE.XFF").isFile(), "Game module extracted");
        check(Files.readAllBytes(iso.toPath()).length == valid.length, "Source disc unchanged");
        fail(() -> DiscImageImporter.extract(iso, output, "", null), "Existing destination preserved");
        fail(() -> DiscImageImporter.extract(iso, scratch.resolve("hash").toFile(), "00", null), "Different executable rejected");
        Files.write(iso.toPath(), image("SCES_533.26;1"));
        fail(() -> DiscImageImporter.extract(iso, scratch.resolve("pal").toFile(), "", null), "Unsupported edition rejected");
        Files.write(iso.toPath(), image("../escape;1"));
        fail(() -> DiscImageImporter.extract(iso, scratch.resolve("escape").toFile(), "", null), "Traversal rejected");
        check(!scratch.resolve("escape").resolve("..").resolve("escape;1").toFile().exists(), "No file escaped");
        byte[] broken = image("SCUS_974.72;1");
        little(broken, 20 * 2048 + 2, 0x7fffffff);
        Files.write(iso.toPath(), broken);
        fail(() -> DiscImageImporter.extract(iso, scratch.resolve("extent").toFile(), "", null), "Truncated extent rejected");
        Files.write(iso.toPath(), valid);
        Thread.currentThread().interrupt();
        fail(() -> DiscImageImporter.extract(iso, scratch.resolve("cancel").toFile(), "", null), "Cancellation stops extraction");
        Thread.interrupted();
        verifyDescriptorRange(scratch, valid);
        verifyStaging(scratch, valid);
        System.out.println("DiscImageImporter: " + checks + " checks passed");
    }

    private static void verifyDescriptorRange(Path scratch, byte[] valid) throws IOException {
        Path padded = scratch.resolve("asset.bin");
        int offset = 39;
        byte[] bytes = new byte[offset + valid.length + 8192];
        System.arraycopy(valid, 0, bytes, offset, valid.length);
        Files.write(padded, bytes);
        try (FileChannel channel = FileChannel.open(padded)) {
            channel.position(5);
            check(DiscImageImporter.canReadDirectly(channel, valid.length), "Known-length file is seekable");
            check(!DiscImageImporter.canReadDirectly(channel, -1), "Unknown length uses bounded staging");
            File direct = scratch.resolve("direct").toFile();
            DiscImageImporter.extract(channel, offset, valid.length, direct, BOOT_HASH, 16, null);
            check(channel.isOpen() && channel.position() == 5, "Caller retains channel ownership and position");
            check(Files.size(direct.toPath().resolve("GAMECORE.XFF")) == 4, "Asset range extracted");
            fail(() -> DiscImageImporter.extract(channel, offset, 24 * 2048L,
                    scratch.resolve("range").toFile(), BOOT_HASH, 16, null), "Extent outside asset rejected");
            fail(() -> DiscImageImporter.extract(channel, offset, valid.length,
                    scratch.resolve("direct-hash").toFile(), "00", 16, null), "Direct extraction verifies hash");
            fail(() -> DiscImageImporter.extract(channel, offset, valid.length,
                    scratch.resolve("direct-space").toFile(), BOOT_HASH, 15, null), "Output capped by available space");
            fail(() -> DiscImageImporter.extract(channel, offset, DiscImageImporter.MAX_IMAGE_BYTES + 1,
                    scratch.resolve("direct-large").toFile(), BOOT_HASH, 16, null), "Oversized descriptor rejected");
        }
    }

    private static void verifyStaging(Path scratch, byte[] valid) throws IOException {
        File copy = scratch.resolve("stream.iso").toFile();
        try (var input = Channels.newChannel(new ByteArrayInputStream(valid))) {
            DiscImageImporter.stage(input, -1, valid.length, copy, null);
            check(input.isOpen(), "Staging leaves the caller's stream open");
        }
        check(Files.size(copy.toPath()) == valid.length, "Unknown-length stream copied in full");
        DiscImageImporter.extract(copy, scratch.resolve("stream").toFile(), BOOT_HASH, 16, null);
        try (var input = Channels.newChannel(new ByteArrayInputStream(valid))) {
            File tooLarge = scratch.resolve("large-stream.iso").toFile();
            fail(() -> DiscImageImporter.stage(input, -1, valid.length - 1, tooLarge, null), "Stream bounded by copy limit");
            check(Files.size(tooLarge.toPath()) < valid.length, "No bytes over the copy limit were written");
        }
        try (var input = Channels.newChannel(new ByteArrayInputStream(valid))) {
            fail(() -> DiscImageImporter.stage(input, valid.length + 1, valid.length + 1,
                    scratch.resolve("short-stream.iso").toFile(), null), "Truncated declared stream rejected");
        }
    }
    private interface Operation { void run() throws IOException; }
    private static void fail(Operation task, String reason) throws IOException {
        try { task.run(); throw new AssertionError(reason); }
        catch (IOException expected) { checks++; }
    }
    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
        checks++;
    }
    private static byte[] image(String boot) {
        byte[] iso = new byte[25 * 2048];
        int header = 16 * 2048;
        iso[header] = 1;
        System.arraycopy("CD001".getBytes(StandardCharsets.US_ASCII), 0, iso, header + 1, 5);
        iso[header + 6] = 1;
        record(iso, header + 156, new byte[] {0}, 20, 2048, true);
        int cursor = 20 * 2048;
        String[] names = { boot, "KERNEL.XFF;1", "MANAGER.XFF;1", "GAMECORE.XFF;1" };
        for (int i = 0; i < names.length; i++) {
            cursor += record(iso, cursor, names[i].getBytes(StandardCharsets.US_ASCII), 21 + i, 4, false);
            iso[(21 + i) * 2048] = 0x7f;
            iso[(21 + i) * 2048 + 1] = 'E';
            iso[(21 + i) * 2048 + 2] = 'L';
            iso[(21 + i) * 2048 + 3] = 'F';
        }
        return iso;
    }
    private static int record(byte[] iso, int at, byte[] name, int sector, int size, boolean directory) {
        int length = 33 + name.length + (name.length % 2 == 0 ? 1 : 0);
        iso[at] = (byte) length;
        little(iso, at + 2, sector); little(iso, at + 10, size);
        iso[at + 25] = (byte) (directory ? 2 : 0);
        iso[at + 32] = (byte) name.length;
        System.arraycopy(name, 0, iso, at + 33, name.length);
        return length;
    }
    private static void little(byte[] bytes, int at, int value) {
        for (int i = 0; i < 4; i++) bytes[at + i] = (byte) (value >>> (8 * i));
    }
}
