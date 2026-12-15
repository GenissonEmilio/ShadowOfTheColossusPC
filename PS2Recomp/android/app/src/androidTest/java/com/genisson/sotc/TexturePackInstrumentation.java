package com.genisson.sotc;

import android.content.Context;

import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

final class TexturePackInstrumentation {
    private static final String A = "0400123456789abc";
    private static final String B = "0400123456789abd";

    static void verify(Context context) throws IOException {
        String entries = "\"" + A + "\":[\"Environment/Pedra.png\",\"Environment/石.dds\"],"
                + "\"" + B + "\":\"Agro.dds\"";
        var textures = TexturePack.readManifest(manifest(entries));
        check(textures.get(A).equals(List.of("Environment/Pedra.png", "Environment/石.dds")));
        check(textures.get(B).equals(List.of("Agro.dds")));
        for (String path : List.of("../out.png", "/out.png", "a//x.png", "a/../../x.dds", "a\\x.dds",
                                   "a/./x.png", "a /x.png", "a/x.png\t", "a:\u0000.png", "a/\ud800.png"))
            check(!TexturePack.safeRelative(path));
        check(TexturePack.safeRelative("Ambiente/Árvore 3.PNG"));

        reject(manifest("\"" + A + "\":\"../outside.png\""));
        reject(manifest("\"" + A + "\":\"data/../outside.png\""));
        reject(manifest("\"" + A + "\":\"/outside.png\""));
        reject(manifest("\"" + A + "\":\"https://outside.png\""));
        reject(manifest("\"" + A + "\":[\"first.png\",\"second.PNG\"]"));
        reject(manifest("\"" + A + "\":\"first.png\",\"" + A.toUpperCase(java.util.Locale.ROOT)
                + "\":\"second.dds\""));
        reject(manifest("\"0000000000000000\":\"unknown.png\""));
        reject(manifest("\"" + A + "\":\"runner.so\""));
        reject(manifest("\"" + A + "\":[]"));
        reject(bytes("{\"version\":1,\"version\":1,\"serial\":\"SCUS-97472\",\"textures\":{" + entries + "}}"));
        reject(bytes("{\"version\":1,\"serial\":\"SCES-53326\",\"textures\":{" + entries + "}}"));
        reject(bytes("{\"version\":2,\"serial\":\"SCUS-97472\",\"textures\":{" + entries + "}}"));
        reject(bytes(new String(manifest(entries), StandardCharsets.UTF_8) + "{}"));

        ByteBuffer png = ByteBuffer.allocate(33);
        png.putLong(0, 0x89504e470d0a1a0aL).putInt(8, 13).putInt(12, 0x49484452)
                .putInt(16, 2048).putInt(20, 4096);
        check(TexturePack.validImageHeader(png.array(), true));
        png.putInt(16, 4097);
        check(!TexturePack.validImageHeader(png.array(), true));
        check(!TexturePack.validImageHeader(new byte[16], true));

        ByteBuffer dds = ByteBuffer.allocate(128).order(ByteOrder.LITTLE_ENDIAN);
        dds.putInt(0, 0x20534444).putInt(4, 124).putInt(76, 32).putInt(16, 512).putInt(12, 1024);
        check(TexturePack.validImageHeader(dds.array(), false));
        dds.putInt(76, 16);
        check(!TexturePack.validImageHeader(dds.array(), false));

        var root = Files.createTempDirectory(context.getCacheDir().toPath(), "test-textures-");
        String previous = "pack-11111111-1111-1111-1111-111111111111";
        String next = "pack-22222222-2222-2222-2222-222222222222";
        try {
            Files.createDirectory(root.resolve(previous));
            TexturePack.select(root, new TexturePack.Selection(previous, 2));
            check(TexturePack.selected(root).id().equals(previous));
            try {
                TexturePack.select(root, new TexturePack.Selection(next, 1));
                throw new AssertionError("Accepted a missing pack directory");
            } catch (TexturePack.InvalidPack expected) {
                check(TexturePack.selected(root).id().equals(previous));
            }
            check(TexturePack.directory(root, "../" + previous) == null);
            Files.createDirectory(root.resolve(next));
            TexturePack.select(root, new TexturePack.Selection(next, 1));
            check(TexturePack.selected(root).id().equals(next));
            TexturePack.recover(root);
            check(!Files.exists(root.resolve(previous)) && Files.isDirectory(root.resolve(next)));
            TexturePack.clear(root);
            check(TexturePack.selected(root) == null);
        } finally {
            TexturePack.clear(root);
            TexturePack.recover(root);
            Files.deleteIfExists(root);
        }
    }

    private static byte[] manifest(String entries) {
        return bytes("{\"version\":1,\"serial\":\"SCUS-97472\",\"textures\":{" + entries + "}}");
    }

    private static byte[] bytes(String text) {
        return text.getBytes(StandardCharsets.UTF_8);
    }

    private static void reject(byte[] invalid) throws IOException {
        try {
            TexturePack.readManifest(invalid);
            throw new AssertionError("An invalid texture manifest was accepted");
        } catch (TexturePack.InvalidPack expected) {
            // Malformed and untrusted paths fail before touching SAF or storage.
        }
    }

    private static void check(boolean condition) {
        if (!condition) throw new AssertionError("Texture pack fixture");
    }
}
