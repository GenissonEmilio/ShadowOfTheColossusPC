package com.genisson.sotc;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicBoolean;

public final class PreparationWorkersTest {
    public static void main(String[] args) throws Exception {
        verifyProcessCleanup();
        verifyWorkerCleanup();
        verifyMemoryPolicy();
        verifyAdaptiveBatches();
        System.out.println("Preparation cancellation and memory admission tests passed.");
    }

    private static void verifyMemoryPolicy() {
        long gib = 1024L * 1024 * 1024;
        check(PreparationWorkers.compilerLimit(8, 4 * gib) == 2, "4 GiB device must cap at two");
        check(PreparationWorkers.compilerLimit(6, 6 * gib) == 4, "large device can admit four");
        check(PreparationWorkers.compilerLimit(8, 7 * gib) == 6, "eight cores and 7 GiB can admit six");
        check(PreparationWorkers.compilerLimit(7, 7 * gib) == 4, "six compilers require at least eight cores");
        check(PreparationWorkers.compilerLimit(8, 7 * gib - 1) == 4, "six compilers require at least 7 GiB total");
        check(PreparationWorkers.compilerLimit(1, 8 * gib) == 1, "single core must compile in series");
        check(PreparationWorkers.compilerLimit(8, 0) == 1, "unknown memory must compile in series");
        check(PreparationWorkers.memoryAdmission(2, 2 * gib, gib / 4, true) == 1,
                "Android low-memory signal must override available memory");
        check(PreparationWorkers.memoryAdmission(2, gib / 2, gib / 4, false) == 1,
                "limited available memory must defer parallel starts");
        check(PreparationWorkers.memoryAdmission(2, gib, 3 * gib / 4, false) == 1,
                "headroom over the system threshold must be reserved");
        check(PreparationWorkers.memoryAdmission(2, 2 * gib, gib / 2, false) == 2,
                "a 4 GiB device with headroom can run two batches");
        check(PreparationWorkers.memoryAdmission(4, 2 * gib, 3 * gib / 2, false) == 2,
                "four compilers require more headroom than two");
        check(PreparationWorkers.memoryAdmission(4, 2 * gib, gib / 2, false) == 4,
                "admission can recover when headroom improves");
        check(PreparationWorkers.memoryAdmission(6, 5 * gib / 2, gib, false) == 6,
                "six compilers can start with enough available memory and headroom");
        check(PreparationWorkers.memoryAdmission(6, 5 * gib / 2 - 1, gib / 2, false) == 5,
                "available memory can limit six compilers to five");
        check(PreparationWorkers.memoryAdmission(6, 9 * gib / 4, 3 * gib / 4, false) == 5,
                "five compilers can start with enough memory and headroom");
        check(PreparationWorkers.memoryAdmission(6, 9 * gib / 4 - 1, gib / 2, false) == 4,
                "five compilers require at least 2.25 GiB available");
        check(PreparationWorkers.memoryAdmission(6, 5 * gib / 2, gib + 1, false) == 4,
                "headroom above the system threshold can limit six compilers to four");
        check(PreparationWorkers.memoryAdmission(6, 2 * gib, 3 * gib / 2, false) == 2,
                "a six-compiler device can fall back to two under memory pressure");
        check(PreparationWorkers.memoryAdmission(6, 5 * gib / 2, gib, true) == 1,
                "Android low-memory signal also overrides a six-compiler limit");
    }

    private static void verifyAdaptiveBatches() throws Exception {
        CountDownLatch firstPair = new CountDownLatch(2);
        CountDownLatch releaseFirst = new CountDownLatch(1);
        CountDownLatch releaseSecond = new CountDownLatch(1);
        CountDownLatch pressureSampled = new CountDownLatch(1);
        CountDownLatch thirdStarted = new CountDownLatch(1);
        CountDownLatch releaseThird = new CountDownLatch(1);
        CountDownLatch isolatedStarted = new CountDownLatch(1);
        CountDownLatch releaseIsolated = new CountDownLatch(1);
        CountDownLatch lastStarted = new CountDownLatch(1);
        AtomicBoolean pressure = new AtomicBoolean();
        List<Integer> completions = new ArrayList<>();
        List<PreparationWorkers.Batch> batches = List.of(
                heldBatch(false, firstPair, releaseFirst),
                heldBatch(false, firstPair, releaseSecond),
                heldBatch(false, thirdStarted, releaseThird),
                heldBatch(true, isolatedStarted, releaseIsolated),
                heldBatch(false, lastStarted, new CountDownLatch(0)));

        var dispatcher = Executors.newSingleThreadExecutor();
        try {
            var peak = dispatcher.submit(() -> PreparationWorkers.compile(batches, 2, () -> {
                if (!pressure.get()) return 2;
                pressureSampled.countDown();
                return 1;
            }, completions::add));
            await(firstPair, "both compiler slots should be available");
            pressure.set(true);
            releaseFirst.countDown();
            await(pressureSampled, "admission was not reconsidered after the first batch finished");
            check(!thirdStarted.await(80, TimeUnit.MILLISECONDS), "started a parallel batch under pressure");
            releaseSecond.countDown();
            await(thirdStarted, "pressure prevented forward progress with no workers");
            pressure.set(false);
            check(!isolatedStarted.await(80, TimeUnit.MILLISECONDS), "an isolated batch overlapped regular work");
            releaseThird.countDown();
            await(isolatedStarted, "isolated batch did not start after regular work completed");
            check(!lastStarted.await(80, TimeUnit.MILLISECONDS), "regular work overlapped an isolated batch");
            releaseIsolated.countDown();
            check(peak.get(5, TimeUnit.SECONDS) == 2, "unexpected peak compiler count");
            check(completions.equals(List.of(1, 2, 3, 4, 5)), "missing or unordered completion progress");
        } finally {
            releaseFirst.countDown();
            releaseSecond.countDown();
            releaseThird.countDown();
            releaseIsolated.countDown();
            PreparationWorkers.stop(dispatcher);
        }
    }

