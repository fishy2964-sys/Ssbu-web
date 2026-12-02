/* The wasm32 port of the runtime's Win32 layer (runtime/web/include/windows.h): threads, events,
 * waits, critical sections, condition variables, the clock, and fibres as threads that hand
 * control to each other.
 *
 * It is the third implementation of the same surface: runtime/linux/win32.c on pthreads and raw
 * stack switches, runtime/macos/ on Mach threads and one of its own. The runtime above it does not
 * change, which is the point of porting the API rather than the callers.
 *
 * Emscripten's pthreads are real host threads over a SharedArrayBuffer, so a global in the linear
 * memory is shared by all of them and atomics are real: what the kernel needs. The one thing wasm
 * cannot do is switch a stack from C, so a fibre here is a parked thread and SwitchToFiber is a
 * wake plus a block - see §13 for what that costs.
 */
#include <windows.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

/* ---- objects: a thread or an event, as an opaque handle ------------------------------------ */
typedef struct Obj {
    int type;                       /* 1 thread, 2 event */
    pthread_mutex_t m;
    pthread_cond_t cv;
    int signaled, manual, refs;
    LPTHREAD_START_ROUTINE fn;
    void *param;
    pthread_t tid;
    struct Obj *next;
} Obj;

static pthread_mutex_t objects_m = PTHREAD_MUTEX_INITIALIZER;
static Obj *objects;                /* (kept for the process's life: handles are not recycled) */

static Obj *new_obj(int type) {
    Obj *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    o->type = type;
    o->refs = 1;
    pthread_mutex_init(&o->m, NULL);
    pthread_cond_init(&o->cv, NULL);
    pthread_mutex_lock(&objects_m);
    o->next = objects;
    objects = o;
    pthread_mutex_unlock(&objects_m);
    return o;
}

static Obj *obj_of(HANDLE h, int type) {
    Obj *o = (Obj *)h;
    if (!o || (type && o->type != type)) return NULL;
    return o;
}

void InitializeCriticalSection(CRITICAL_SECTION *cs) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&cs->m, &a);
    pthread_mutexattr_destroy(&a);
}

void WakeConditionVariable(CONDITION_VARIABLE *cv) { pthread_cond_signal(&cv->cv); }
void WakeAllConditionVariable(CONDITION_VARIABLE *cv) { pthread_cond_broadcast(&cv->cv); }

BOOL SleepConditionVariableCS(CONDITION_VARIABLE *cv, CRITICAL_SECTION *cs, DWORD ms) {
    if (ms == INFINITE) {
        pthread_cond_wait(&cv->cv, &cs->m);
        return TRUE;
    }
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_sec += ms / 1000;
    until.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
    return pthread_cond_timedwait(&cv->cv, &cs->m, &until) != ETIMEDOUT;
}

/* ---- threads ------------------------------------------------------------------------------- */
static void *thread_main(void *p) {
    Obj *o = p;
    o->fn(o->param);
    pthread_mutex_lock(&o->m);
    o->signaled = 1;                /* (finished: a wait on the handle returns) */
    pthread_cond_broadcast(&o->cv);
    pthread_mutex_unlock(&o->m);
    return NULL;
}

HANDLE CreateThread(void *security, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID param, DWORD flags, DWORD *id) {
    (void)security; (void)flags;
    Obj *o = new_obj(1);
    if (!o) return NULL;
    o->fn = fn;
    o->param = param;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (stack) pthread_attr_setstacksize(&a, (size_t)stack);
    if (pthread_create(&o->tid, &a, thread_main, o) != 0) {
        pthread_attr_destroy(&a);
        CloseHandle(o);
        return NULL;
    }
    pthread_attr_destroy(&a);
    if (id) *id = (DWORD)(uintptr_t)o->tid;
    return o;
}

__attribute__((noreturn)) void ExitThread(DWORD code) {
    (void)code;
    pthread_exit(NULL);
}

HANDLE GetCurrentThread(void) {
    /* (a handle that only means "this thread": waits on it are not a thing the runtime does) */
    static __thread Obj self;
    if (!self.type) {
        self.type = 1;
        self.refs = 1;
        pthread_mutex_init(&self.m, NULL);
        pthread_cond_init(&self.cv, NULL);
    }
    return &self;
}

DWORD GetCurrentThreadId(void) { return (DWORD)(uintptr_t)pthread_self(); }

DWORD Sleep(DWORD ms) {
    struct timespec t = {(time_t)(ms / 1000), (long)(ms % 1000) * 1000000L};
    nanosleep(&t, NULL);
    return 0;
}

void SwitchToThread(void) { sched_yield(); }

DWORD WaitForSingleObject(HANDLE h, DWORD ms) {
    Obj *o = obj_of(h, 0);
    if (!o) return WAIT_FAILED;
    pthread_mutex_lock(&o->m);
    if (ms == INFINITE) {
        while (!o->signaled) pthread_cond_wait(&o->cv, &o->m);
    } else if (ms) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += ms / 1000;
        until.tv_nsec += (long)(ms % 1000) * 1000000L;
        if (until.tv_nsec >= 1000000000L) { until.tv_sec++; until.tv_nsec -= 1000000000L; }
        while (!o->signaled && pthread_cond_timedwait(&o->cv, &o->m, &until) != ETIMEDOUT) {}
    }
    int got = o->signaled;
    if (got && o->type == 2 && !o->manual) o->signaled = 0;
    pthread_mutex_unlock(&o->m);
    return got ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
}

