package com.genisson.sotc;

import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorCompletionService;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.function.IntConsumer;
import java.util.function.IntSupplier;

/** Admits compiler batches and waits for workers to release their scratch files on cancellation. */
final class PreparationWorkers {
    private static final long MIB = 1024L * 1024;
    private static final long GIB = 1024 * MIB;

    record Batch(boolean isolated, Callable<Void> compile) {}

    static int compilerLimit(int cores, long totalMemory) {
        if (cores < 2 || totalMemory <= 0) return 1;
        if (cores >= 8 && totalMemory >= 7 * GIB) return 6;
        return cores >= 6 && totalMemory >= 6 * GIB ? 4 : 2;
    }

    static int memoryAdmission(int limit, long available, long threshold, boolean lowMemory) {
        long headroom = available - Math.max(threshold, 0);
        if (lowMemory || available < GIB || headroom < 512 * MIB) return 1;
        if (limit >= 6 && headroom >= 1536 * MIB) {
            if (available >= 2560 * MIB) return 6;
            if (available >= 2304 * MIB) return 5;
        }
        if (limit >= 4 && available >= 2 * GIB && headroom >= GIB) return 4;
        return Math.min(limit, 2);
    }

    /** Holds pending work in the dispatcher so lowered admission applies before the next start. */
    static int compile(List<Batch> pending, int limit, IntSupplier admission, IntConsumer onComplete)
            throws InterruptedException, ExecutionException {
        ExecutorService pool = Executors.newFixedThreadPool(limit);
        var completions = new ExecutorCompletionService<Void>(pool);
        int running = 0;
        int peak = 0;
        int next = 0;
        int completed = 0;
        boolean isolatedRunning = false;
        try {
            while (next < pending.size() || running > 0) {
                if (Thread.currentThread().isInterrupted()) throw new InterruptedException();
                Batch batch = next < pending.size() ? pending.get(next) : null;
                // A lone batch can always make progress. Under pressure we wait
                // for one of our own in-flight compilers before admitting more.
                if (batch != null && !isolatedRunning && (running == 0
                        || (!batch.isolated() && running < limit && running < admission.getAsInt()))) {
                    completions.submit(batch.compile());
                    isolatedRunning = batch.isolated();
                    next++;
                    running++;
                    peak = Math.max(peak, running);
                } else {
                    completions.take().get();
                    isolatedRunning = false;
                    running--;
                    onComplete.accept(++completed);
                }
            }
            return peak;
        } finally {
            stop(pool);
        }
    }

    static void stop(Process process) {
        if (process.isAlive()) process.destroyForcibly();
        boolean interrupted = false;
        try {
            while (true) {
                try {
                    process.waitFor();
                    return;
                } catch (InterruptedException error) {
                    interrupted = true;
                }
            }
        } finally {
            if (interrupted) Thread.currentThread().interrupt();
        }
    }

    static void stop(ExecutorService workers) {
        workers.shutdownNow();
        boolean interrupted = false;
        try {
            while (!workers.isTerminated()) {
                try {
                    workers.awaitTermination(Long.MAX_VALUE, TimeUnit.NANOSECONDS);
                } catch (InterruptedException error) {
                    interrupted = true;
                }
            }
        } finally {
            if (interrupted) Thread.currentThread().interrupt();
        }
    }
}