    private static PreparationWorkers.Batch heldBatch(boolean isolate, CountDownLatch started,
                                                       CountDownLatch release) {
        return new PreparationWorkers.Batch(isolate, () -> {
            started.countDown();
            await(release, "test batch was not released");
            return null;
        });
    }

    private static void verifyProcessCleanup() throws Exception {
        DeferredExit process = new DeferredExit();
        CountDownLatch finished = new CountDownLatch(1);
        AtomicBoolean preservedInterrupt = new AtomicBoolean();
        Thread cleanup = new Thread(() -> {
            PreparationWorkers.stop(process);
            preservedInterrupt.set(Thread.currentThread().isInterrupted());
            finished.countDown();
        });
        cleanup.start();
        try {
            await(process.signalled, "process was not killed");
            await(process.waiting, "cleanup did not wait for process exit");
            cleanup.interrupt();
            check(!finished.await(80, TimeUnit.MILLISECONDS), "cleanup returned while process was still alive");
        } finally {
            process.exited.countDown();
            cleanup.join(5000);
        }
        check(!cleanup.isAlive() && preservedInterrupt.get(), "process cleanup lost interrupt status");
    }

    private static void verifyWorkerCleanup() throws Exception {
        var pool = Executors.newSingleThreadExecutor();
        CountDownLatch running = new CountDownLatch(1);
        CountDownLatch interrupted = new CountDownLatch(1);
        CountDownLatch release = new CountDownLatch(1);
        CountDownLatch finished = new CountDownLatch(1);
        AtomicBoolean preservedInterrupt = new AtomicBoolean();
        pool.submit(() -> {
            running.countDown();
            while (true) {
                try {
                    release.await();
                    return;
                } catch (InterruptedException error) {
                    interrupted.countDown();
                }
            }
        });
        Thread cleanup = new Thread(() -> {
            PreparationWorkers.stop(pool);
            preservedInterrupt.set(Thread.currentThread().isInterrupted());
            finished.countDown();
        });
        try {
            await(running, "test worker did not start");
            cleanup.start();
            await(interrupted, "worker did not receive cancellation");
            cleanup.interrupt();
            check(!finished.await(80, TimeUnit.MILLISECONDS), "cleanup returned while a worker was still running");
        } finally {
            release.countDown();
            pool.shutdownNow();
            cleanup.join(5000);
        }
        check(!cleanup.isAlive() && pool.isTerminated() && preservedInterrupt.get(),
                "worker cleanup lost interrupt status or left a worker alive");
    }

    private static void await(CountDownLatch latch, String message) throws InterruptedException {
        check(latch.await(5, TimeUnit.SECONDS), message);
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static final class DeferredExit extends Process {
        final CountDownLatch signalled = new CountDownLatch(1);
        final CountDownLatch waiting = new CountDownLatch(1);
        final CountDownLatch exited = new CountDownLatch(1);

        @Override public OutputStream getOutputStream() { return new ByteArrayOutputStream(); }
        @Override public InputStream getInputStream() { return new ByteArrayInputStream(new byte[0]); }
        @Override public InputStream getErrorStream() { return new ByteArrayInputStream(new byte[0]); }
        @Override public boolean isAlive() { return exited.getCount() != 0; }
        @Override public int exitValue() {
            if (isAlive()) throw new IllegalThreadStateException();
            return 137;
        }
        @Override public int waitFor() throws InterruptedException {
            waiting.countDown();
            exited.await();
            return exitValue();
        }
        @Override public void destroy() { signalled.countDown(); }
        @Override public Process destroyForcibly() { destroy(); return this; }
    }
}
