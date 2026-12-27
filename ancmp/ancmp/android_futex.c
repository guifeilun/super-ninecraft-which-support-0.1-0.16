#include "android_futex.h"

#ifdef _WIN32

#include <windows.h>
#include <stdio.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>

typedef struct android_futex_lock {
    volatile void *addr;
    HANDLE semaphore;
    struct android_futex_lock *next;
    struct android_futex_lock *prev;
    volatile long ref_count;
} android_futex_lock_t;

static HANDLE android_futex_mtx = NULL;
/* The table lock is taken about a hundred thousand times per second, so the
   wait/release pair has to be the cheapest one Windows offers: a kernel mutex
   costs a transition per call, a critical section is a few atomics while it is
   uncontended (which it almost always is - measured max wait was 139 us). */
static CRITICAL_SECTION android_futex_cs;
static volatile long android_futex_cs_ready = 0;

/* Address -> wait object was a single linked list that never shrank, and every
   lock/unlock/unlock-contended walked the whole thing while holding the global
   mutex.  The engine takes mutexes hundreds of times per frame, so the list grew
   into the tens of thousands of entries and every frame paid that walk: the
   frame thread spent most of its time waiting for android_futex_mtx, and it got
   worse the longer the game ran.  A fixed bucket table makes lookup O(1) and the
   list walk disappears. */
#define FUTEX_BUCKETS 1024
static android_futex_lock_t *futex_buckets[FUTEX_BUCKETS];

static unsigned int futex_bucket_of(const void *addr) {
    return (unsigned int)((((uintptr_t)addr) >> 4) & (FUTEX_BUCKETS - 1));
}

android_futex_lock_t *android_futex_append_key(volatile void *addr) {
    android_futex_lock_t *current_lock = (android_futex_lock_t *)malloc(sizeof(android_futex_lock_t));
    unsigned int b = futex_bucket_of(addr);
    if (current_lock == NULL) {
        return NULL;
    }
    /* Count starts full: the engine's mutex protocol here is a try-and-retry
       loop, and letting the wait return immediately (so the loop re-tries the
       atomic swap) is the semantic this port has always run with.  Making it
       block for real deadlocked start-up, so the release behaviour stays. */
    current_lock->semaphore = CreateSemaphore(NULL, INT_MAX - 1, INT_MAX - 1, NULL);
    if (current_lock->semaphore == NULL) {
        free(current_lock);
        return NULL;
    }
    current_lock->addr = addr;
    current_lock->ref_count = 0;
    current_lock->prev = NULL;
    current_lock->next = futex_buckets[b];
    if (futex_buckets[b]) futex_buckets[b]->prev = current_lock;
    futex_buckets[b] = current_lock;
    return current_lock;
}

android_futex_lock_t *android_futex_get_lock(volatile void *addr, BOOL create, BOOL do_inc) {
    android_futex_lock_t *current_lock;
    unsigned int b = futex_bucket_of(addr);

    if (!android_futex_cs_ready) {
        /* android_futex_init normally runs first; this covers the case where a
           futex call wins the race against it. */
        if (InterlockedCompareExchange(&android_futex_cs_ready, -1, 0) == 0) {
            InitializeCriticalSection(&android_futex_cs);
            android_futex_cs_ready = 1;
        } else {
            while (android_futex_cs_ready != 1) Sleep(0);
        }
    }
    EnterCriticalSection(&android_futex_cs);
    for (current_lock = futex_buckets[b]; current_lock != NULL; current_lock = current_lock->next) {
        if (current_lock->addr == addr) {
            if (do_inc) {
                InterlockedIncrement(&current_lock->ref_count);
            }
            LeaveCriticalSection(&android_futex_cs);
            return current_lock;
        }
    }
    current_lock = NULL;
    if (create) {
        current_lock = android_futex_append_key(addr);
        if (current_lock && do_inc) {
            InterlockedIncrement(&current_lock->ref_count);
        }
    }
    LeaveCriticalSection(&android_futex_cs);
    return current_lock;
}

void android_futex_cleanup_lock(android_futex_lock_t *lock, BOOL do_dec) {
    /* Entries are immortal: a waiter may be blocked on lock->semaphore while
       another thread is inside wake_ex, and the old code closed+freed the
       semaphore as soon as ref_count hit zero.  That use-after-free corrupted
       the heap and killed the process later inside ntdll's heap code. */
    if (lock != NULL) {
        if (do_dec) {
            InterlockedDecrement(&lock->ref_count);
        }
    }
}

int android_futex_init(void) {
    if (!android_futex_cs_ready) {
        if (InterlockedCompareExchange(&android_futex_cs_ready, -1, 0) == 0) {
            InitializeCriticalSection(&android_futex_cs);
            android_futex_cs_ready = 1;
        } else {
            while (android_futex_cs_ready != 1) Sleep(0);
        }
    }
    return 1;
}

