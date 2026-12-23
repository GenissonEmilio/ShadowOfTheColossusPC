package com.genisson.sotc;

import android.app.ActivityManager;
import android.content.Context;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.channels.FileChannel;
import java.nio.channels.FileLock;
import java.nio.channels.OverlappingFileLockException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.nio.file.attribute.FileTime;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.TimeUnit;
import java.util.function.IntConsumer;
import java.util.zip.ZipInputStream;

/** Prepares the ARM64 runner from the user's extracted SCUS-97472 disc. */
final class OnDevicePreparation {
    private static final String KIT_ASSET = "sotc-ondevice.zip";
    private static final String KIT_ID = "sotc-ondevice.id";
    private static final String RUNNER = "libps2EntryRunner.so";
    private static final String MANIFEST = "runner.manifest";
    private static final String TOOL = "libSotcPrepare.so";
    private static final String[] STAGES = {"boot", "kernel", "manager", "gamecore"};
    private static final String[] SOURCES = {"SCUS_974.72", "KERNEL.XFF", "MANAGER.XFF", "GAMECORE.XFF"};
    private static final String[] HASHES = {
        PlayerPackage.BOOT_SHA256,
        "cbc58929d8d48fa3968df25a2e80a6a730d4cd61107c15363d6e435c9681e604",
        "0545ecfb199c78229f02df7a1a4304101e86f8bd8f823047787969a087caa6e9",
        "fba772ac8c793281af15be204243098b999e91b229ad3074a39a9773a56676f9"
    };
    private static final long RAM_BYTES = 32L * 1024 * 1024;
    private static final long NICO_BYTES = 2_667_340_678L;
    private static final int BATCH_MEMBERS = 64;
    private static final int BATCH_BYTES = 512 * 1024;
    static final String WORK_DIRECTORY = "work/o1";
    private static final String STATIC_WORK_DIRECTORY = "work/static-o1";
    // -O1 keeps the one-time preparation short; -O2 made it longer for a
    // small gain and preparation time must not regress.
    private static final String COMPILER_OPTIMIZATION = "-O1";
    private static final String SHARED_PREFIX = """
            #include "android_guest_memory.h"
            """;
    private static final String FULL_PREFIX = SHARED_PREFIX + """
            #include <ps2_recompiled_functions.h>
            #include <ps2_recompiled_stubs.h>
            #include "ps2_syscalls.h"
            #include "ps2_stubs.h"
            """;
    private static final List<String> COMPILER_OPTIONS = Arrays.asList(
            "--target=aarch64-linux-android28", "-std=c++20", "-fintegrated-cc1", "-fPIC", "-DNDEBUG",
            "-fno-strict-aliasing", "-ffunction-sections", "-fdata-sections", "-fvisibility=hidden",
            "-DUSE_SSE2NEON", "-DPLATFORM_ANDROID", "-DPS2_RUNTIME_LOGS=1",
            "-DPS2X_ENABLE_IOP_RPC_TRACE=0", "-DPS2X_VU1_TRUST_FPU=1",
            "-DPS2X_ANDROID_GUEST_COMPILE=1");
    private static PublishedRunner checkedRunner;
    private static boolean checkedRunnerValid;
    private final Context context;
    private final Path kit;
    private final Path work;
    private final Path objectCache;
    private final File nativeDirectory;
    private final File disc;
    private final IntConsumer progress;
    private String compilerKey;
    private String keyedCompilerRevision;
    // Shared objects named by this build, and whether every stage was planned.
    private final java.util.Set<Path> sharedObjects = new java.util.HashSet<>();
    private boolean everyStagePlanned = true;

    private record PublishedRunner(Path path, String hash, Object identity, long size, FileTime modified) { }

    private OnDevicePreparation(Context context, Path directory, File disc, IntConsumer progress) {
        this.context = context.getApplicationContext();
        kit = directory.resolve("kit");
        // Keep captures made by other compiler recipes isolated. A verified
        // published runner for the same kit is still valid.
        work = directory.resolve(WORK_DIRECTORY);
        Path productionRoot = context.getFilesDir().toPath().resolve("on-device");
        // The instrumentation uses a scratch directory and leaves no production objects behind.
        objectCache = productionRoot.equals(directory.getParent())
                ? productionRoot.resolve("guest-objects") : directory.resolve("guest-objects");
        nativeDirectory = new File(context.getApplicationInfo().nativeLibraryDir);
        this.disc = disc;
        this.progress = progress;
    }

    static boolean isAvailable(Context context) {
        return BuildConfig.ON_DEVICE_PREPARATION
                && new File(context.getApplicationInfo().nativeLibraryDir, TOOL).canExecute();
    }

    static File installedRunner(Context context) {
        if (!isAvailable(context)) return null;
        try {
            return verifiedRunner(versionDirectory(context));
        } catch (IOException error) {
            return null;
        }
    }