BOOL CloseHandle(HANDLE h) {
    Obj *o = obj_of(h, 0);
    if (!o) return FALSE;
    if (o == GetCurrentThread()) return TRUE;
    if (--o->refs > 0) return TRUE;
    pthread_mutex_lock(&objects_m);
    for (Obj **p = &objects; *p; p = &(*p)->next)
        if (*p == o) { *p = o->next; break; }
    pthread_mutex_unlock(&objects_m);
    pthread_mutex_destroy(&o->m);
    pthread_cond_destroy(&o->cv);
    free(o);
    return TRUE;
}

/* ---- events -------------------------------------------------------------------------------- */
HANDLE CreateEventA(void *security, BOOL manual_reset, BOOL initial, const char *name) {
    (void)security; (void)name;
    Obj *o = new_obj(2);
    if (!o) return NULL;
    o->manual = manual_reset;
    o->signaled = initial;
    return o;
}

BOOL SetEvent(HANDLE h) {
    Obj *o = obj_of(h, 2);
    if (!o) return FALSE;
    pthread_mutex_lock(&o->m);
    o->signaled = 1;
    pthread_cond_broadcast(&o->cv);
    pthread_mutex_unlock(&o->m);
    return TRUE;
}

BOOL ResetEvent(HANDLE h) {
    Obj *o = obj_of(h, 2);
    if (!o) return FALSE;
    pthread_mutex_lock(&o->m);
    o->signaled = 0;
    pthread_mutex_unlock(&o->m);
    return TRUE;
}

/* ---- time ---------------------------------------------------------------------------------- */
BOOL QueryPerformanceCounter(LARGE_INTEGER *t) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    t->QuadPart = (int64_t)now.tv_sec * 1000000000 + now.tv_nsec;
    return TRUE;
}

BOOL QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 1000000000; return TRUE; }

/* ---- fibres: a parked thread, woken and blocked by SwitchToFiber ---------------------------- */
typedef struct Fiber {
    pthread_mutex_t m;
    pthread_cond_t cv;
    unsigned go, taken;             /* switches granted, switches taken (the handoff itself) */
    int done;
    void *param;
    LPFIBER_START_ROUTINE fn;
    pthread_t tid;
    struct Fiber *next;
} Fiber;

static __thread Fiber *current_fiber;

static void fiber_grant(Fiber *f) {
    pthread_mutex_lock(&f->m);
    f->go++;
    pthread_cond_signal(&f->cv);
    pthread_mutex_unlock(&f->m);
}

/* Wait until control is handed here, and take exactly one grant. */
static void fiber_take(Fiber *f) {
    pthread_mutex_lock(&f->m);
    while (f->taken >= f->go) pthread_cond_wait(&f->cv, &f->m);
    f->taken++;
    pthread_mutex_unlock(&f->m);
}

static void *fiber_main(void *p) {
    Fiber *f = p;
    current_fiber = f;
    fiber_take(f);                  /* (the first SwitchToFiber) */
    f->fn(f->param);
    pthread_mutex_lock(&f->m);
    f->done = 1;
    pthread_mutex_unlock(&f->m);
    fprintf(stderr, "[fiber] a fibre's start routine returned\n");
    return NULL;                    /* (as Windows: the thread ends) */
}

LPVOID ConvertThreadToFiberEx(LPVOID param, DWORD flags) {
    (void)flags;
    if (current_fiber) return current_fiber;
    Fiber *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->param = param;
    pthread_mutex_init(&f->m, NULL);
    pthread_cond_init(&f->cv, NULL);
    current_fiber = f;
    return f;
}

LPVOID ConvertThreadToFiber(LPVOID param) { return ConvertThreadToFiberEx(param, 0); }

LPVOID CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE fn, LPVOID param) {
    (void)commit; (void)flags;
    Fiber *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->param = param;
    f->fn = fn;
    pthread_mutex_init(&f->m, NULL);
    pthread_cond_init(&f->cv, NULL);
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    if (reserve) pthread_attr_setstacksize(&a, (size_t)reserve);
    if (pthread_create(&f->tid, &a, fiber_main, f) != 0) {
        pthread_attr_destroy(&a);
        free(f);
        return NULL;
    }
    pthread_attr_destroy(&a);
    return f;
}

LPVOID CreateFiber(SIZE_T stack, LPFIBER_START_ROUTINE fn, LPVOID param) { return CreateFiberEx(stack, stack, 0, fn, param); }

void SwitchToFiber(LPVOID fiber) {
    Fiber *me = current_fiber, *next = fiber;
    if (!next) return;
    if (me == next) return;
    if (me) fiber_grant(next);
    else fiber_take(next);          /* (a thread switching for the first time: just wait for it) */
    current_fiber = next;
    if (me) fiber_take(me);
}

void DeleteFiber(LPVOID fiber) {
    Fiber *f = fiber;
    if (!f || f == current_fiber) return;
    pthread_mutex_destroy(&f->m);
    pthread_cond_destroy(&f->cv);
    free(f);
}

BOOL IsThreadAFiber(void) { return current_fiber != NULL; }
PVOID GetFiberData(void) { return current_fiber ? current_fiber->param : NULL; }
PVOID GetCurrentFiber(void) { return current_fiber; }
