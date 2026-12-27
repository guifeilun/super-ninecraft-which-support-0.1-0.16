#include "android_pthread.h"
#include "android_errno.h"
#include "android_futex.h"
#include "android_atomic.h"
#include <limits.h>
#include <string.h>
#include "android_tls.h"
#include "android_atomic.h"
#include "android_thread_id.h"
#ifdef _WIN32
#include <windows.h>
#include "android_pthread_threads.h"
#else
#include <pthread.h>
#include <sched.h>
#endif
#include "abi_fix.h"

#ifdef _WIN32
#include <stdio.h>
#define NC_THREAD_MAX 256
typedef struct { DWORD tid; void *start; unsigned stack; } nc_thread_rec_t;
nc_thread_rec_t nc_threads[NC_THREAD_MAX];
volatile LONG nc_thread_count = 0;
/* Name of the entry function of a running thread, for crash reports. */
void nc_thread_name(DWORD tid, void **start_out, unsigned *stack_out) {
    int i;
    if (start_out) *start_out = NULL;
    if (stack_out) *stack_out = 0;
    for (i = 0; i < NC_THREAD_MAX; i++) {
        if (nc_threads[i].tid == tid) {
            if (start_out) *start_out = nc_threads[i].start;
            if (stack_out) *stack_out = nc_threads[i].stack;
            return;
        }
    }
}
unsigned nc_thread_total(void) { return (unsigned)nc_thread_count; }
#endif

int android_pthread_equal(android_pthread_t one, android_pthread_t two) {
    return (one == two ? 1 : 0);
}

int android_pthread_setname_np(android_pthread_t thread, const char *name) {
    return 0;
}

int android_pthread_once(android_pthread_once_t *once_control, void (*init_routine)(void)) {
    android_pthread_once_t *ocptr = once_control;
#define ONCE_INITIALIZING           (1 << 0)
#define ONCE_COMPLETED              (1 << 1)
    if ((*ocptr & ONCE_COMPLETED) != 0) {
        ANDROID_MEMBAR_FULL();
        return 0;
    }
    for (;;) {
        int32_t  oldval, newval;

        do {
            oldval = *ocptr;
            if ((oldval & ONCE_COMPLETED) != 0)
                break;

            newval = oldval | ONCE_INITIALIZING;
        } while (android_atomic_cmpxchg(oldval, newval, ocptr) != 0);

        if ((oldval & ONCE_COMPLETED) != 0) {
            ANDROID_MEMBAR_FULL();
            return 0;
        }

        if ((oldval & ONCE_INITIALIZING) == 0) {
            break;
        }
        android_futex_wait_ex(ocptr, 0, oldval, NULL);
    }
    (*init_routine)();
    ANDROID_MEMBAR_FULL();
    *ocptr = ONCE_COMPLETED;

    android_futex_wake_ex(ocptr, 0, INT_MAX);

    return 0;
}

#ifdef _WIN32

static int priority_conv(int policy, int priority) {
    if (policy == ANDROID_SCHED_FIFO) {
        if (priority <= 19)  return THREAD_PRIORITY_TIME_CRITICAL;
        if (priority <= 39)  return THREAD_PRIORITY_HIGHEST;
        if (priority <= 59)  return THREAD_PRIORITY_ABOVE_NORMAL;
        if (priority <= 79)  return THREAD_PRIORITY_NORMAL;
        return THREAD_PRIORITY_BELOW_NORMAL;
    }
    if (policy == ANDROID_SCHED_RR) {
        if (priority <= 19)  return THREAD_PRIORITY_HIGHEST;
        if (priority <= 39)  return THREAD_PRIORITY_ABOVE_NORMAL;
        if (priority <= 59)  return THREAD_PRIORITY_NORMAL;
        if (priority <= 79)  return THREAD_PRIORITY_BELOW_NORMAL;
        return THREAD_PRIORITY_LOWEST;
    }
    return THREAD_PRIORITY_NORMAL;
}

typedef struct {
    android_pthread_internal_t *thread;
    HANDLE *event;
    void *(*start_routine)(void *);
    void *arg;
} thread_wrapper_data_t;

static void android_pthread_call_destroy(void) {
    android_pthread_destructor_t *current;
    
    WaitForSingleObject(android_pthread_destructors_mutex, INFINITE);
    for (current = android_pthread_destructors; current != NULL; current = current->next) {
        void *val = TlsGetValue(current->tls_index);
        if (val && current->destructor_function) {
            current->destructor_function(val);
        }
    }
    ReleaseMutex(android_pthread_destructors_mutex);
}