    static File prepare(Context context, File disc, IntConsumer progress) throws IOException {
        if (!isAvailable(context)) throw new IOException("On-device preparation is unavailable");
        verifyDisc(disc);
        Path directory = versionDirectory(context);
        Files.createDirectories(directory);
        try (FileChannel channel = FileChannel.open(directory.resolve(".lock"),
                StandardOpenOption.CREATE, StandardOpenOption.WRITE);
             FileLock lock = channel.tryLock()) {
            if (lock == null) throw new IOException("Preparation is already running");
            Path runner = directory.resolve(RUNNER);
            if (verifiedRunner(directory) == null) {
                Files.deleteIfExists(directory.resolve(MANIFEST));
                new OnDevicePreparation(context, directory, disc, progress).build(directory, runner);
            }
            pruneEarlierPreparations(context, directory);
            progress.accept(100);
            return runner.toFile();
        } catch (OverlappingFileLockException error) {
            throw new IOException("Preparation is already running", error);
        } catch (InterruptedException error) {
            Thread.currentThread().interrupt();
            throw new IOException("Preparation cancelled", error);
        }
    }

    /**
     * Removes runners and work files of earlier preparation kits and compiler
     * recipes once the current runner is ready. Each update otherwise kept a
     * complete old build in the app's storage.
     */
    private static void pruneEarlierPreparations(Context context, Path current) {
        Path root = context.getFilesDir().toPath().resolve("on-device");
        if (!root.equals(current.getParent())) return;
        List<Path> stale = new ArrayList<>();
        try (var entries = Files.list(root)) {
            entries.filter(entry -> !entry.equals(current)
                            && entry.getFileName().toString().matches("[0-9a-f]{64}")
                            && Files.isDirectory(entry, LinkOption.NOFOLLOW_LINKS))
                    .forEach(stale::add);
        } catch (IOException error) {
            Log.w("SOTC", "Could not list earlier preparations", error);
        }
        // Test builds prepared at -O2 left these behind.
        for (String name : new String[] {"work/o2", "work/static-o2"}) {
            Path work = current.resolve(name);
            if (Files.isDirectory(work, LinkOption.NOFOLLOW_LINKS)) stale.add(work);
        }
        for (Path directory : stale) {
            try {
                deleteTree(directory);
            } catch (IOException error) {
                Log.w("SOTC", "Could not remove " + directory.getFileName(), error);
            }
        }
    }

    private static void deleteTree(Path directory) throws IOException {
        // Without FOLLOW_LINKS a link is removed and its target is never visited.
        Files.walkFileTree(directory, new java.nio.file.SimpleFileVisitor<Path>() {
            @Override public java.nio.file.FileVisitResult visitFile(Path file, BasicFileAttributes attrs)
                    throws IOException {
                Files.delete(file);
                return java.nio.file.FileVisitResult.CONTINUE;
            }

            @Override public java.nio.file.FileVisitResult postVisitDirectory(Path dir, IOException error)
                    throws IOException {
                if (error != null) throw error;
                Files.delete(dir);
                return java.nio.file.FileVisitResult.CONTINUE;
            }
        });
    }

    private static Path versionDirectory(Context context) throws IOException {
        byte[] value = new byte[66];
        int length = 0;
        try (var source = context.getAssets().open(KIT_ID)) {
            while (length < value.length) {
                int size = source.read(value, length, value.length - length);
                if (size < 0) break;
                length += size;
            }
            if (source.read() != -1) throw new IOException("Invalid preparation kit version");
        }
        String identity = new String(value, 0, length, StandardCharsets.US_ASCII).trim();
        if (!identity.matches("[0-9a-f]{64}")) throw new IOException("Invalid preparation kit version");
        return context.getFilesDir().toPath().resolve("on-device").resolve(identity);
    }

    private static boolean isLibrary(Path path) throws IOException {
        return Files.isRegularFile(path, LinkOption.NOFOLLOW_LINKS) && !Files.isWritable(path)
                && Files.size(path) > 0;
    }

    private static String manifestPrefix(Path directory) {
        return directory.getFileName() + "\nSCUS-97472\n" + String.join("\n", HASHES) + "\n" + NICO_BYTES + "\n";
    }

