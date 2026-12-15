package com.genisson.sotc;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.attribute.BasicFileAttributes;
import java.nio.file.attribute.FileTime;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Objects;
import java.util.regex.Pattern;

public final class StageObjectCacheTest {
    private static final String FN_HEADER = """
            #ifndef PS2_RECOMPILED_FUNCTIONS_H
            #define PS2_RECOMPILED_FUNCTIONS_H
            #include <cstdint>
            struct R5900Context;
            class PS2Runtime;
            """;
    private static final String FN_END = "#endif // PS2_RECOMPILED_FUNCTIONS_H\n";
    private static final String STUB_HEADER = """
            #pragma once
            #include <cstdint>
            #include "ps2_runtime.h"
            #include "ps2_syscalls.h"
            """;
    private static final String A = "sub_a_0x100";
    private static final String B = "sub_b_0x200";
    private static final String C = "sub_c_0x300";

    public static void main(String[] argv) throws Exception {
        Path root = Files.createTempDirectory("sotc-stage-cache-");
        try {
            tests(root);
            checkReferenceProjection(root);
            checkObjectPlan(root);
        } finally {
            try (var files = Files.walk(root)) {
                var entries = files.sorted(Comparator.reverseOrder()).iterator();
                while (entries.hasNext()) Files.deleteIfExists(entries.next());
            }
        }
        System.out.println("Stage object cache tests passed.");
    }