static DWORD WINAPI thread_wrapper(LPVOID lpParam) {
    extern int nc_call_aligned1(void *, void *);
    { extern void ninecraft_commit_stack(void); ninecraft_commit_stack(); }

    android_pthread_internal_t *thread = (android_pthread_internal_t *)lpParam;
    DWORD ret = 0;
    void *errno_alloc;
    int thread_id = android_thread_id_acquire();

    if (thread_id == -1) {
        return ANDROID_EACCES;
    }

    if (!TlsSetValue(android_thread_storage, lpParam)) {
        return ANDROID_EACCES;
    }
    errno_alloc = calloc(1, sizeof(int));
    if (!errno_alloc) {
        return ANDROID_EACCES;
    }
    if (!TlsSetValue(android_errno_key, errno_alloc)) {
        free(errno_alloc);
        return ANDROID_EACCES;
    }

    /* Enter the engine on a 16-byte boundary: the Android build spills SSE
       values with aligned stores relative to %esp, so an entry that is off by
       eight faults the first time a new thread touches a vector local. */
    {
        extern void *nc_call1_espfix(void *func, void *a0);
        ret = (DWORD)(uintptr_t)nc_call1_espfix((void *)thread->start_func, thread->start_arg);
    }

    android_thread_id_free(thread_id);
    android_pthread_call_destroy();
    if (thread->is_detached) {
        free(thread);
    }
    if (errno_alloc != NULL) {
        free(errno_alloc);
    }
    return ret;
}

#else

typedef struct {
    void *(*start_routine)(void *);
    void *arg;
} android_pthread_wrapper_args_t;

static void *thread_wrapper(void *arg) {
    android_pthread_wrapper_args_t args = *(android_pthread_wrapper_args_t *)arg;
    void *errno_alloc;
    void *ret;
    int thread_id = android_thread_id_acquire();

    free(arg);

    if (thread_id == -1) {
        return (void *)ANDROID_EACCES;
    }
    
    errno_alloc = calloc(1, sizeof(int));
    if (!errno_alloc) {
        return (void *)ANDROID_EACCES;
    }
    if (pthread_setspecific(android_errno_key, errno_alloc) != 0) {
        free(errno_alloc);
        return (void *)ANDROID_EACCES;
    }
    ret = args.start_routine(args.arg);
    android_thread_id_free(thread_id);
    if (errno_alloc != NULL) {
        free(errno_alloc);
    }
    return ret;
}

#endif

