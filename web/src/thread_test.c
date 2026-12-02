/* M2: the concurrency model, on wasm threads (docs/WEB_PORT_PLAN.md §13).
 *
 * The runtime's kernel is written against Win32's threading API; runtime/web/win32_wasm.c
 * implements it on Emscripten pthreads, and this program exercises that layer the way the kernel
 * will: several guest threads incrementing memory they share, atomics (including the 16-byte ones
 * the CPU's ldxp/stxp need), an event wait, and fibres - which on wasm are threads handing control
 * to each other, so their switch cost is the one number that says whether that mapping is usable.
 *
 * A pass is `[threads] ok` and exit status 0.
 */
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "recomp.h"

#define THREADS 4
#define INCREMENTS 200000
#define HOPS 100000

static int failures;
#define CHECK(x) do { if (!(x)) { printf("[threads] FAILED: %s (line %d)\n", #x, __LINE__); failures++; } } while (0)

/* Linear memory, so every thread sees it: that is the first thing to prove. */
static volatile long long locked_counter, atomic_counter;
static u128 wide_counter;
static volatile int event_seen;
static volatile u64 woke_ns;      /* (stamped by the waiter itself: the join is not the wake) */
static CRITICAL_SECTION cs;
static HANDLE event_h;

static u64 now_ns(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (u64)t.QuadPart;
}

static DWORD WINAPI inc_locked(LPVOID p) {
    (void)p;
    for (int i = 0; i < INCREMENTS; i++) { EnterCriticalSection(&cs); locked_counter++; LeaveCriticalSection(&cs); }
    return 0;
}

static DWORD WINAPI inc_atomic(LPVOID p) {
    (void)p;
    for (int i = 0; i < INCREMENTS; i++) __atomic_fetch_add(&atomic_counter, 1, __ATOMIC_RELAXED);
    return 0;
}

/* ldxp/stxp's shape: a 16-byte read-modify-write, which wasm has no instruction for and libatomic
 * does with a lock. On threads that lock is in shared memory, which is what makes it correct here. */
