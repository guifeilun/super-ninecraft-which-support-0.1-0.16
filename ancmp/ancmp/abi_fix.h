#ifndef ANCMP_ABI_FIX_H
#define ANCMP_ABI_FIX_H

#include <stdlib.h>

#ifndef _WIN32
#ifdef __arm__
#define FLOAT_ABI_FIX __attribute__((pcs("aapcs")))
#else
#define FLOAT_ABI_FIX
#endif
#else
#define FLOAT_ABI_FIX
#endif

#ifdef _WIN32
#define SYSV_WRAPPER_US "_"
#else
#define SYSV_WRAPPER_US ""
#endif

#if defined(__i386__) || defined(_M_IX86)
#if defined(_MSC_VER)

#define SYSV_WRAPPER_1(FUNC) \
    void __declspec(naked) SYSV_WRAPPER_##FUNC() { \
        __asm push ebx \
        __asm mov ebx, esp \
        __asm sub esp, 4 \
        __asm and esp, 0xFFFFFFF0 \
        __asm add esp, 4 \
        __asm push [ebx+8] \
        __asm call FUNC \
        __asm mov eax, [ebx+8] \
        __asm mov esp, ebx \
        __asm pop ebx \
        __asm retn 4 \
    }

#define SYSV_WRAPPER_2(FUNC) \
    void __declspec(naked) SYSV_WRAPPER_##FUNC() { \
        __asm push ebx \
        __asm mov ebx, esp \
        __asm sub esp, 8 \
        __asm and esp, 0xFFFFFFF0 \
        __asm add esp, 8 \
        __asm push [ebx+12] \
        __asm push [ebx+8] \
        __asm call FUNC \
        __asm mov eax, [ebx+8] \
        __asm mov esp, ebx \
        __asm pop ebx \
        __asm retn 4 \
    }

#define SYSV_WRAPPER_3(FUNC) \
    void __declspec(naked) SYSV_WRAPPER_##FUNC() { \
        __asm push ebx \
        __asm mov ebx, esp \
        __asm sub esp, 12 \
        __asm and esp, 0xFFFFFFF0 \
        __asm add esp, 12 \
        __asm push [ebx+16] \
        __asm push [ebx+12] \
        __asm push [ebx+8] \
        __asm call FUNC \
        __asm mov eax, [ebx+8] \
        __asm mov esp, ebx \
        __asm pop ebx \
        __asm retn 4 \
    }

#define SYSV_WRAPPER_4(FUNC) \
    void __declspec(naked) SYSV_WRAPPER_##FUNC() { \
        __asm push ebx \
        __asm mov ebx, esp \
        __asm sub esp, 16 \
        __asm and esp, 0xFFFFFFF0 \
        __asm add esp, 16 \
        __asm push [ebx+20] \
        __asm push [ebx+16] \
        __asm push [ebx+12] \
        __asm push [ebx+8] \
        __asm call FUNC \
        __asm mov eax, [ebx+8] \
        __asm mov esp, ebx \
        __asm pop ebx \
        __asm retn 4 \
    }

#define SYSV_WRAPPER_5(FUNC) \
    void __declspec(naked) SYSV_WRAPPER_##FUNC() { \
        __asm push ebx \
        __asm mov ebx, esp \
        __asm sub esp, 20 \
        __asm and esp, 0xFFFFFFF0 \
        __asm add esp, 20 \
        __asm push [ebx+24] \
        __asm push [ebx+20] \
        __asm push [ebx+16] \
        __asm push [ebx+12] \
        __asm push [ebx+8] \
        __asm call FUNC \
        __asm mov eax, [ebx+8] \
        __asm mov esp, ebx \
        __asm pop ebx \
        __asm retn 4 \
    }

#define SYSV_WRAPPER_6(FUNC) \
    void __declspec(naked) SYSV_WRAPPER_##FUNC() { \
        __asm push ebx \
        __asm mov ebx, esp \
        __asm sub esp, 24 \
        __asm and esp, 0xFFFFFFF0 \
        __asm add esp, 24 \
        __asm push [ebx+28] \
        __asm push [ebx+24] \
        __asm push [ebx+20] \
        __asm push [ebx+16] \
        __asm push [ebx+12] \
        __asm push [ebx+8] \
        __asm call FUNC \
        __asm mov eax, [ebx+8] \
        __asm mov esp, ebx \
        __asm pop ebx \
        __asm retn 4 \
    }

#else