    private static void tests(Path root) throws Exception {
        Path output = Files.createDirectory(root.resolve("output"));
        Path one = output.resolve(A + ".cpp");
        Path two = output.resolve(B + ".cpp");
        Path three = output.resolve(C + ".cpp");
        Path registration = output.resolve("register_functions.cpp");
        Path functionHeader = output.resolve(StageObjectCache.FUNCTION_HEADER);
        Path stubHeader = output.resolve(StageObjectCache.STUB_HEADER);
        String declarationA = declaration(A);
        String declarationB = declaration(B);
        String declarationC = declaration(C);
        String sourceA = """
                #include <ps2_recompiled_functions.h>
                void sub_a_0x100(uint8_t* rdram, R5900Context* ctx, PS2Runtime* runtime) {
                    sub_b_0x200(rdram, ctx, runtime);
                }
                """;
        String sourceB = declarationB.replace(";", " {}");
        write(one, sourceA);
        write(two, sourceB);
        write(three, declarationC.replace(";", " {}"));
        write(registration, "// synthetic registration\n");
        write(functionHeader, FN_HEADER + declarationA + declarationB + FN_END);
        write(stubHeader, STUB_HEADER);
        List<StageObjectCache.Batch> boot = StageObjectCache.plan(Arrays.asList(two, one, registration), output,
                "compiler-A", Collections.emptyList(), 2, 1024, 0);
        check(boot.size() == 2 && boot.get(0).reusable(), "original group was not reusable");
        check(boot.get(0).sources().equals(Arrays.asList(one, two)), "address order differs");
        check(!boot.get(1).reusable() && boot.get(1).sources().equals(Arrays.asList(registration)),
                "registration is in a shared group");

        Path index = root.resolve("boot.plan");
        StageObjectCache.writePlan(index, boot);
        List<StageObjectCache.PriorBatch> prior = StageObjectCache.readPlan(index);
        check(prior.size() == 1, "only the reusable group should be recorded");
        write(functionHeader, FN_HEADER + declarationC + declarationB + declarationA + FN_END);
        List<Path> sources = Arrays.asList(three, two, one, registration);
        List<StageObjectCache.Batch> kernel = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(kernel.get(0).key().equals(boot.get(0).key()), "unused or reordered declarations invalidated cache");
        check(!kernel.get(0).functions().contains(C), "unused declaration leaked into projected header");
        check(!kernel.get(2).key().equals(boot.get(1).key()), "registration key is shared across stages");
        checkCompileRecipes(output, index, functionHeader, stubHeader, one, two, registration);

        write(one, sourceA.replace("<ps2_recompiled_functions.h>", "\"ps2_recompiled_functions.h\""));
        List<StageObjectCache.Batch> quoted = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(quoted.stream().noneMatch(batch -> batch.reusable() && batch.sources().contains(one)),
                "quoted declarations would bypass the projected include path");
        write(one, sourceA);

        List<StageObjectCache.Batch> unordered = Arrays.asList(
                new StageObjectCache.Batch("a", List.of(one), "", "", 10),
                new StageObjectCache.Batch("r", List.of(registration), null, null, 100),
                new StageObjectCache.Batch("b", List.of(two), "", "", 30),
                new StageObjectCache.Batch("c", List.of(three), "", "", 30));
        check(StageObjectCache.compilationOrder(unordered).equals(List.of(1, 2, 3, 0)),
                "compile order must start large batches first and preserve equal-size order");
        check(unordered.get(0).key().equals("a") && unordered.get(1).key().equals("r"),
                "compile scheduling changed the planned link order");

        write(two, sourceB.replace("{}", "{ (void)runtime; }"));
        List<StageObjectCache.Batch> changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(!changed.get(0).key().equals(boot.get(0).key()), "a changed callee was reused within a Unity batch");
        write(two, sourceB);
        write(functionHeader, FN_HEADER + declarationA + declarationC + FN_END);
        write(stubHeader, STUB_HEADER + declarationB);
        changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(!changed.get(0).key().equals(boot.get(0).key()), "a referenced declaration moved between headers");
        changed = StageObjectCache.plan(sources, output, "compiler-B", prior, 2, 1024, 1);
        check(!changed.get(0).key().equals(kernel.get(0).key()), "ABI change did not invalidate cache");

        write(stubHeader, STUB_HEADER + "#define UNSUPPORTED 1\n");
        changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(changed.stream().noneMatch(StageObjectCache.Batch::reusable), "unknown generated header was projected");
        write(stubHeader, STUB_HEADER + declarationB);
        write(one, sourceA + "\nconst char *source = __FILE__;\n");
        changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(changed.stream().noneMatch(batch -> batch.reusable() && batch.sources().contains(one)),
                "a position-sensitive source was projected");
        for (String directive : Arrays.asList(
                "/* comment */ #define sub_b_0x200 runtimeAlias",
                "\f#include \"other_declarations.h\"",
                "\013#if defined(PS2X_STRICT_RETURN_DIAGNOSTICS)",
                "/* comment */ #include <ps2_recompiled_stubs.h>",
                "#include \\   \n<ps2_recompiled_functions.h>",
                "%:define sub_b_0x200 runtimeAlias",
                "??=define sub_b_0x200 runtimeAlias",
                "// continued \\ \n\n",
                "// universal character \\u0061",
                "// __has_include_next",
                "// PS2_GAME_OVERRIDE_example")) {
            write(one, sourceA + "\n" + directive + "\n");
            changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
            check(changed.stream().noneMatch(batch -> batch.reusable() && batch.sources().contains(one)),
                    "an unsupported directive was projected: " + directive);
        }
        write(one, sourceA);
        write(functionHeader, FN_HEADER.replace("#ifndef PS2_RECOMPILED_FUNCTIONS_H",
                "#if !defined(PS2_RECOMPILED_FUNCTIONS_H)") + declarationA + declarationC + FN_END);
        changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(changed.stream().noneMatch(StageObjectCache.Batch::reusable), "an altered header guard was projected");
        write(functionHeader, FN_HEADER + declarationA + declarationC + FN_END);
        List<StageObjectCache.Batch> capped = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 120, 1);
        check(capped.stream().allMatch(batch -> batch.sources().size() == 1), "an over-limit group was retained");
        write(output.resolve("ps2_runtime.h"), "// shadowing the runtime include\n");
        changed = StageObjectCache.plan(sources, output, "compiler-A", prior, 2, 1024, 1);
        check(changed.stream().noneMatch(StageObjectCache.Batch::reusable), "a shadow header passed");

        Path partial = root.resolve("object.part");
        Path object = root.resolve("object.o");
        write(partial, "object contents");
        StageObjectCache.publishArtifact(partial, object);
        check(StageObjectCache.hasArtifact(object), "atomic publication did not activate the cached object");
        write(object, "corrupt object!");
        check(!StageObjectCache.hasArtifact(object), "hash check accepted a corrupt object");
        Files.delete(object.resolveSibling("object.o.sha256"));
        check(!StageObjectCache.hasArtifact(object), "object without a completion hash was reused");