int android_futex_wake_ex(volatile void *ftx, int pshared, int val) {
    /* create=FALSE again: with the count kept full a wake cannot be lost, and
       creating an entry on every unlock just grows the table. */
    android_futex_lock_t *lock = android_futex_get_lock(ftx, FALSE, TRUE);
    int woke = 0;

    if (lock == NULL) {
        return 0;                 /* nobody is waiting on this address */
    }
    if (lock->semaphore == NULL || lock->semaphore == INVALID_HANDLE_VALUE) {
        android_futex_cleanup_lock(lock, TRUE);
        return -1;
    }
    if (val == INT_MAX) {
        LONG prev = 0;
        while (prev < (INT_MAX - 1)) {
            if (!ReleaseSemaphore(lock->semaphore, 1, &prev)) {
                break;
            }
            ++woke;
        }
    } else if (val >= 0) {
        LONG prev = 0;
        int i;

        for (i = 0; i < val; ++i) {
            if (!ReleaseSemaphore(lock->semaphore, 1, &prev) || prev >= (INT_MAX - 1)) {
                break;
            }
            ++woke;
        }
    } else {
        woke = -1;
    }
    android_futex_cleanup_lock(lock, TRUE);
    return woke;
}

int android_futex_wait_ex(volatile void *ftx, int pshared, int val, const android_timespec_t *timeout) {
    android_futex_lock_t *lock;
    DWORD wait_time = INFINITE;

    if (InterlockedCompareExchange((long *)ftx, val, val) != val) {
        errno = EAGAIN;
        return -1;
    }
    if (timeout == NULL) {
        /* The per-address semaphore is created full, so the old path went
           through WaitForSingleObject and returned at once, and the caller's
           retry loop then spun at 100% of a core - five engine threads were
           burning three and a half cores doing nothing.  Blocking for real
           deadlocks this port's mutex protocol, so the spin has to stay; but a
           waiter that has already lost the race hundreds of times in a row is
           not going to win in the next microsecond, and that is exactly when a
           spinning thread starves the owner.  Give the scheduler a millisecond
           at that point: the owner finishes, and an idle waiter sleeps instead
           of burning a core. */
        static __thread long spin;
        if (++spin >= 512) { spin = 0; Sleep(1); }
        return 0;
    }
    lock = android_futex_get_lock(ftx, TRUE, TRUE);
    if (lock == NULL) {
        return -1;
    }
    if (lock->semaphore == NULL || lock->semaphore == INVALID_HANDLE_VALUE) {
        android_futex_cleanup_lock(lock, TRUE);
        return -1;
    }
    if (timeout) {
        wait_time = (DWORD)((timeout->tv_sec * 1000) + (timeout->tv_nsec / 1000000));
    }
    WaitForSingleObject(lock->semaphore, wait_time);
    android_futex_cleanup_lock(lock, TRUE);
    return 0;
}

int android_futex_wait(volatile void *ftx, int val, const android_timespec_t *timeout) {
    return android_futex_wait_ex(ftx, 0, val, timeout);
}

int android_futex_wake(volatile void *ftx, int count) {
    return android_futex_wake_ex(ftx, 0, count);
}

#else

#include <linux/futex.h>
#include <sys/syscall.h>
#include <unistd.h>

/* Futex syscall wrapper */
static int futex(volatile void *addr, int op, int val, const android_timespec_t *timeout, volatile void *addr2, int val3) {
    return syscall(SYS_futex, addr, op, val, timeout, addr2, val3);
}

/* Wake `val` threads (with process-shared support) */
int android_futex_wake_ex(volatile void *ftx, int pshared, int val) {
    int op = pshared ? FUTEX_WAKE | FUTEX_PRIVATE_FLAG : FUTEX_WAKE;
    return futex(ftx, op, val, NULL, NULL, 0);
}

/* Wait with timeout (with process-shared support) */
int android_futex_wait_ex(volatile void *ftx, int pshared, int val, const android_timespec_t *timeout) {
    int op = pshared ? FUTEX_WAIT | FUTEX_PRIVATE_FLAG : FUTEX_WAIT;
    return futex(ftx, op, val, timeout, NULL, 0);
}

/* Standard futex wait (calls `__futex_wait_ex` with `pshared=0`) */
int android_futex_wait(volatile void *ftx, int val, const android_timespec_t *timeout) {
    return android_futex_wait_ex(ftx, 0, val, timeout);
}

/* Standard futex wake (calls `__futex_wake_ex` with `pshared=0`) */
int android_futex_wake(volatile void *ftx, int count) {
    return android_futex_wake_ex(ftx, 0, count);
}

#endif