#define SYSV_WRAPPER_1(FUNC) \
    void __attribute__((naked)) SYSV_WRAPPER_##FUNC() { \
        __asm__( \
            "push %ebx \n" \
            "mov %esp, %ebx \n" \
            "sub $4, %esp \n" \
            "and $0xFFFFFFF0, %esp \n" \
            "add $4, %esp \n" \
            "push 8(%ebx) \n" \
            "call " SYSV_WRAPPER_US #FUNC " \n" \
            "mov 8(%ebx), %eax \n" \
            "mov %ebx, %esp \n" \
            "pop %ebx \n" \
            "ret $4 \n" \
        ); \
    }

#define SYSV_WRAPPER_2(FUNC) \
     void __attribute__((naked)) SYSV_WRAPPER_##FUNC() { \
        __asm__( \
            "push %ebx \n" \
            "mov %esp, %ebx \n" \
            "sub $8, %esp \n" \
            "and $0xFFFFFFF0, %esp \n" \
            "add $8, %esp \n" \
            "push 12(%ebx) \n" \
            "push 8(%ebx) \n" \
            "call " SYSV_WRAPPER_US #FUNC " \n" \
            "mov 8(%ebx), %eax \n" \
            "mov %ebx, %esp \n" \
            "pop %ebx \n" \
            "ret $4 \n" \
        ); \
    }

#define SYSV_WRAPPER_3(FUNC) \
    void __attribute__((naked)) SYSV_WRAPPER_##FUNC() { \
        __asm__( \
            "push %ebx \n" \
            "mov %esp, %ebx \n" \
            "sub $12, %esp \n" \
            "and $0xFFFFFFF0, %esp \n" \
            "add $12, %esp \n" \
            "push 16(%ebx) \n" \
            "push 12(%ebx) \n" \
            "push 8(%ebx) \n" \
            "call " SYSV_WRAPPER_US #FUNC " \n" \
            "mov 8(%ebx), %eax \n" \
            "mov %ebx, %esp \n" \
            "pop %ebx \n" \
            "ret $4 \n" \
        ); \
    }

#define SYSV_WRAPPER_4(FUNC) \
    void __attribute__((naked)) SYSV_WRAPPER_##FUNC() { \
        __asm__( \
            "push %ebx \n" \
            "mov %esp, %ebx \n" \
            "sub $16, %esp \n" \
            "and $0xFFFFFFF0, %esp \n" \
            "add $16, %esp \n" \
            "push 20(%ebx) \n" \
            "push 16(%ebx) \n" \
            "push 12(%ebx) \n" \
            "push 8(%ebx) \n" \
            "call " SYSV_WRAPPER_US #FUNC " \n" \
            "mov 8(%ebx), %eax \n" \
            "mov %ebx, %esp \n" \
            "pop %ebx \n" \
            "ret $4 \n" \
        ); \
    }

#define SYSV_WRAPPER_5(FUNC) \
    void __attribute__((naked)) SYSV_WRAPPER_##FUNC() { \
        __asm__( \
            "push %ebx \n" \
            "mov %esp, %ebx \n" \
            "sub $20, %esp \n" \
            "and $0xFFFFFFF0, %esp \n" \
            "add $20, %esp \n" \
            "push 24(%ebx) \n" \
            "push 20(%ebx) \n" \
            "push 16(%ebx) \n" \
            "push 12(%ebx) \n" \
            "push 8(%ebx) \n" \
            "call " SYSV_WRAPPER_US #FUNC " \n" \
            "mov 8(%ebx), %eax \n" \
            "mov %ebx, %esp \n" \
            "pop %ebx \n" \
            "ret $4 \n" \
        ); \
    }

#define SYSV_WRAPPER_6(FUNC) \
    void __attribute__((naked)) SYSV_WRAPPER_##FUNC() { \
        __asm__( \
            "push %ebx \n" \
            "mov %esp, %ebx \n" \
            "sub $24, %esp \n" \
            "and $0xFFFFFFF0, %esp \n" \
            "add $24, %esp \n" \
            "push 28(%ebx) \n" \
            "push 24(%ebx) \n" \
            "push 20(%ebx) \n" \
            "push 16(%ebx) \n" \
            "push 12(%ebx) \n" \
            "push 8(%ebx) \n" \
            "call " SYSV_WRAPPER_US #FUNC " \n" \
            "mov 8(%ebx), %eax \n" \
            "mov %ebx, %esp \n" \
            "pop %ebx \n" \
            "ret $4 \n" \
        ); \
    }

#endif

/* Engine-call thunks ("callee pops this").
   The library uses the x86 Android member-function convention: the callee pops
   the hidden "this" argument (`ret $4`), which is what SYSV_WRAPPER_* do.  Every
   vtable slot we install has to obey it, otherwise the engine's ESP is left 4
   bytes off after each call into us, every later aligned SSE access in that same
   engine frame faults, and pointers read from shifted stack slots turn into
   garbage (the "heap corrupted" crashes deep inside ntdll).
   Unlike SYSV_WRAPPER_*, these keep EAX (the return value). */