        Path prefix = root.resolve("prefix.pch");
        write(partial, "precompiled header");
        StageObjectCache.publishArtifact(partial, prefix);
        check(StageObjectCache.hasArtifact(prefix), "valid precompiled header was discarded");
        write(prefix, "");
        check(!StageObjectCache.hasArtifact(prefix), "empty precompiled header was reused");
        write(partial, "rebuilt precompiled header");
        StageObjectCache.publishArtifact(partial, prefix);
        check(StageObjectCache.hasArtifact(prefix), "precompiled header did not recover after corruption");
        write(prefix, "corrupt precompiled header");
        check(!StageObjectCache.hasArtifact(prefix), "nonempty corrupt precompiled header was reused");
        String prefixKey = StageObjectCache.prefixKey("compile-identity", functionHeader, stubHeader);
        check(!prefixKey.equals(StageObjectCache.prefixKey("changed-identity", functionHeader, stubHeader)),
                "changed compiler or header content key did not invalidate the precompiled header");
        Files.setLastModifiedTime(stubHeader, FileTime.fromMillis(Files.getLastModifiedTime(stubHeader).toMillis() + 2000));
        check(!prefixKey.equals(StageObjectCache.prefixKey("compile-identity", functionHeader, stubHeader)),
                "regenerated header timestamp did not invalidate the precompiled header");

