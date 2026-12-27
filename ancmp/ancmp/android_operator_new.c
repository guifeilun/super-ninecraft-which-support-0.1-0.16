#include "android_operator_new.h"
#include <stdio.h>

/* Allocation volume probe.  A screen build that spends 80 ms of CPU with no
   single long GL call looks like either real engine work or allocator churn;
   counting the calls separates the two without touching the engine. */
static unsigned long g_new_n, g_new_bytes, g_del_n;
void android_alloc_stats(unsigned long *news, unsigned long *bytes, unsigned long *dels) {
    if (news) *news = g_new_n;
    if (bytes) *bytes = g_new_bytes;
    if (dels) *dels = g_del_n;
}
void android_alloc_reset(void) { g_new_n = 0; g_new_bytes = 0; g_del_n = 0; }

void *android_operator_new(size_t size) {
    void* p = malloc(size);
    g_new_n++; g_new_bytes += (unsigned long)size;
    if (p == NULL) {
        puts("Failed to allocate memory");
        abort();
    }
    return p;
}

void *android_operator_new_arr(size_t size) {
    void *p = malloc(size);
    g_new_n++; g_new_bytes += (unsigned long)size;
    if (p == NULL) {
        puts("Failed to allocate memory");
        abort();
    }
    return p;
}

void android_operator_delete(void *ptr) {
    g_del_n++;
    free(ptr);
}

void android_operator_delete_arr(void *ptr) {
    g_del_n++;
    free(ptr);
}

void *android_operator_new_nothrow(size_t size, void *nothrow) {
    void *p = malloc(size);
    g_new_n++; g_new_bytes += (unsigned long)size;
    return p;
}

void *android_operator_new_arr_nothrow(size_t size, void *nothrow) {
    void *p = malloc(size);
    g_new_n++; g_new_bytes += (unsigned long)size;
    return p;
}

void android_operator_delete_nothrow(void *ptr, void *nothrow) {
    g_del_n++;
    free(ptr);
}

void android_operator_delete_arr_nothrow(void *ptr, void *nothrow) {
    g_del_n++;
    free(ptr);
}