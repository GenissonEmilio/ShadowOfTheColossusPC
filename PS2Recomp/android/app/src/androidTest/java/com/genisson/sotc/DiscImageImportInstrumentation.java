package com.genisson.sotc;

import android.content.Context;
import android.content.res.AssetFileDescriptor;
import android.os.ParcelFileDescriptor;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Arrays;

final class DiscImageImportInstrumentation {
    static void verify(Context context) throws IOException {
        Path directory = Files.createTempDirectory(context.getCacheDir().toPath(), "disc-descriptor-");
        Path source = directory.resolve("source");
        Path staged = directory.resolve("stream.iso");
        try {
            Files.write(source, new byte[] {0, 1, 2, 3, 4, 5});
            ParcelFileDescriptor file = ParcelFileDescriptor.open(source.toFile(), ParcelFileDescriptor.MODE_READ_ONLY);
            try (AssetFileDescriptor asset = new AssetFileDescriptor(file, 2, 3);
                 FileInputStream input = new FileInputStream(asset.getFileDescriptor())) {
                FileChannel channel = input.getChannel();
                check(DiscImageImporter.canReadDirectly(channel, asset.getLength()), "asset file was not seekable");
                check(channel.position() == 0 && channel.size() == 6, "probe did not preserve the raw channel");
                ByteBuffer bytes = ByteBuffer.allocate(3);
                while (bytes.hasRemaining()) {
                    check(channel.read(bytes, asset.getStartOffset() + bytes.position()) > 0,
                            "incomplete positional read from an asset");
                }
                check(Arrays.equals(bytes.array(), new byte[] {2, 3, 4}), "wrong bytes from seekable slice");
            }

            byte[] contents = {6, 7, 8};
            ParcelFileDescriptor[] pipe = ParcelFileDescriptor.createReliablePipe();
            try (AssetFileDescriptor asset = new AssetFileDescriptor(pipe[0], 0, contents.length)) {
                try (var writer = new ParcelFileDescriptor.AutoCloseOutputStream(pipe[1])) {
                    try (var raw = new FileInputStream(asset.getFileDescriptor())) {
                        check(!DiscImageImporter.canReadDirectly(raw.getChannel(), asset.getLength()),
                                "pipe reported seekable");
                    }
                    writer.write(contents);
                }
                try (FileInputStream input = asset.createInputStream()) {
                    DiscImageImporter.stage(input.getChannel(), asset.getLength(), contents.length, staged.toFile(), null);
                    asset.getParcelFileDescriptor().checkError();
                }
            }
            check(Arrays.equals(Files.readAllBytes(staged), contents), "incorrect staged pipe contents");
        } finally {
            Files.deleteIfExists(staged);
            Files.deleteIfExists(source);
            Files.deleteIfExists(directory);
        }
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }
}