        Path kit = root.resolve("kit");
        Path home = Files.createDirectories(kit.resolve("include"));
        Files.createDirectories(kit.resolve("sysroot/usr/include"));
        Files.createDirectories(kit.resolve("resource/include"));
        Path library = Files.createDirectories(kit.resolve("lib")).resolve("libbase.a");
        Path compiler = root.resolve("clang");
        Path runtimeHeader = home.resolve("ps2_runtime.h");
        write(compiler, "compiler binary");
        write(runtimeHeader, "runtime header");
        write(library, "runtime version 1");
        List<String> options = Arrays.asList("-O2", "-fPIC");
        String abi = StageObjectCache.compilerKey(compiler, kit, options, "prefix");
        write(library, "runtime version 2");
        check(abi.equals(StageObjectCache.compilerKey(compiler, kit, options, "prefix")),
                "a runtime archive-only update invalidated compiled functions");
        write(runtimeHeader, "runtime header changed");
        check(!abi.equals(StageObjectCache.compilerKey(compiler, kit, options, "prefix")),
                "changed included runtime header did not invalidate compiler key");
        write(runtimeHeader, "runtime header");
        check(!abi.equals(StageObjectCache.compilerKey(compiler, kit, Arrays.asList("-O1", "-fPIC"), "prefix")),
                "changed optimization flags did not invalidate compiler key");
        write(compiler, "new compiler executable");
        check(!abi.equals(StageObjectCache.compilerKey(compiler, kit, options, "prefix")),
                "changed compiler binary did not invalidate compiler key");
    }

    private static String declaration(String name) {
        return "void " + name + "(uint8_t* rdram, R5900Context* ctx, PS2Runtime *runtime);\n";
    }

    private static void checkReferenceProjection(Path root) throws Exception {
        Path output = Files.createDirectory(root.resolve("references"));
        Path source = output.resolve(A + ".cpp");
        Path registration = output.resolve("register_functions.cpp");
        List<String> functions = List.of("left_0x1_right_0x2", "left_0x1", "end_0x2", "digit_0x3", "_x_0xAB");
        List<String> stubs = List.of("_0xgap_0x0", "stub_0x4", "x_0xAB");
        write(output.resolve(StageObjectCache.FUNCTION_HEADER), FN_HEADER
                + String.join("", functions.stream().map(StageObjectCacheTest::declaration).toList()) + FN_END);
        write(output.resolve(StageObjectCache.STUB_HEADER), STUB_HEADER
                + String.join("", stubs.stream().map(StageObjectCacheTest::declaration).toList()));
        write(registration, "// registration\n");

        String ascii = "// right_0x1 left_0x1_right_0x2 left_0x1_bad end_0x2z 1digit_0x3 _x_0xAB\n"
                + "// _0xgap_0x0 stub_0x4.size stub_0x4 x_0XAB foo__name ??: \\q notPS2_GAME_OVERRIDE\n";
        String unicode = "// éleft_0x1 left_0x1\u0301 𐐀end_0x2 /stub_0x4æ /_x_0xAB\n";
        Pattern originalName = Pattern.compile("\\b[A-Za-z_][A-Za-z0-9_]*_0x[0-9a-fA-F]+\\b");
        for (String code : List.of(ascii, unicode)) {
            write(source, code);
            var batch = StageObjectCache.plan(List.of(source, registration), output, "compiler-A",
                    List.of(), 64, 512 * 1024, 0).get(0);
            List<String> references = originalName.matcher(code).results().map(match -> match.group()).toList();
            check(batch.reusable(), "word-boundary source used the full header");
            check(batch.functions().equals(FN_HEADER + projectedDeclarations(functions, references) + FN_END),
                    "projected function declarations differ from the original scanner");
            check(batch.stubs().equals(STUB_HEADER + projectedDeclarations(stubs, references)),
                    "projected stub declarations differ from the original scanner");
        }
    }

    private static String projectedDeclarations(List<String> names, List<String> references) {
        return String.join("", names.stream().filter(references::contains).sorted()
                .map(StageObjectCacheTest::declaration).toList());
    }

    private static void checkObjectPlan(Path root) throws Exception {
        Path generated = Files.createDirectory(root.resolve("object-plan-inputs"));
        Path registration = generated.resolve("register_functions.cpp");
        Path source = generated.resolve(A + ".cpp");
        Path functions = generated.resolve(StageObjectCache.FUNCTION_HEADER);
        write(registration, "// registration\n");
        write(source, "// source version A\n");
        write(functions, FN_HEADER + declaration(A) + FN_END);
        write(generated.resolve(StageObjectCache.STUB_HEADER), STUB_HEADER);
        var batches = StageObjectCache.plan(List.of(source, registration), generated, "compiler-A", List.of(), 64, 512, 3);

        Path kit = root.resolve("kit");
        Path compiler = root.resolve("clang");
        write(kit.resolve(".complete"), "");
        String abi = StageObjectCache.compilerRevision(compiler, kit, StageObjectCacheTest::fileRevision);
        String revision = objectPlanRevision(generated, abi, "recipe-A");
        Path index = root.resolve("objects.plan");
        StageObjectCache.writeObjectPlan(index, revision, batches);
        var cached = StageObjectCache.readObjectPlan(index, revision);
        check(cached.equals(List.of(new StageObjectCache.ObjectBatch(batches.get(0).key(), true),
                new StageObjectCache.ObjectBatch(batches.get(1).key(), false))), "object plan lost link order or scope");
        check(revision.equals(objectPlanRevision(generated, abi, "recipe-A")), "input check changed the revision");
        check(StageObjectCache.readObjectPlan(index, objectPlanRevision(generated, abi, "recipe-B")).isEmpty(),
                "different compiler recipe accepted the object plan");
        check(StageObjectCache.readObjectPlan(index, StageObjectCache.objectPlanRevision(
                generated, abi, "recipe-A", 2, 64, 512, StageObjectCacheTest::fileRevision)).isEmpty(),
                "another stage accepted the object plan");
        check(StageObjectCache.readObjectPlan(index, StageObjectCache.objectPlanRevision(
                generated, abi, "recipe-A", 3, 1, 512, StageObjectCacheTest::fileRevision)).isEmpty(),
                "different grouping limits accepted the object plan");
        Path marker = index.resolveSibling("objects.plan.sha256");
        Files.delete(marker);
        check(StageObjectCache.readObjectPlan(index, revision).isEmpty(), "interrupted object plan was reused");
        StageObjectCache.writeObjectPlan(index, revision, batches);
        write(index, Files.readString(index).replace("L\t", "S\t"));
        check(StageObjectCache.readObjectPlan(index, revision).isEmpty(), "modified object plan bypassed its digest");
        Path legacy = root.resolve("legacy.plan");
        StageObjectCache.writePlan(legacy, batches);
        check(StageObjectCache.readObjectPlan(legacy, revision).isEmpty(), "grouping-only legacy plan was reused");
        Path malformed = root.resolve("malformed.plan");
        write(malformed, revision + "\n" + batches.get(0).key() + "\n");
        StageObjectCache.publishArtifact(malformed, index);
        check(StageObjectCache.readObjectPlan(index, revision).isEmpty(), "malformed object plan was reused");

        FileTime modified = Files.getLastModifiedTime(source);
        write(source, "// source version B\n");
        boolean unix = source.getFileSystem().supportedFileAttributeViews().contains("unix");
        Files.setLastModifiedTime(source, unix ? modified : FileTime.fromMillis(modified.toMillis() + 2000));
        check(!revision.equals(objectPlanRevision(generated, abi, "recipe-A")),
                "same-size generated source edit accepted the old plan");
        String updated = objectPlanRevision(generated, abi, "recipe-A");
        write(generated.resolve("extra_0x300.cpp"), "// extra translation unit\n");
        check(!updated.equals(objectPlanRevision(generated, abi, "recipe-A")),
                "an added generated source accepted the old plan");
        updated = objectPlanRevision(generated, abi, "recipe-A");
        Files.delete(registration);
        check(!updated.equals(objectPlanRevision(generated, abi, "recipe-A")),
                "a missing registration accepted the old plan");
        updated = objectPlanRevision(generated, abi, "recipe-A");
        write(functions, FN_HEADER + declaration(B) + FN_END);
        check(!updated.equals(objectPlanRevision(generated, abi, "recipe-A")),
                "changed generated header accepted the old plan");

        write(kit.resolve("include/ps2_runtime.h"), "// changed runtime header\n");
        String changedHeader = StageObjectCache.compilerRevision(compiler, kit, StageObjectCacheTest::fileRevision);
        check(!abi.equals(changedHeader), "changed kit header accepted the old plan");
        write(compiler, "// changed compiler\n");
        check(!changedHeader.equals(StageObjectCache.compilerRevision(compiler, kit, StageObjectCacheTest::fileRevision)),
                "changed compiler executable accepted the old plan");
    }

    private static String objectPlanRevision(Path generated, String abi, String recipe) throws Exception {
        return StageObjectCache.objectPlanRevision(generated, abi, recipe, 3, 64, 512,
                StageObjectCacheTest::fileRevision);
    }

    private static StageObjectCache.FileRevision fileRevision(Path path) throws java.io.IOException {
        var attrs = Files.readAttributes(path, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        var modified = attrs.lastModifiedTime().toInstant();
        var changed = path.getFileSystem().supportedFileAttributeViews().contains("unix")
                ? ((FileTime) Files.getAttribute(path, "unix:ctime", LinkOption.NOFOLLOW_LINKS)).toInstant() : modified;
        return new StageObjectCache.FileRevision(attrs.isDirectory(), 0, Objects.hashCode(attrs.fileKey()), attrs.size(),
                modified.getEpochSecond(), modified.getNano(), changed.getEpochSecond(), changed.getNano());
    }

    private static void checkCompileRecipes(Path output, Path index, Path functionHeader, Path stubHeader,
                                            Path one, Path two, Path registration) throws Exception {
        String captureKey = StageObjectCache.recipeKey("compiler-A", "-O0");
        String finalKey = StageObjectCache.recipeKey("compiler-A", "-O1");
        String legacyKey = StageObjectCache.recipeKey("compiler-A", "-O2");
        check(!captureKey.equals(finalKey) && !captureKey.equals(legacyKey) && !finalKey.equals(legacyKey),
                "compiler options share a cache identity");

        List<Path> sources = List.of(one, two, registration);
        var capturePlan = StageObjectCache.plan(sources, output, captureKey, List.of(), 2, 1024, 0);
        StageObjectCache.writePlan(index, capturePlan);
        var prior = StageObjectCache.readPlan(index);
        var nextCapture = StageObjectCache.plan(sources, output, captureKey, prior, 2, 1024, 1);
        var finalPlan = StageObjectCache.plan(sources, output, finalKey, prior, 2, 1024, 1);
        StageObjectCache.writePlan(index, finalPlan);
        var uniformFinal = StageObjectCache.plan(sources, output, finalKey,
                StageObjectCache.readPlan(index), 2, 1024, 3);
        check(capturePlan.get(0).key().equals(nextCapture.get(0).key()), "capture stages cannot share an object");
        check(!nextCapture.get(0).key().equals(finalPlan.get(0).key()), "final recipe accepted a capture object");
        check(finalPlan.get(0).key().equals(uniformFinal.get(0).key())
                && !finalPlan.get(1).key().equals(uniformFinal.get(1).key()),
                "uniform recipe must reuse functions without sharing final registration");
        check(!StageObjectCache.prefixKey(captureKey, functionHeader).equals(
                StageObjectCache.prefixKey(finalKey, functionHeader)), "shared PCH key ignored the recipe");
        check(!StageObjectCache.prefixKey(nextCapture.get(1).key(), functionHeader, stubHeader).equals(
                StageObjectCache.prefixKey(finalPlan.get(1).key(), functionHeader, stubHeader)),
                "full PCH key ignored the recipe");
    }

    private static void write(Path path, String value) throws Exception {
        Files.write(path, value.getBytes(StandardCharsets.UTF_8));
    }

    private static void check(boolean valid, String reason) {
        if (!valid) throw new AssertionError(reason);
    }
}
