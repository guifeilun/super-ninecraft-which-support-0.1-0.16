#include <stddef.h>
#include "nc_aligned_call.h"
#include <ancmp/abi_fix.h>

/* Set right before the matching naked entry runs; the entry reads it with a
   direct call so nothing else has to be preserved. */
void *nc_aligned_fn;

void __attribute__((naked)) nc_aligned_call1_entry(void) {
    __asm__ volatile(
        "push %ebp \n"
        "mov %esp, %ebp \n"
        "and $-16, %esp \n"
        "sub $12, %esp \n"
        "push 8(%ebp) \n"
        "call *_nc_aligned_fn \n"
        "mov %ebp, %esp \n"
        "pop %ebp \n"
        "ret \n");
}

void __attribute__((naked)) nc_aligned_call2_entry(void) {
    __asm__ volatile(
        "push %ebp \n"
        "mov %esp, %ebp \n"
        "and $-16, %esp \n"
        "sub $8, %esp \n"
        "push 12(%ebp) \n"
        "push 8(%ebp) \n"
        "call *_nc_aligned_fn \n"
        "mov %ebp, %esp \n"
        "pop %ebp \n"
        "ret \n");
}

void __attribute__((naked)) nc_aligned_call3_entry(void) {
    __asm__ volatile(
        "push %ebp \n"
        "mov %esp, %ebp \n"
        "and $-16, %esp \n"
        "sub $4, %esp \n"
        "push 16(%ebp) \n"
        "push 12(%ebp) \n"
        "push 8(%ebp) \n"
        "call *_nc_aligned_fn \n"
        "mov %ebp, %esp \n"
        "pop %ebp \n"
        "ret \n");
}

void nc_call1_aligned(void (*fn)(void *), void *arg) {
    nc_aligned_fn = (void *)fn;
    call_with_custom_stack((void (*)())nc_aligned_call1_entry, NULL, 1024 * 1024, 1, arg);
}

void nc_call2_aligned(void (*fn)(void *, void *), void *a, void *b) {
    nc_aligned_fn = (void *)fn;
    call_with_custom_stack((void (*)())nc_aligned_call2_entry, NULL, 1024 * 1024, 2, a, b);
}

void nc_call3_aligned(void (*fn)(void *, void *, void *), void *a, void *b, void *c) {
    nc_aligned_fn = (void *)fn;
    call_with_custom_stack((void (*)())nc_aligned_call3_entry, NULL, 1024 * 1024, 3, a, b, c);
}
