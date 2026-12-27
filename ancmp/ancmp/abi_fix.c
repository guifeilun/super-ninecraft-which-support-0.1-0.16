#include "abi_fix.h"
#include <stdarg.h>
#include <stdlib.h>
#include "ancmp_stdint.h"

#if defined(__i386__) || defined(_M_IX86)

void sysv_call_func(void *func, void *retval, int argc, ...) {
    int i;
    va_list ap;
    void **args = NULL;
    void **args_end = NULL;
    if (argc) {
        args = (void **)malloc(argc * sizeof(void *));
        if (!args) {
            return;
        }
        va_start(ap, argc);
        for (i = 0; i < argc; ++i) {
            args[(argc - 1) - i] = va_arg(ap, void *);
        }
        va_end(ap);
        args_end = &args[argc];
    }
#if defined(_MSC_VER)
    __asm {
        push eax
        push ecx
        push edx
        push ebx
        mov ebx, esp
        mov eax, args_end
        sub eax, args
        add eax, 4
        sub esp, eax
        and esp, 0xFFFFFFF0
        add esp, eax
        mov eax, args
        cmp eax, 0
        je sysv_wrapper_loop_end
        sysv_wrapper_loop_start:
        push [eax]
        add eax, 4
        cmp eax, args_end
        jne sysv_wrapper_loop_start
        sysv_wrapper_loop_end:
        push retval
        call func
        mov esp, ebx
        pop ebx
        pop edx
        pop ecx
        pop eax
    }
#else
    asm volatile (
        "push %%eax \n"
        "push %%ecx \n"
        "push %%edx \n"
        "push %%ebx \n"
        "mov %%esp, %%ebx \n"
        "mov %[args_end], %%eax \n"
        "sub %[args], %%eax \n"
        "add $4, %%eax \n"
        "sub %%eax, %%esp \n"
        "and $0xFFFFFFF0, %%esp \n"
        "add %%eax, %%esp \n"
        "mov %[args], %%eax \n"
        "cmp $0, %%eax \n"
        "je sysv_wrapper_loop_end \n"
        "sysv_wrapper_loop_start: \n"
        "push (%%eax) \n"
        "add $4, %%eax \n"
        "cmp %[args_end], %%eax \n"
        "jne sysv_wrapper_loop_start \n"
        "sysv_wrapper_loop_end: \n"
        "push %[retval] \n"
        "call *%[func] \n"
        "mov %%ebx, %%esp \n"
        "pop %%ebx \n"
        "pop %%edx \n"
        "pop %%ecx \n"
        "pop %%eax \n"
        :
        : [args]"r"(args), [args_end]"r"(args_end), [func]"r"(func), [retval]"r"(retval)
        : "eax", "ebx", "memory"
    );
#endif
    if (args) {
        free(args);
    }
}

/* A fresh 1 MB calloc() every frame is slow and, in a 32-bit address
   space, a fragmentation engine: the engine's own allocations then start
   failing with "Failed to allocate memory".  Reuse one stack buffer. */
static char *g_cs_buf = NULL;
static size_t g_cs_size = 0;
static int g_cs_busy = 0;

/* Android/ARM keeps the stack 16-byte aligned across calls; the engine relies
   on it (aligned vector spills into locals).  Entering an engine function from
   a thread start routine through a normal C call can be off by four, so build
   the frame by hand and guarantee `esp % 16 == 0` at the call. */
int nc_call_aligned1(void *func, void *arg) {
    int rv = 0;
#if defined(_MSC_VER)
    __asm {
        push ebx
        mov  ebx, esp
        mov  eax, esp
        and  eax, 0FFFFFFF0h
        sub  eax, 16
        push arg
        pop  dword ptr [eax]
        mov  esp, eax
        call func
        mov  rv, eax
        mov  esp, ebx
        pop  ebx
    }
#else
    __asm__ volatile (
        "push %%ebx \n\t"
        "mov %%esp, %%ebx \n\t"
        "mov %%esp, %%eax \n\t"
        "and $-16, %%eax \n\t"
        "sub $16, %%eax \n\t"
        "mov %[arg], (%%eax) \n\t"
        "mov %%eax, %%esp \n\t"
        "call *%[fn] \n\t"
        "mov %%ebx, %%esp \n\t"
        "pop %%ebx \n\t"
        : "=a"(rv)
        : [fn]"r"(func), [arg]"r"(arg)
        : "ebx", "ecx", "edx", "memory"
    );
#endif
    return rv;
}

void call_with_custom_stack(void *func, int *retval, size_t stack_size, int argc, ...) {
    va_list ap;
    int i;
    void *args[24];
    int rv = 0;
    (void)stack_size;

    /* Run on the caller's real stack (the linker gives the exe 32 MB) instead
       of switching ESP onto a heap buffer: the engine installs SEH frames and
       probes pages, both of which need a genuine thread stack. */
    if (argc > 24) {
        return;
    }
    va_start(ap, argc);
    for (i = 0; i < argc; ++i) {
        args[i] = va_arg(ap, void *);
    }
    va_end(ap);
    switch (argc) {
        case 0: rv = ((int (*)(void))func)(); break;
        case 1: rv = ((int (*)(void *))func)(args[0]); break;
        case 2: rv = ((int (*)(void *, void *))func)(args[0], args[1]); break;
        case 3: rv = ((int (*)(void *, void *, void *))func)(args[0], args[1], args[2]); break;
        case 4: rv = ((int (*)(void *, void *, void *, void *))func)(args[0], args[1], args[2], args[3]); break;
        case 5: rv = ((int (*)(void *, void *, void *, void *, void *))func)(args[0], args[1], args[2], args[3], args[4]); break;
        case 6: rv = ((int (*)(void *, void *, void *, void *, void *, void *))func)(args[0], args[1], args[2], args[3], args[4], args[5]); break;
        default: rv = 0; break;
    }
    if (retval) {
        *retval = rv;
    }
}

/* ESP-preserving callers.  Written as naked i386 so nothing is spilled between
   saving and restoring ESP: whatever the callee does to the stack (a leftover
   hidden-return slot, a `ret $4` on one path and a bare `ret` on another) is
   undone when control comes back here. */
__attribute__((naked)) void *nc_call0_espfix(void *func) {
    __asm__ volatile(
        "push %esi\n"
        "mov 8(%esp), %eax\n"
        "mov %esp, %esi\n"
        "and $-16, %esp\n"
        "sub $16, %esp\n"
        "call *%eax\n"
        "mov %esi, %esp\n"
        "pop %esi\n"
        "ret\n");
}

__attribute__((naked)) void *nc_call1_espfix(void *func, void *a0) {
    __asm__ volatile(
        "push %esi\n"
        "mov 8(%esp), %eax\n"
        "mov 12(%esp), %ecx\n"
        "mov %esp, %esi\n"
        "and $-16, %esp\n"
        "sub $16, %esp\n"
        "mov %ecx, (%esp)\n"
        "call *%eax\n"
        "mov %esi, %esp\n"
        "pop %esi\n"
        "ret\n");
}

#endif