static DWORD WINAPI inc_wide(LPVOID p) {
    (void)p;
    for (int i = 0; i < INCREMENTS / 10; i++) __atomic_fetch_add(&wide_counter, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static volatile u64 started_ns, parked_ns;

static DWORD WINAPI waiter(LPVOID p) {
    (void)p;
    started_ns = now_ns();
    WaitForSingleObject(event_h, INFINITE);
    woke_ns = now_ns();
    event_seen = 1;
    return 0;
}

/* The same, but stamped just before it parks: separates a thread's start-up from its wake. */
static volatile u64 parked2_ns, woke2_ns;
static HANDLE event2_h;
static DWORD WINAPI waiter2(LPVOID p) {
    (void)p;
    parked2_ns = now_ns();
    WaitForSingleObject(event2_h, INFINITE);
    woke2_ns = now_ns();
    return 0;
}

static void threads_and_atomics(void) {
    InitializeCriticalSection(&cs);
    HANDLE t[THREADS];
    for (int i = 0; i < THREADS; i++) t[i] = CreateThread(NULL, 0, inc_locked, NULL, 0, NULL);
    for (int i = 0; i < THREADS; i++) { WaitForSingleObject(t[i], INFINITE); CloseHandle(t[i]); }
    printf("[threads] %d threads, %d locked increments each: %lld\n", THREADS, INCREMENTS, locked_counter);
    CHECK(locked_counter == (long long)THREADS * INCREMENTS);

    for (int i = 0; i < THREADS; i++) t[i] = CreateThread(NULL, 0, inc_atomic, NULL, 0, NULL);
    for (int i = 0; i < THREADS; i++) { WaitForSingleObject(t[i], INFINITE); CloseHandle(t[i]); }
    printf("[threads] %d threads, %d atomic increments each: %lld\n", THREADS, INCREMENTS, atomic_counter);
    CHECK(atomic_counter == (long long)THREADS * INCREMENTS);

    for (int i = 0; i < THREADS; i++) t[i] = CreateThread(NULL, 0, inc_wide, NULL, 0, NULL);
    for (int i = 0; i < THREADS; i++) { WaitForSingleObject(t[i], INFINITE); CloseHandle(t[i]); }
    unsigned long long wide = (unsigned long long)__atomic_load_n(&wide_counter, __ATOMIC_SEQ_CST);
    printf("[threads] 128-bit fetch_add on %d threads: %llu\n", THREADS, wide);
    CHECK(wide == (unsigned long long)THREADS * (INCREMENTS / 10));
}

static void event_wait(void) {
    event_h = CreateEventA(NULL, FALSE, FALSE, NULL);
    CHECK(event_h != NULL);
    u64 created = now_ns();
    HANDLE t = CreateThread(NULL, 0, waiter, NULL, 0, NULL);
    while (!started_ns) Sleep(1);        /* (a worker's first instruction) */
    started_ns -= created;
    Sleep(20);                           /* (let it park) */
    u64 t0 = now_ns();
    SetEvent(event_h);
    WaitForSingleObject(t, INFINITE);
    CloseHandle(t);
    printf("[threads] thread: %.1f ms to its first instruction, then the event woke it in %.1f us\n",
           (double)started_ns / 1e6, (double)(woke_ns - t0) / 1000.0);
    CHECK(event_seen == 1);

    /* and a second one, to tell a one-off start-up cost from the cost of a wake */
    event2_h = CreateEventA(NULL, FALSE, FALSE, NULL);
    u64 created2 = now_ns();
    HANDLE t2 = CreateThread(NULL, 0, waiter2, NULL, 0, NULL);
    while (!parked2_ns) Sleep(1);
    u64 parked = parked2_ns - created2;
    Sleep(20);
    u64 t1 = now_ns();
    SetEvent(event2_h);
    WaitForSingleObject(t2, INFINITE);
    CloseHandle(t2);
    printf("[threads] a second thread: %.1f ms to park, then a %.1f us wake\n",
           (double)parked / 1e6, (double)(woke2_ns - t1) / 1000.0);
}

/* Eight threads at once: is the 240 ms a per-thread cost, or the cost of one thread while the
 * others are not yet in flight? A game creates its threads in a loop at boot, so this is the
 * number that decides whether one host thread per guest thread is viable. */
#define BATCH 8
static volatile u64 batch_start[BATCH];
static volatile int batch_n;
static DWORD WINAPI batch_thread(LPVOID p) {
    batch_start[(int)(intptr_t)p] = now_ns();
    __atomic_add_fetch(&batch_n, 1, __ATOMIC_SEQ_CST);
    return 0;
}

static void thread_start_cost(void) {
    u64 t0 = now_ns();
    HANDLE h[BATCH];
    for (int i = 0; i < BATCH; i++) h[i] = CreateThread(NULL, 0, batch_thread, (LPVOID)(intptr_t)i, 0, NULL);
    while (__atomic_load_n(&batch_n, __ATOMIC_SEQ_CST) < BATCH) Sleep(1);
    u64 first = 0, last = 0;
    for (int i = 0; i < BATCH; i++) {
        if (!first || batch_start[i] < first) first = batch_start[i];
        if (batch_start[i] > last) last = batch_start[i];
    }
    for (int i = 0; i < BATCH; i++) WaitForSingleObject(h[i], INFINITE);
    printf("[threads] %d threads created at once: the first ran after %.1f ms, the last after %.1f ms\n",
           BATCH, (double)(first - t0) / 1e6, (double)(last - t0) / 1e6);
}

/* ---- fibres -------------------------------------------------------------------------------- */
static LPVOID fiber_main_f, fiber_worker_f;

static void WINAPI fiber_worker(LPVOID p) {
    (void)p;
    for (int i = 0; i < HOPS; i++) SwitchToFiber(fiber_main_f);
}

static void fibers(void) {
    fiber_main_f = ConvertThreadToFiber(NULL);
    CHECK(fiber_main_f != NULL);
    fiber_worker_f = CreateFiber(1u << 20, fiber_worker, NULL);
    CHECK(fiber_worker_f != NULL);
    u64 t0 = now_ns();
    for (int i = 0; i < HOPS; i++) SwitchToFiber(fiber_worker_f);
    u64 elapsed = now_ns() - t0;
    double per = (double)elapsed / (2.0 * HOPS);
    printf("[threads] fibres: %d handoffs each way, %.0f ns per switch (a stack switch is ~100 ns)\n", HOPS, per);
    CHECK(per > 0.0 && per < 200000.0);   /* (anything slower than 200 us would not be usable) */
}

int main(void) {
    printf("[threads] M2: %d threads, wasm32, %s\n", THREADS, __DATE__);
    threads_and_atomics();
    thread_start_cost();
    event_wait();
    fibers();
    if (failures) {
        printf("[threads] FAILED: %d check(s)\n", failures);
        return 1;
    }
    printf("[threads] ok\n");
    return 0;
}
