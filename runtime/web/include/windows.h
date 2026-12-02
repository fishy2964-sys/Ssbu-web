/* <windows.h> for wasm32: the concurrency part of what runtime/include/windows.h gives the Linux
 * and macOS builds (docs/WEB_PORT_PLAN.md §13).
 *
 * The runtime is written against Win32, and each port supplies it: runtime/linux/include/windows.h
 * implements it on pthreads and Win32 fibres with a hand-written stack switch
 * (runtime/linux/win32.c's rt_fiber_switch), runtime/macos/ has its own. wasm32 has pthreads and
 * no way to switch stacks in C, so the second part is where this header differs - see the fibres
 * at the bottom and §13 for the trade-off and the measurement.
 *
 * Only what M2 needs is here: threads, events, waits, critical sections, condition variables,
 * sleeps, the clock, and fibres. Files, directories, timers' APC forms, the CRT's wide-character
 * functions and the rest of the API arrive with the loader and the kernel (Phase 3).
 */
#pragma once
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>

#define WINAPI
#define CALLBACK
#define TRUE 1
#define FALSE 0
#define INFINITE 0xFFFFFFFFu
#define WAIT_OBJECT_0 0
#define WAIT_TIMEOUT 0x102u
#define WAIT_FAILED 0xFFFFFFFFu
#define ERROR_INVALID_HANDLE 6
#define ERROR_NOT_ENOUGH_MEMORY 8
#define FIBER_FLAG_FLOAT_SWITCH 0x1

typedef uint8_t BYTE;
typedef uint16_t WORD;
typedef uint32_t DWORD;
typedef uint64_t SIZE_T;
typedef uint32_t UINT;
typedef int BOOL;
typedef int32_t LONG;
typedef uint32_t ULONG;
typedef void *HANDLE;
typedef void *LPVOID;
typedef void *PVOID;
typedef char *LPSTR;
typedef const char *LPCSTR;

typedef union LARGE_INTEGER { int64_t QuadPart; } LARGE_INTEGER, *PLARGE_INTEGER;

/* Recursive, as on Windows: Enter may be called again by the thread that holds it. */
typedef struct CRITICAL_SECTION { pthread_mutex_t m; } CRITICAL_SECTION, *LPCRITICAL_SECTION;
void InitializeCriticalSection(CRITICAL_SECTION *cs);
static inline BOOL InitializeCriticalSectionAndSpinCount(CRITICAL_SECTION *cs, DWORD spin) { (void)spin; InitializeCriticalSection(cs); return TRUE; }
static inline void EnterCriticalSection(CRITICAL_SECTION *cs) { pthread_mutex_lock(&cs->m); }
static inline void LeaveCriticalSection(CRITICAL_SECTION *cs) { pthread_mutex_unlock(&cs->m); }
static inline BOOL TryEnterCriticalSection(CRITICAL_SECTION *cs) { return pthread_mutex_trylock(&cs->m) == 0; }
static inline void DeleteCriticalSection(CRITICAL_SECTION *cs) { pthread_mutex_destroy(&cs->m); }

/* A condition variable on a real pthread one (the Linux port has a futex sequence number, which
 * wasm has no synchronous equivalent for). Spurious wake-ups are allowed, as Windows' are. */
typedef struct CONDITION_VARIABLE { pthread_cond_t cv; } CONDITION_VARIABLE, *PCONDITION_VARIABLE;
#define CONDITION_VARIABLE_INIT {PTHREAD_COND_INITIALIZER}
static inline void InitializeConditionVariable(CONDITION_VARIABLE *cv) { pthread_cond_init(&cv->cv, NULL); }
void WakeConditionVariable(CONDITION_VARIABLE *cv);
void WakeAllConditionVariable(CONDITION_VARIABLE *cv);
BOOL SleepConditionVariableCS(CONDITION_VARIABLE *cv, CRITICAL_SECTION *cs, DWORD ms);

/* ---- threads ------------------------------------------------------------------------------- */
typedef DWORD (WINAPI *LPTHREAD_START_ROUTINE)(LPVOID param);
HANDLE CreateThread(void *security, SIZE_T stack, LPTHREAD_START_ROUTINE fn, LPVOID param, DWORD flags, DWORD *id);
__attribute__((noreturn)) void ExitThread(DWORD code);
HANDLE GetCurrentThread(void);
DWORD GetCurrentThreadId(void);
DWORD Sleep(DWORD ms);
void SwitchToThread(void);
DWORD WaitForSingleObject(HANDLE h, DWORD ms);
BOOL CloseHandle(HANDLE h);

/* ---- events -------------------------------------------------------------------------------- */
HANDLE CreateEventA(void *security, BOOL manual_reset, BOOL initial, const char *name);
static inline HANDLE CreateEventW(void *security, BOOL manual_reset, BOOL initial, const uint16_t *name) {
    (void)name; return CreateEventA(security, manual_reset, initial, NULL);
}
BOOL SetEvent(HANDLE h);
BOOL ResetEvent(HANDLE h);

/* ---- time ---------------------------------------------------------------------------------- */
BOOL QueryPerformanceCounter(LARGE_INTEGER *t);
BOOL QueryPerformanceFrequency(LARGE_INTEGER *f);

/* ---- fibres, which on wasm are threads that hand control to each other ---------------------- */
/* A fibre is a host thread with its own stack, parked until it is switched to. SwitchToFiber
 * wakes the target and blocks the caller until the target switches back - the cost of a thread
 * wake-up rather than of a stack switch, and the one architectural difference this port makes
 * (§13). The API is Windows', so runtime/hle_fiber.c and the kernel above it are unchanged. */
typedef void (WINAPI *LPFIBER_START_ROUTINE)(LPVOID param);
LPVOID ConvertThreadToFiberEx(LPVOID param, DWORD flags);
LPVOID ConvertThreadToFiber(LPVOID param);
LPVOID CreateFiberEx(SIZE_T commit, SIZE_T reserve, DWORD flags, LPFIBER_START_ROUTINE fn, LPVOID param);
LPVOID CreateFiber(SIZE_T stack, LPFIBER_START_ROUTINE fn, LPVOID param);
void SwitchToFiber(LPVOID fiber);
void DeleteFiber(LPVOID fiber);
BOOL IsThreadAFiber(void);
PVOID GetFiberData(void);
PVOID GetCurrentFiber(void);