int android_pthread_create(android_pthread_t *thread_out, android_pthread_attr_t const *attr, void *(*start_routine)(void *), void *arg) {
    android_pthread_attr_t attr_sv = android_gDefaultPthreadAttr;
#ifdef _WIN32
    android_pthread_internal_t *t;
#else
    pthread_attr_t real_attr;
    int real_policy = SCHED_OTHER;
    pthread_t thrd;
    android_pthread_wrapper_args_t *args;
#endif

    if (attr) {
        attr_sv = *attr;
    }
#ifdef _WIN32
    t = (android_pthread_internal_t *)malloc(sizeof(android_pthread_internal_t));
    if (t == NULL) {
        return ANDROID_EAGAIN;
    }
    t->is_detached = attr_sv.flags & ANDROID_PTHREAD_ATTR_FLAG_DETACHED;
    t->is_main_thread = FALSE;
    t->start_func = start_routine;
    t->start_arg = arg;
    t->is_joined = 0;
    t->stack_size = attr_sv.stack_size;

    /* Android threads default to 1 MB; the engine's job workers recurse during
       world generation and blow that out, and a stack overflow inside a thread
       that small kills the whole process before our crash reporter can run.
       Give every thread a comfortable stack instead. */
    {
        unsigned int want = attr_sv.stack_size;
        if (want < (16u * 1024u * 1024u)) want = 16u * 1024u * 1024u;
        if (want > (64u * 1024u * 1024u)) want = 64u * 1024u * 1024u;
        t->thread = CreateThread(NULL, want, thread_wrapper, (void *)t, CREATE_SUSPENDED, NULL);
    }
    if (t->thread == NULL) {
        free(t);
        return ANDROID_EAGAIN;
    }
    {
        DWORD tid = GetThreadId(t->thread);
        int idx = (int)InterlockedIncrement((volatile LONG *)&nc_thread_count) - 1;
        if (idx >= 0 && idx < NC_THREAD_MAX) {
            nc_threads[idx].tid = tid;
            nc_threads[idx].start = (void *)start_routine;
            nc_threads[idx].stack = t->stack_size;
        }
        if (getenv("NINE_THRDBG")) {
            printf("thr: #%d tid=%lu start=%08x stack=%u\n", idx, (unsigned long)tid,
                   (unsigned)(uintptr_t)start_routine, (unsigned)t->stack_size);
            fflush(stdout);
        }
    }
    ANDROID_MEMBAR_FULL();
    SetThreadPriority(t->thread, priority_conv(attr_sv.sched_policy, attr_sv.sched_priority));
    ResumeThread(t->thread);
    *thread_out = (android_pthread_t)t;
    return 0;
#else
    args = (android_pthread_wrapper_args_t *)malloc(sizeof(android_pthread_wrapper_args_t));
    args->start_routine = start_routine;
    args->arg = arg;
    if (pthread_attr_init(&real_attr) != 0) {
        return ANDROID_EAGAIN;
    }
    if (attr_sv.sched_policy == ANDROID_SCHED_FIFO) {
        real_policy = SCHED_FIFO;
    } else if (attr_sv.sched_policy == ANDROID_SCHED_RR) {
        real_policy = SCHED_RR;
    }
    if (pthread_attr_setschedpolicy(&real_attr, real_policy) != 0) {
        pthread_attr_destroy(&real_attr);
        return ANDROID_EAGAIN;
    }
    if (real_policy == SCHED_FIFO || real_policy == SCHED_RR) {
        struct sched_param param;
        param.sched_priority = attr_sv.sched_priority;
        if (pthread_attr_setschedparam(&real_attr, &param) != 0) {
            pthread_attr_destroy(&real_attr);
            return ANDROID_EAGAIN;
        }
    }
    if (pthread_attr_setdetachstate(&real_attr, (attr_sv.flags & ANDROID_PTHREAD_ATTR_FLAG_DETACHED) ? PTHREAD_CREATE_DETACHED : PTHREAD_CREATE_JOINABLE) != 0) {
        pthread_attr_destroy(&real_attr);
        return ANDROID_EAGAIN;
    }
    if (attr_sv.stack_base == NULL) {
        if (pthread_attr_setstacksize(&real_attr, attr_sv.stack_size) != 0) {
            pthread_attr_destroy(&real_attr);
            return ANDROID_EAGAIN;
        }
    } else {
        if (pthread_attr_setstack(&real_attr, attr_sv.stack_base, attr_sv.stack_size) != 0) {
            pthread_attr_destroy(&real_attr);
            return ANDROID_EAGAIN;
        }
    }
    if (pthread_attr_setguardsize(&real_attr, attr_sv.guard_size) != 0) {
        pthread_attr_destroy(&real_attr);
        return ANDROID_EAGAIN;
    }
    if (pthread_create(&thrd, &real_attr, thread_wrapper, (void *)args) != 0) {
        pthread_attr_destroy(&real_attr);
        return ANDROID_EAGAIN;
    }
    *(pthread_t *)thread_out = thrd;
    return 0;
#endif
}

int android_pthread_detach(android_pthread_t thid) {
#ifdef _WIN32
    android_pthread_internal_t *thrd = (android_pthread_internal_t *)thid;
    if (thrd == NULL) {
        return ANDROID_EINVAL;
    }
    if (!thrd->is_detached) {
        return ANDROID_EINVAL;
    }
    if (thrd->is_main_thread) {
        return ANDROID_EINVAL;
    }
    if (InterlockedCompareExchange(&thrd->is_joined, 1, 0)) {
        if (thrd->thread != NULL) {
            CloseHandle(thrd->thread);
        }
    }
    return 0;
#else
    pthread_t _thid = *(pthread_t *)&thid;
    return pthread_detach(_thid);
#endif
}

int android_pthread_join(android_pthread_t thid, void **ret_val) {
#ifdef _WIN32
    android_pthread_internal_t *thrd = (android_pthread_internal_t *)thid;
    if (thrd == NULL) {
        return ANDROID_EINVAL;
    }
    if (thrd->is_detached) {
        return ANDROID_EINVAL;
    }
    if (thrd->is_main_thread) {
        return ANDROID_EINVAL;
    }
    if (InterlockedCompareExchange(&thrd->is_joined, 1, 0) == 0) {
        if (thrd->thread != NULL) {
            int status;
            WaitForSingleObject(thrd->thread, INFINITE);
            GetExitCodeThread(thrd->thread, (LPDWORD)&status);
            CloseHandle(thrd->thread);
            if (ret_val) *ret_val = (void *)status;
            free(thrd);
            return 0;
        }
        free(thrd);
        return ANDROID_EINVAL;
    }
    return ANDROID_EINVAL;
#else
    pthread_t _thid = *(pthread_t *)&thid;
    return pthread_join(_thid, ret_val);
#endif
}

android_pthread_t android_pthread_self(void) {
#ifdef _WIN32
    return (android_pthread_t)TlsGetValue(android_thread_storage);
#else
    pthread_t thid = pthread_self();
    return *(android_pthread_t *)&thid;
#endif
}