#define NC_THIS_PROLOGUE(N) \
    "push %ebx \n" \
    "mov %esp, %ebx \n" \
    "sub $" #N ", %esp \n" \
    "and $0xFFFFFFF0, %esp \n" \
    "add $" #N ", %esp \n"
#define NC_THIS_EPILOGUE \
    "mov %ebx, %esp \n" \
    "pop %ebx \n" \
    "ret $4 \n"

#define NC_THIS_1(FUNC) \
    void __attribute__((naked)) NC_THIS_##FUNC() { __asm__( \
        NC_THIS_PROLOGUE(4) \
        "push 8(%ebx) \n" \
        "call " SYSV_WRAPPER_US #FUNC " \n" NC_THIS_EPILOGUE ); }

#define NC_THIS_2(FUNC) \
    void __attribute__((naked)) NC_THIS_##FUNC() { __asm__( \
        NC_THIS_PROLOGUE(8) \
        "push 12(%ebx) \n" \
        "push 8(%ebx) \n" \
        "call " SYSV_WRAPPER_US #FUNC " \n" NC_THIS_EPILOGUE ); }

#define NC_THIS_3(FUNC) \
    void __attribute__((naked)) NC_THIS_##FUNC() { __asm__( \
        NC_THIS_PROLOGUE(12) \
        "push 16(%ebx) \n" \
        "push 12(%ebx) \n" \
        "push 8(%ebx) \n" \
        "call " SYSV_WRAPPER_US #FUNC " \n" NC_THIS_EPILOGUE ); }

#define NC_THIS_4(FUNC) \
    void __attribute__((naked)) NC_THIS_##FUNC() { __asm__( \
        NC_THIS_PROLOGUE(16) \
        "push 20(%ebx) \n" \
        "push 16(%ebx) \n" \
        "push 12(%ebx) \n" \
        "push 8(%ebx) \n" \
        "call " SYSV_WRAPPER_US #FUNC " \n" NC_THIS_EPILOGUE ); }

#define NC_THIS_5(FUNC) \
    void __attribute__((naked)) NC_THIS_##FUNC() { __asm__( \
        NC_THIS_PROLOGUE(20) \
        "push 24(%ebx) \n" \
        "push 20(%ebx) \n" \
        "push 16(%ebx) \n" \
        "push 12(%ebx) \n" \
        "push 8(%ebx) \n" \
        "call " SYSV_WRAPPER_US #FUNC " \n" NC_THIS_EPILOGUE ); }

#define NC_THIS_6(FUNC) \
    void __attribute__((naked)) NC_THIS_##FUNC() { __asm__( \
        NC_THIS_PROLOGUE(24) \
        "push 28(%ebx) \n" \
        "push 24(%ebx) \n" \
        "push 20(%ebx) \n" \
        "push 16(%ebx) \n" \
        "push 12(%ebx) \n" \
        "push 8(%ebx) \n" \
        "call " SYSV_WRAPPER_US #FUNC " \n" NC_THIS_EPILOGUE ); }

#define NC_THIS(FUNC, N) NC_THIS_##N(FUNC)
#define GET_NC_THIS(FUNC) NC_THIS_##FUNC

#define SYSV_WRAPPER(FUNC, ARG_CNT) SYSV_WRAPPER_##ARG_CNT(FUNC)

#define GET_SYSV_WRAPPER(FUNC) SYSV_WRAPPER_##FUNC

#define EXTERN_SYSV_WRAPPER(FUNC) extern void SYSV_WRAPPER_##FUNC();

void sysv_call_func(void *func, void *retval, int argc, ...);

void call_with_custom_stack(void *func, int *retval, size_t stack_size, int argc, ...);

/* Call an engine function and put ESP back exactly where it was before the
   call.  Several MCPE 0.16 entry points (I18n::chooseLanguage and friends) walk
   the caller's frame and leave a word behind on some paths; calling them from
   plain C makes that drift permanent and the next call in the same C frame
   reads a garbage argument.  The naked helpers restore ESP afterwards, so any
   drift dies with the call. */
void *nc_call0_espfix(void *func);
void *nc_call1_espfix(void *func, void *a0);

#else
#define SYSV_WRAPPER(FUNC, ARG_CNT)

#define GET_SYSV_WRAPPER(FUNC) FUNC

#define EXTERN_SYSV_WRAPPER(FUNC)
#endif

#endif