    private static PublishedRunner runnerRevision(Path directory) throws IOException {
        Path runner = directory.resolve(RUNNER);
        Path manifest = directory.resolve(MANIFEST);
        if (!Files.isRegularFile(manifest, LinkOption.NOFOLLOW_LINKS)
                || Files.size(manifest) > 512 || !isLibrary(runner)) return null;
        String expected = manifestPrefix(directory);
        String content = new String(Files.readAllBytes(manifest), StandardCharsets.US_ASCII);
        if (!content.startsWith(expected)) return null;
        String hash = content.substring(expected.length()).trim();
        if (!hash.matches("[0-9a-f]{64}")) return null;
        var attrs = Files.readAttributes(runner, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        return new PublishedRunner(runner, hash, attrs.fileKey(), attrs.size(), attrs.lastModifiedTime());
    }

    private static synchronized File verifiedRunner(Path directory) throws IOException {
        PublishedRunner revision = runnerRevision(directory);
        if (revision == null) return null;
        if (!revision.equals(checkedRunner)) {
            boolean valid = revision.hash().equals(DiscImageImporter.sha256(revision.path().toFile()));
            if (!revision.equals(runnerRevision(directory))) return null;
            checkedRunner = revision;
            checkedRunnerValid = valid;
        }
        return checkedRunnerValid ? revision.path().toFile() : null;
    }

    private static synchronized void rememberPublishedRunner(Path directory, BasicFileAttributes source, String hash) {
        if (source.fileKey() == null) return;
        try {
            PublishedRunner revision = runnerRevision(directory);
            if (revision != null && revision.hash().equals(hash) && source.fileKey().equals(revision.identity())
                    && source.size() == revision.size() && source.lastModifiedTime().equals(revision.modified())) {
                checkedRunner = revision;
                checkedRunnerValid = true;
            }
        } catch (IOException unavailable) {
            Log.d("SOTC", "Will verify the published runner when opened", unavailable);
        }
    }

    private static void verifyDisc(File directory) throws IOException {
        Path disc = directory.toPath();
        for (int index = 0; index < SOURCES.length; ++index) {
            if (Thread.currentThread().isInterrupted()) throw new IOException("Preparation cancelled");
            Path file = disc.resolve(SOURCES[index]);
            if (!Files.isRegularFile(file, LinkOption.NOFOLLOW_LINKS)
                    || !HASHES[index].equals(DiscImageImporter.sha256(file.toFile()))) {
                throw new IOException("Unrecognized SCUS-97472 disc file: " + SOURCES[index]);
            }
        }
        Path nico = disc.resolve("NICO.DAT");
        if (!Files.isRegularFile(nico, LinkOption.NOFOLLOW_LINKS) || Files.size(nico) != NICO_BYTES) {
            throw new IOException("Unrecognized SCUS-97472 NICO.DAT");
        }
    }

    private void build(Path directory, Path ready) throws IOException, InterruptedException {
        long started = System.nanoTime();
        progress.accept(0);
        unpackKit();
        Files.createDirectories(work);
        Path runner = null;
        if (Files.isRegularFile(kit.resolve("tools/scus-97472-layout.json"))) {
            Path staticWork = directory.resolve(STATIC_WORK_DIRECTORY);
            runner = buildStage(staticWork, STAGES.length - 1, true);
        }
        if (runner == null) {
            for (int index = 0; index < STAGES.length; ++index) {
                runner = buildStage(work, index, false);
            }
        }
        publishRunner(directory, runner, ready);
        if (everyStagePlanned) pruneSharedObjects();
        Log.i("SOTC", "Preparation published: total_ms=" + millisBetween(started, System.nanoTime()));
    }

    private Path buildStage(Path stageWork, int index, boolean staticModules)
            throws IOException, InterruptedException {
        Path stage = Files.createDirectories(stageWork.resolve(STAGES[index]));
        Path runner = stage.resolve(RUNNER);
        progress.accept(staticModules ? 1 : index * 25 + 1);
        long stageStarted = System.nanoTime();
        long generatedAt = stageStarted;
        long compiledAt = stageStarted;
        long linkedAt = stageStarted;
        boolean reused = isLibrary(runner);
        everyStagePlanned &= !reused;
        if (!reused) {
            Path generated = generate(index, stage, staticModules);
            if (generated == null) return null;
            generatedAt = System.nanoTime();
            List<Path> objects = compile(index, stage, generated, staticModules);
            compiledAt = System.nanoTime();
            link(stage, objects, runner);
            linkedAt = System.nanoTime();
        }
        if (index + 1 < STAGES.length) capture(stage, runner, STAGES[index + 1]);
        long finished = System.nanoTime();
        Log.i("SOTC", "Preparation " + STAGES[index] + ": generated_ms=" + millisBetween(stageStarted, generatedAt)
                + ", compiled_ms=" + millisBetween(generatedAt, compiledAt)
                + ", linked_ms=" + millisBetween(compiledAt, linkedAt)
                + ", capture_ms=" + millisBetween(linkedAt, finished) + ", runner_reused=" + reused
                + ", static_modules=" + staticModules);
        return runner;
    }

    private void publishRunner(Path directory, Path runner, Path ready) throws IOException, InterruptedException {
        checkInterrupted();
        var source = Files.readAttributes(runner, BasicFileAttributes.class, LinkOption.NOFOLLOW_LINKS);
        String hash = DiscImageImporter.sha256(runner.toFile());
        Path manifest = directory.resolve("runner.manifest.part");
        writeText(manifest, manifestPrefix(directory) + hash + "\n");
        checkInterrupted();
        Files.move(runner, ready, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        Files.move(manifest, directory.resolve(MANIFEST), StandardCopyOption.ATOMIC_MOVE);
        rememberPublishedRunner(directory, source, hash);
    }

    private static long millisBetween(long start, long end) {
        return TimeUnit.NANOSECONDS.toMillis(end - start);
    }

    private void unpackKit() throws IOException, InterruptedException {
        Path complete = kit.resolve(".complete");
        if (Files.isRegularFile(complete)) return;
        Files.createDirectories(kit);
        try (var stream = new ZipInputStream(context.getAssets().open(KIT_ASSET))) {
            byte[] buffer = new byte[128 * 1024];
            for (var entry = stream.getNextEntry(); entry != null; entry = stream.getNextEntry()) {
                checkInterrupted();
                Path target = kit.resolve(entry.getName()).normalize();
                if (target.equals(kit) || !target.startsWith(kit)) throw new IOException("Invalid kit archive");
                if (entry.isDirectory()) {
                    Files.createDirectories(target);
                } else {
                    Files.createDirectories(target.getParent());
                    try (var output = Files.newOutputStream(target)) {
                        for (int count = stream.read(buffer); count != -1; count = stream.read(buffer)) {
                            checkInterrupted();
                            output.write(buffer, 0, count);
                        }
                    }
                }
                stream.closeEntry();
            }
        }
        Files.createFile(complete);
    }

    private Path generate(int index, Path stage, boolean staticModules) throws IOException, InterruptedException {
        Path generated = stage.resolve("output");
        Path marker = stage.resolve(".generated");
        if (Files.isRegularFile(marker) && hasSources(generated)) return generated;
        Files.deleteIfExists(marker);
        removeIncompleteSources(generated);
        Path log = stage.resolve("inputs.log");
        List<String> inputs = tool("python", "-S",
                kit.resolve("tools/prepare_stage.py").toString(), nativeDirectory.getAbsolutePath(),
                disc.getAbsolutePath(), stage.getParent().toString(), Integer.toString(index));
        if (staticModules) inputs.add("--static");
        try {
            run(stage, log, staticModules ? 60 : 600, inputs);
        } catch (IOException error) {
            if (!staticModules) throw error;
            checkInterrupted();
            Log.w("SOTC", "Static module preparation failed; capturing with the game loader. See " + log, error);
            return null;
        }
        run(stage, stage.resolve("recompile.log"), 1200, program("libSotcRecompile.so", "ps2_recomp",
                Collections.singletonList(stage.resolve("config.toml").toString())));
        if (!hasSources(generated)) throw new IOException("Missing recompiler output in " + stage);
        Files.createFile(marker);
        return generated;
    }

    private static boolean hasSources(Path generated) {
        return Files.isRegularFile(generated.resolve("register_functions.cpp"))
                && Files.isRegularFile(generated.resolve("ps2_recompiled_functions.h"))
                && Files.isRegularFile(generated.resolve("ps2_recompiled_stubs.h"));
    }

    private static void removeIncompleteSources(Path generated) throws IOException {
        if (!Files.isDirectory(generated)) return;
        try (var entries = Files.newDirectoryStream(generated)) {
            for (Path entry : entries) Files.delete(entry);
        }
        Files.delete(generated);
    }

    private List<Path> compile(int index, Path stage, Path generated, boolean staticModules)
            throws IOException, InterruptedException {
        long started = System.nanoTime();
        Path directory = stage.resolve("objects");
        Files.createDirectories(directory);
        Path clang = nativeDirectory.toPath().resolve("libSotcClang.so");
        Path objectPlan = stage.resolve("objects.plan");
        List<String> sharedFlags = compilerFlags();
        int firstPercent = staticModules ? 4 : index * 25 + 4;
        int compilePercent = staticModules ? 92 : 18;
        String compilerRevision = null;
        String revision = null;
        try {
            compilerRevision = StageObjectCache.compilerRevision(clang, kit, OnDevicePreparation::fileRevision);
            String recipe = StageObjectCache.recipeKey(String.join("\n", sharedFlags), FULL_PREFIX);
            revision = StageObjectCache.objectPlanRevision(generated, compilerRevision, recipe, index,
                    BATCH_MEMBERS, BATCH_BYTES, OnDevicePreparation::fileRevision);
            var cached = StageObjectCache.readObjectPlan(objectPlan, revision);
            long plannedAt = System.nanoTime();
            List<Path> objects = verifiedObjects(cached, directory);
            if (!objects.isEmpty()) {
                long verifiedAt = System.nanoTime();
                progress.accept(firstPercent + compilePercent);
                writeText(stage.resolve("compile.log"), "Batches: " + objects.size() + ", compiled: 0, reused: "
                        + objects.size() + ", workers: 0, worker_limit: 0, optimization: " + COMPILER_OPTIMIZATION + "\n"
                        + "plan_ms=" + millisBetween(started, plannedAt) + ", cache_check_ms="
                        + millisBetween(plannedAt, verifiedAt) + ", pch_ms=0, workers_ms=0, source_bytes=0, isolated=0"
                        + ", plan_reused=true\n");
                return objects;
            }
        } catch (IOException unavailable) {
            checkInterrupted();
            Log.d("SOTC", "Will plan the stage from preparation inputs", unavailable);
        }
        ArrayList<Path> sources = new ArrayList<>();
        try (var entries = Files.newDirectoryStream(generated, "*.cpp")) {
            for (Path entry : entries) sources.add(entry);
        }
        if (compilerKey == null || compilerRevision == null || !compilerRevision.equals(keyedCompilerRevision)) {
            compilerKey = StageObjectCache.compilerKey(clang, kit, COMPILER_OPTIONS, SHARED_PREFIX + "\n" + FULL_PREFIX);
            keyedCompilerRevision = compilerRevision;
        }
        String recipeKey = StageObjectCache.recipeKey(compilerKey, COMPILER_OPTIMIZATION);
        List<StageObjectCache.PriorBatch> prior = new ArrayList<>();
        // GAMECORE can reuse matching objects from the capture runners because
        // all stages now use the same options and projected declarations.
        for (int previous = index - 1; previous >= 0; previous--) {
            prior.addAll(StageObjectCache.readPlan(stage.getParent().resolve(STAGES[previous]).resolve("batches.plan")));
        }
        List<StageObjectCache.Batch> batches = StageObjectCache.plan(sources, generated, recipeKey,
                prior, BATCH_MEMBERS, BATCH_BYTES, index);
        StageObjectCache.writePlan(stage.resolve("batches.plan"), batches);
        long plannedAt = System.nanoTime();

        int batchCount = batches.size();
        List<Path> objects = new ArrayList<>(batchCount);
        boolean[] missing = new boolean[batchCount];
        boolean needsSharedPch = false;
        boolean needsFullPch = false;
        int hits = 0;
        long freshBytes = 0;
        int isolatedBatches = 0;
        for (int position = 0; position < batchCount; ++position) {
            checkInterrupted();
            StageObjectCache.Batch batch = batches.get(position);
            Path object = objectPath(directory, batch.key(), batch.reusable());
            objects.add(object);
            if (StageObjectCache.hasArtifact(object)) {
                hits++;
            } else {
                missing[position] = true;
                needsSharedPch |= batch.reusable();
                needsFullPch |= !batch.reusable();
                freshBytes += batch.bytes();
                if (batch.bytes() > BATCH_BYTES) isolatedBatches++;
            }
        }
        long verifiedAt = System.nanoTime();
        long prefixAt = verifiedAt;
        progress.accept(firstPercent + compilePercent * hits / batchCount);
        int workers = 0;
        int workerLimit = 0;
        if (hits < batchCount) {
            List<String> stageFlags = new ArrayList<>(sharedFlags);
            stageFlags.add(0, "-I" + generated);
            stageFlags.add("-ffile-prefix-map=" + generated + "=/sotc/generated");
            Path fullPch = null;
            if (needsFullPch) {
                // The registration key covers the full generated headers and compiler ABI.
                // Clang additionally checks the header timestamps.
                String registerKey = batches.get(batchCount - 1).key();
                String fullKey = StageObjectCache.prefixKey(registerKey, kit.resolve(".complete"),
                        generated.resolve(StageObjectCache.FUNCTION_HEADER),
                        generated.resolve(StageObjectCache.STUB_HEADER));
                fullPch = precompile(directory, FULL_PREFIX, stageFlags, fullKey);
            }
            Path sharedPch = null;
            if (needsSharedPch) {
                String sharedKey = StageObjectCache.prefixKey(recipeKey, kit.resolve(".complete"));
                sharedPch = precompile(stage.getParent().resolve("guest-prefix"), SHARED_PREFIX, sharedFlags, sharedKey);
            }
            prefixAt = System.nanoTime();
            ActivityManager manager = context.getSystemService(ActivityManager.class);
            ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
            if (manager != null) manager.getMemoryInfo(memory);
            workerLimit = PreparationWorkers.compilerLimit(
                    Runtime.getRuntime().availableProcessors(), memory.totalMem);
            Log.i("SOTC", "Preparation " + STAGES[index] + " compiler: optimization=" + COMPILER_OPTIMIZATION
                    + ", worker_limit=" + workerLimit + ", pending=" + (batchCount - hits)
                    + ", isolated=" + isolatedBatches + ", source_bytes=" + freshBytes);
            List<PreparationWorkers.Batch> pending = new ArrayList<>(batchCount - hits);
            for (int position : StageObjectCache.compilationOrder(batches)) {
                if (!missing[position]) continue;
                StageObjectCache.Batch batch = batches.get(position);
                String name = String.format(Locale.ROOT, "batch-%05d", position);
                Path object = objects.get(position);
                Path pch = batch.reusable() ? sharedPch : fullPch;
                List<String> flags = batch.reusable() ? sharedFlags : stageFlags;
                // Registration and unusually large functions can consume all
                // available compiler memory. Run each in isolation.
                boolean isolate = batch.bytes() > BATCH_BYTES;
                pending.add(new PreparationWorkers.Batch(isolate, () -> {
                    long batchStarted = System.nanoTime();
                    compileBatch(directory, name, object, batch, pch, flags, generated);
                    if (isolate) {
                        Log.i("SOTC", "Preparation " + STAGES[index] + " " + name + ": source_bytes="
                                + batch.bytes() + ", elapsed_ms=" + millisBetween(batchStarted, System.nanoTime()));
                    }
                    return null;
                }));
            }
            int reused = hits;
            int limit = workerLimit;
            try {
                workers = PreparationWorkers.compile(pending, limit, () -> {
                    if (manager == null) return 1;
                    manager.getMemoryInfo(memory);
                    return PreparationWorkers.memoryAdmission(limit, memory.availMem, memory.threshold, memory.lowMemory);
                }, count -> progress.accept(firstPercent + compilePercent * (reused + count) / batchCount));
            } catch (ExecutionException error) {
                Throwable reason = error.getCause();
                if (reason instanceof IOException ioException) throw ioException;
                throw new IOException("Compiler worker failed", reason);
            }
        }
        checkInterrupted();
        if (revision != null) {
            try {
                StageObjectCache.writeObjectPlan(objectPlan, revision, batches);
            } catch (IOException unavailable) {
                Log.d("SOTC", "Could not save the stage object plan", unavailable);
            }
        }
        writeText(stage.resolve("compile.log"), "Batches: " + batchCount + ", compiled: " + (batchCount - hits)
                + ", reused: " + hits + ", workers: " + workers + ", worker_limit: " + workerLimit
                + ", optimization: " + COMPILER_OPTIMIZATION + "\n"
                + "plan_ms=" + millisBetween(started, plannedAt) + ", cache_check_ms="
                + millisBetween(plannedAt, verifiedAt) + ", pch_ms=" + millisBetween(verifiedAt, prefixAt)
                + ", workers_ms=" + (workers > 0 ? millisBetween(prefixAt, System.nanoTime()) : 0)
                + ", source_bytes=" + freshBytes + ", isolated=" + isolatedBatches + ", plan_reused=false\n");
        return objects;
    }

    private static StageObjectCache.FileRevision fileRevision(Path file) throws IOException {
        try {
            // The stage and unpacked kit are app-private and preparation holds
            // the version lock. ctime detects edits even when mtime is restored.
            var stat = Os.lstat(file.toString());
            boolean directory = OsConstants.S_ISDIR(stat.st_mode);
            if (!directory && !OsConstants.S_ISREG(stat.st_mode)) {
                throw new IOException("Unexpected preparation input: " + file);
            }
            return new StageObjectCache.FileRevision(directory, stat.st_dev, stat.st_ino, stat.st_size,
                    stat.st_mtim.tv_sec, stat.st_mtim.tv_nsec, stat.st_ctim.tv_sec, stat.st_ctim.tv_nsec);
        } catch (ErrnoException unavailable) {
            throw new IOException("Could not inspect preparation input: " + file, unavailable);
        }
    }

    private Path objectPath(Path directory, String key, boolean reusable) {
        Path bucket = reusable ? objectCache.resolve(key.substring(0, 2)) : directory;
        Path object = bucket.resolve(key + ".o");
        if (reusable) sharedObjects.add(object);
        return object;
    }

    /** Drops shared objects of earlier kits and compiler recipes that this build no longer names. */
    private void pruneSharedObjects() {
        if (sharedObjects.isEmpty() || !Files.isDirectory(objectCache, LinkOption.NOFOLLOW_LINKS)) return;
        long removed = 0;
        try (var buckets = Files.list(objectCache)) {
            for (Path bucket : (Iterable<Path>) buckets::iterator) {
                if (!Files.isDirectory(bucket, LinkOption.NOFOLLOW_LINKS)) continue;
                try (var entries = Files.list(bucket)) {
                    for (Path object : (Iterable<Path>) entries::iterator) {
                        if (object.getFileName().toString().endsWith(".o") && !sharedObjects.contains(object)
                                && Files.isRegularFile(object, LinkOption.NOFOLLOW_LINKS)) {
                            removed += Files.size(object);
                            Files.delete(object);
                        }
                    }
                }
            }
        } catch (IOException error) {
            Log.w("SOTC", "Could not prune shared objects", error);
        }
        Log.i("SOTC", "Preparation removed unused shared objects: bytes=" + removed);
    }

    private List<Path> verifiedObjects(List<StageObjectCache.ObjectBatch> cached, Path directory)
            throws IOException, InterruptedException {
        List<Path> objects = new ArrayList<>(cached.size());
        for (StageObjectCache.ObjectBatch batch : cached) {
            checkInterrupted();
            Path object = objectPath(directory, batch.key(), batch.reusable());
            if (!StageObjectCache.hasArtifact(object)) return List.of();
            objects.add(object);
        }
        return objects;
    }

    private List<String> compilerFlags() {
        List<String> flags = new ArrayList<>(COMPILER_OPTIONS);
        flags.add(COMPILER_OPTIMIZATION);
        flags.add("--sysroot=" + kit.resolve("sysroot"));
        flags.add("-resource-dir=" + kit.resolve("resource"));
        flags.add("-I" + kit.resolve("include"));
        flags.add("-ffile-prefix-map=" + kit + "=/sotc/kit");
        return flags;
    }

    private Path precompile(Path directory, String prefix, List<String> flags, String key)
            throws IOException, InterruptedException {
        Files.createDirectories(directory);
        Path header = directory.resolve("prefix-" + key + ".h");
        Path pch = directory.resolve("prefix-" + key + ".pch");
        byte[] definition = prefix.getBytes(StandardCharsets.UTF_8);
        if (!Files.isRegularFile(header) || !Arrays.equals(Files.readAllBytes(header), definition)) {
            // Interrupted writes never leave a prefix whose content and PCH disagree.
            Files.deleteIfExists(pch);
            Path pending = directory.resolve("prefix.h.part");
            Files.write(pending, definition);
            Files.move(pending, header, StandardCopyOption.ATOMIC_MOVE, StandardCopyOption.REPLACE_EXISTING);
        }
        if (!StageObjectCache.hasArtifact(pch)) {
            Path partial = Files.createTempFile(directory, ".prefix-", ".pch.part");
            try {
                clang(directory, directory.resolve("prefix.log"), flags,
                        Arrays.asList("-x", "c++-header", header.toString(), "-o", partial.toString()));
                StageObjectCache.publishArtifact(partial, pch);
            } finally {
                Files.deleteIfExists(partial);
            }
        }
        return pch;
    }

    private void compileBatch(Path directory, String name, Path object, StageObjectCache.Batch batch,
                              Path pch, List<String> flags, Path generated)
            throws IOException, InterruptedException {
        Files.createDirectories(object.getParent());
        Path source = directory.resolve(name + ".cpp");
        StringBuilder contents = new StringBuilder();
        for (Path file : batch.sources()) contents.append("#include \"").append(file).append("\"\n");
        writeText(source, contents.toString());
        List<String> localFlags = new ArrayList<>(flags);
        localFlags.add("-ffile-prefix-map=" + directory + "=/sotc/objects");
        if (batch.reusable()) {
            Path declarations = directory.resolve(name + "-headers");
            Files.createDirectories(declarations);
            writeText(declarations.resolve(StageObjectCache.FUNCTION_HEADER), batch.functions());
            writeText(declarations.resolve(StageObjectCache.STUB_HEADER), batch.stubs());
            localFlags.add(0, "-I" + declarations);
            localFlags.add("-ffile-prefix-map=" + generated + "=/sotc/generated");
        }
        Path partial = Files.createTempFile(directory, name + "-", ".o.part");
        try {
            clang(directory, directory.resolve(name + ".log"), localFlags,
                    Arrays.asList("-include-pch", pch.toString(), "-c", source.toString(), "-o", partial.toString()));
            StageObjectCache.publishArtifact(partial, object);
        } finally {
            Files.deleteIfExists(partial);
        }
    }

    private void clang(Path directory, Path log, List<String> flags, List<String> task)
            throws InterruptedException, IOException {
        List<String> args = new ArrayList<>(flags);
        args.addAll(task);
        run(directory, log, 600, program("libSotcClang.so", "clang++", args));
    }

    private void link(Path stage, List<Path> objects, Path runner) throws IOException, InterruptedException {
        Path sysroot = kit.resolve("sysroot");
        Path abi = sysroot.resolve("usr/lib/aarch64-linux-android");
        Path api = abi.resolve("28");
        Path lib = kit.resolve("lib");
        Path exports = stage.resolve("runner.exports");
        writeText(exports, "{ global: main; ANativeActivity_onCreate; Java_com_genisson_sotc_NativeGameActivity_*; "
                + "avcodec_*; av_frame_*; av_packet_*; sws_*; local: *; };\n");
        Path output = stage.resolve("runner.so.part");
        Files.deleteIfExists(output);
        List<String> args = new ArrayList<>(Arrays.asList("--sysroot=" + sysroot, "-m", "aarch64linux", "-shared",
                "--fix-cortex-a53-843419", "-z", "now", "-z", "relro", "-z", "max-page-size=16384",
                "--hash-style=gnu", "--eh-frame-hdr", "--build-id=sha1", "--gc-sections", "--strip-debug",
                "--no-undefined", "--undefined=ANativeActivity_onCreate", "--version-script=" + exports,
                "--threads=2", "-soname", RUNNER, "-o", output.toString(), api.resolve("crtbegin_so.o").toString()));
        for (Path object : objects) args.add(object.toString());
        args.addAll(Arrays.asList("--whole-archive", lib.resolve("libbase.a").toString(), "--no-whole-archive", "--start-group",
                "-L" + api, "-L" + abi, "-L" + lib, "-lps2_runtime", "-lps2_iop", "-lraylib",
                "-lavcodec", "-lswscale", "-lavutil", "-Bstatic", "-lc++", "-lunwind", "-latomic", "-Bdynamic",
                lib.resolve("libclang_rt.builtins-aarch64-android.a").toString(),
                "-landroid", "-lEGL", "-lGLESv2", "-lGLESv3", "-lOpenSLES", "-llog", "-ldl", "-lm", "-lz", "-lc"));
        // Older kits lack the stub. Builds without Vulkan keep the same runtime dependencies.
        if (Files.isRegularFile(api.resolve("libvulkan.so"))) {
            args.addAll(Arrays.asList("--as-needed", "-lvulkan", "--no-as-needed"));
        }
        args.addAll(Arrays.asList("--end-group", api.resolve("crtend_so.o").toString()));
        Path response = stage.resolve("link.rsp");
        StringBuilder text = new StringBuilder();
        for (String argument : args) text.append('"').append(argument).append("\"\n");
        writeText(response, text.toString());
        run(stage, stage.resolve("link.log"), 600,
                program("libSotcLld.so", "ld.lld", Collections.singletonList("@" + response)));
        if (!output.toFile().setReadOnly()) throw new IOException("Could not protect the compiled runner");
        run(stage, stage.resolve("load.log"), 60, tool("probe", output.toString()));
        Files.move(output, runner, StandardCopyOption.ATOMIC_MOVE);
    }

    private void capture(Path stage, Path runner, String module) throws IOException, InterruptedException {
        Path dump = work.resolve(module + ".bin");
        if (Files.isRegularFile(dump) && Files.size(dump) == RAM_BYTES) return;
        Files.deleteIfExists(dump);
        Path partial = work.resolve(module + ".partial");
        Files.deleteIfExists(partial);
        run(stage, stage.resolve("capture-" + module + ".log"), 180, tool("capture", runner.toString(),
                new File(disc, DiscImageImporter.BOOT_FILE).getAbsolutePath(), partial.toString()));
        if (!Files.isRegularFile(partial) || Files.size(partial) != RAM_BYTES) {
            throw new IOException("No valid RAM capture for " + module);
        }
        Files.move(partial, dump, StandardCopyOption.ATOMIC_MOVE);
    }

    private List<String> tool(String... args) {
        ArrayList<String> command = new ArrayList<>();
        command.add(new File(nativeDirectory, TOOL).getAbsolutePath());
        Collections.addAll(command, args);
        return command;
    }

    private List<String> program(String executable, String argv0, List<String> args) {
        List<String> command = tool("run", new File(nativeDirectory, executable).getAbsolutePath(), argv0);
        command.addAll(args);
        return command;
    }

    private void run(Path directory, Path log, long seconds, List<String> command)
            throws IOException, InterruptedException {
        checkInterrupted();
        ProcessBuilder builder = new ProcessBuilder(command).directory(directory.toFile());
        builder.redirectErrorStream(true).redirectOutput(log.toFile());
        var env = builder.environment();
        env.clear();
        env.put("PATH", "/system/bin");
        env.put("LD_LIBRARY_PATH", nativeDirectory.getAbsolutePath());
        env.put("PYTHONHOME", kit.resolve("python").toString());
        env.put("PYTHONUTF8", "1");
        env.put("PYTHONDONTWRITEBYTECODE", "1");
        env.put("HOME", work.toString());
        env.put("TMPDIR", directory.toString());
        env.put("PS2X_MEMCARD_DIR", work.resolve("capture-memcards").toString());
        Process process = builder.start();
        try {
            if (!process.waitFor(seconds, TimeUnit.SECONDS)) throw new IOException("Timed out. See " + log);
            if (process.exitValue() != 0) throw new IOException("Exited " + process.exitValue() + ". See " + log);
        } finally {
            PreparationWorkers.stop(process);
        }
    }

    private static void writeText(Path path, String text) throws IOException {
        Files.write(path, text.getBytes(StandardCharsets.UTF_8));
    }

    private static void checkInterrupted() throws InterruptedException {
        if (Thread.currentThread().isInterrupted()) throw new InterruptedException();
    }
}
