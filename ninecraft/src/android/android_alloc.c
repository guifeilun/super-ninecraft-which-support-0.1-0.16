#include <ninecraft/android/android_alloc.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <ancmp/android_dlfcn.h>

android_alloc_node_alloc_t android_alloc_node_alloc = NULL;
android_alloc_node_dealloc_t android_alloc_node_dealloc = NULL;

void android_alloc_setup_hooks(void *handle) {
    android_alloc_node_alloc = (android_alloc_node_alloc_t)android_dlsym(handle, "_ZNSt17__node_alloc_impl11_M_allocateERj");
    android_alloc_node_dealloc = (android_alloc_node_dealloc_t)android_dlsym(handle, "_ZNSt17__node_alloc_impl13_M_deallocateEPvj");
}

static unsigned long long g_alloc_total;
static unsigned int g_alloc_calls;

void *android_alloc_allocate(size_t *__np) {
    size_t __n = *__np;
    if (android_alloc_node_alloc != NULL && __n < 0x81) {
        return android_alloc_node_alloc(__np);
    }
    void *data = malloc(__n);
    if (__n >= 0x40000000u) {
        /* 1 GB in one go cannot be legitimate for this title, and on a 32-bit
           address space it eats the whole process: one such request (1925 MB)
           succeeded and the very next memcpy died on a NULL source, which is
           what the "interface closes itself" reports turned out to be.  Refuse
           it so the engine's own failure path runs instead. */
        fprintf(stderr, "alloc: REFUSED n=%zu from=%p\n", __n,
                __builtin_return_address(0));
        fflush(stderr);
        if (data) free(data);
        return NULL;
    }
    if (data == NULL || __n >= 0x4000000) {
        /* Anything from 64 MB up is worth naming: the crash on world creation
           was a single request for 2.5 GB, and the .so needs to be told which
           call site asked for it. */
        fprintf(stderr, "alloc: %s n=%zu calls=%u total=%llu MB from=%p\n",
                data ? "big" : "FAILED", __n, g_alloc_calls,
                g_alloc_total / (1024ull * 1024ull), __builtin_return_address(0));
        fflush(stderr);
    }
    if (data == NULL) {
        return NULL;
    }
    g_alloc_total += __n;
    if (++g_alloc_calls <= 1 || __n >= 0x400000) {
        fprintf(stderr, "alloc: n=%zu calls=%u total=%llu MB\n",
                __n, g_alloc_calls, g_alloc_total / (1024ull * 1024ull));
        fflush(stderr);
    }
    return data;
}

void android_alloc_deallocate(void *ptr, size_t __n) {
    if (android_alloc_node_alloc != NULL && __n < 0x81) {
        android_alloc_node_dealloc(ptr, __n);
    } else {
        if (ptr) {
            free(ptr);
        }
    }
}