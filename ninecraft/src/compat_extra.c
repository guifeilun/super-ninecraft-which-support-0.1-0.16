#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <ninecraft/version_ids.h>
/* compat_extra deliberately keeps its own bare declarations (the project's
   headers clash with the local helpers below), so only what is needed here. */
extern void AppPlatform_linux$loadImageFromFile(void *texture, void *resource_path);

extern int version_id;
#include <sys/types.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <io.h>
#include <sys/utime.h>
#include <direct.h>
#else
#include <unistd.h>
#include <utime.h>
#endif

// Provided by ancmp/ancmp/hooks.c
extern void add_custom_hook(char *name, void *addr);

/* from android_dlfcn.h; that header is not included here (it pulls in the whole
   linker interface), and lazy binding is the only mode used in this file. */
#define ANDROID_RTLD_LAZY 1

// Provided by zlib (linked statically into the executable).
extern unsigned int crc32(unsigned int crc, const unsigned char *buf, unsigned int len);

// MCPE's libminecraftpe.so is built against bionic with a 32-bit off_t. Ninecraft's
// Android symbol stubs do not cover a handful of plain C runtime calls, and the ELF
// linker refuses to relocate a strong undefined symbol. These wrappers give it the
// host CRT implementations with bionic-compatible prototypes.

static double compat_difftime(double time1, double time0) {
    return difftime(time1, time0);
}

static int compat_fgetc(FILE *stream) {
    return fgetc(stream);
}

static int compat_fseeko(FILE *stream, long offset, int whence) {
#ifdef _WIN32
    return (int)_fseeki64(stream, (__int64)offset, whence);
#else
    return (int)fseeko(stream, (off_t)offset, whence);
#endif
}

static long compat_ftello(FILE *stream) {
#ifdef _WIN32
    return (long)_ftelli64(stream);
#else
    return (long)ftello(stream);
#endif
}

static int compat_chmod(const char *path, unsigned int mode) {
    (void)mode;
#ifdef _WIN32
    return _chmod(path, _S_IREAD | _S_IWRITE);
#else
    return chmod(path, (mode_t)mode);
#endif
}

static int compat_utime(const char *path, const void *times) {
#ifdef _WIN32
    const struct utimbuf *tb = (const struct utimbuf *)times;
    struct _utimbuf wtb;
    wtb.actime = tb ? tb->actime : 0;
    wtb.modtime = tb ? tb->modtime : 0;
    return _utime(path, &wtb);
#else
    return utime(path, (const struct utimbuf *)times);
#endif
}


/* Stack cookie failures never reach abort()/exit(): bionic's __stack_chk_fail
   walks straight into __stack_chk_fail_local -> trap. Hooking the imported
   symbol is the only way to learn which frame's cookie was destroyed. */
void ninecraft_stack_chk_fail_hook(void) {
    void *sp = NULL;
    __asm__ volatile("movl %%esp, %0" : "=r"(sp));
    printf("!! __stack_chk_fail from %p (sp %p)\n", __builtin_return_address(0), sp);
    void *fb = __builtin_frame_address(1);
    for (int i = 0; i < 12 && fb; i++) {
        unsigned *frame = (unsigned *)fb;
        printf("   frame[%d] ebp=%08x ret=%08x\n", i, (unsigned)(uintptr_t)frame,
               frame[1]);
        void *next = (void *)frame[0];
        if ((uintptr_t)next <= (uintptr_t)frame) break;
        fb = next;
    }
    fflush(stdout);
    _exit(9);
}

void ninecraft_crt_setup_hooks(void) {
    add_custom_hook("difftime", (void *)compat_difftime);
    add_custom_hook("fgetc", (void *)compat_fgetc);
    add_custom_hook("fseeko", (void *)compat_fseeko);
    add_custom_hook("ftello", (void *)compat_ftello);
    add_custom_hook("chmod", (void *)compat_chmod);
    add_custom_hook("utime", (void *)compat_utime);
    add_custom_hook("crc32", (void *)crc32);
    add_custom_hook("__stack_chk_fail", (void *)ninecraft_stack_chk_fail_hook);
}

/* Diagnostics: libgnustl routes every call through a vtable slot that was never
   overridden to __cxa_pure_virtual.  Catching it here prints the caller so the
   offset inside the library can be identified. */
extern void **ninecraft_mSingleton_slot;
extern void *ninecraft_modern_vtable;
extern void *ninecraft_platform_find_vtable(void);

void ninecraft_pure_virtual_trap(void) {
    void *ra = __builtin_return_address(0);
    printf("!! __cxa_pure_virtual called from %p\n", ra);
    fflush(stdout);
    if (ninecraft_mSingleton_slot) {
        void *obj = *ninecraft_mSingleton_slot;
        void *vt = obj ? *(void **)obj : NULL;
        printf("!! trap diag: mSingleton=%p obj=%p vptr=%p ours=%p\n",
               (void *)ninecraft_mSingleton_slot, obj, vt, ninecraft_modern_vtable);
    }
    abort();
}


#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>

/* Lightweight fault reporter.  Version-agnostic: it only prints the faulting
   offset inside libminecraftpe (relative to the load base the host recorded)
   plus the registers, which is enough to find the failing instruction in the
   matching .so with a disassembler. */
unsigned int g_so_load_base = 0;

/* Somebody has to answer the `%gs:0x14` stack canary reads the 0.16 build
   compiles in (Linux TLS); on Windows GS has no base, so the very first
   `mov %gs:0x14,%eax` faults.  Every site is rewritten to read this global
   instead - one fixed value, so the store/compare pairs stay consistent. */
unsigned int g_nc_canary = 0x5a5a1234u;

static int nc_is_code(DWORD p);

void ninecraft_patch_gs_canary(void);
void ninecraft_patch_gs_canary(void) {
    unsigned char *base, *p;
    size_t total = 0, scan_off = 0, scan_len = 0;
    MEMORY_BASIC_INFORMATION mbi;
    DWORD old;
    int n = 0;
    size_t i;

    if (!g_so_load_base) return;
    base = (unsigned char *)(uintptr_t)g_so_load_base;

    /* Walk only the pages the loader marked executable: .rodata and
       .data.rel.ro share the same PT_LOAD in this build and can hold the same
       byte pattern by accident. */
    p = base;
    {
        unsigned char *stop = base + (32u << 20);
        while (p < stop && VirtualQuery(p, &mbi, sizeof mbi) == sizeof mbi) {
            unsigned char *rstart = (unsigned char *)mbi.BaseAddress;
            unsigned char *rend = rstart + mbi.RegionSize;
            if (mbi.State == MEM_COMMIT && nc_is_code(mbi.Protect)) {
                unsigned char *q;
                if (VirtualProtect(rstart, mbi.RegionSize, PAGE_EXECUTE_READWRITE, &old)) {
                    q = rstart;
                    while (q + 7 <= rend) {
                        if (q[0] == 0x65) {
                            if (q[1] == 0xa1 && q[2] == 0x14 && q[3] == 0 && q[4] == 0 && q[5] == 0) {
                                q[0] = 0xa1;
                                *(unsigned int *)(q + 1) = (unsigned int)(uintptr_t)&g_nc_canary;
                                q[5] = 0x90;
                                q += 6;
                                n++;
                                continue;
                            }
                            if ((q[1] == 0x8b || q[1] == 0x3b || q[1] == 0x33 || q[1] == 0x2b) &&
                                (q[2] & 0xc7) == 0x05 &&
                                q[3] == 0x14 && q[4] == 0 && q[5] == 0 && q[6] == 0) {
                                unsigned char op = q[1], modrm = q[2];
                                q[0] = 0x90;
                                q[1] = op;
                                q[2] = modrm;
                                *(unsigned int *)(q + 3) = (unsigned int)(uintptr_t)&g_nc_canary;
                                q += 7;
                                n++;
                                continue;
                            }
                        }
                        q++;
                    }
                    VirtualProtect(rstart, mbi.RegionSize, old, &old);
                }
            }
            if (rend <= p) break;
            p = rend;
        }
    }
    (void)total;
    (void)scan_off;
    (void)scan_len;
    printf("canary: patched %d %%gs:0x14 site(s)\n", n);
    fflush(stdout);
}
const char *g_so_load_path = NULL;
static int g_fault_reported = 0;

/* Which loaded module owns `addr`?  Outside the engine .so a return address is
   only useful if it can be turned into "module+offset", otherwise a crash that
   walks through our own glue (or through msvcrt) reads as an anonymous stack
   word and hides the caller. */
static HMODULE nc_mod_name(unsigned addr) {
    HMODULE found = NULL;
    HANDLE snap = CreateToolhelp32Snapshot(0x00000008, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return NULL;
    MODULEENTRY32 me;
    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) {
        do {
            unsigned base = (unsigned)(uintptr_t)me.modBaseAddr;
            if (addr >= base && addr < base + me.modBaseSize) {
                found = (HMODULE)(uintptr_t)base;
                break;
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
    return found;
}

static const char *nc_mod_label(unsigned addr) {
    static char buf[96];
    HMODULE m = nc_mod_name(addr);
    if (!m) return NULL;
    char path[MAX_PATH];
    const char *name = "?";
    if (GetModuleFileNameA(m, path, sizeof(path))) {
        const char *slash = strrchr(path, '\\');
        name = slash ? slash + 1 : path;
    }
    snprintf(buf, sizeof(buf), "%s+%08x", name, addr - (unsigned)(uintptr_t)m);
    return buf;
}

static int nc_addr_exec(unsigned int p) {
    MEMORY_BASIC_INFORMATION mbi;
    if (p < 0x10000u) return 0;
    if (VirtualQuery((void *)(uintptr_t)p, &mbi, sizeof(mbi)) != sizeof(mbi)) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & PAGE_GUARD) return 0;
    return (mbi.Protect & 0xF0u) != 0;
}

static int g_callfix_count = 0;

/* 0.15.10: Json::Value::get(const char*, const Value&) at +0x27 dereferences the
   key/self operand before it ever looks at the type tag, so a caller that hands
   it a junk pointer (Block::getVisualShape on a chunk worker does) kills the
   process.  Because a null/odd Json::Value takes the very next branch anyway,
   the fault is resumable: repair esi from the GOT slot it was loading and jump
   to the "copy the default" path.  Filled in by nc_install_json_guard(). */
static unsigned g_json_fault_off, g_json_ret_off, g_json_got_disp;
static int g_jsonfix_count;

static LONG WINAPI ninecraft_fault_veh(EXCEPTION_POINTERS *info) {
    EXCEPTION_RECORD *rec = info->ExceptionRecord;
    CONTEXT *c = info->ContextRecord;
    if (rec->ExceptionCode != EXCEPTION_ACCESS_VIOLATION &&
        rec->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION &&
        rec->ExceptionCode != EXCEPTION_PRIV_INSTRUCTION) {
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (g_fault_reported > 3) return EXCEPTION_CONTINUE_SEARCH;
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && g_json_fault_off &&
        (unsigned)(c->Eip - g_so_load_base) == g_json_fault_off && g_jsonfix_count < 512) {
        unsigned slot = (unsigned)c->Ebx - g_json_got_disp;
        MEMORY_BASIC_INFORMATION mbi;
        if (slot > 0x10000u &&
            VirtualQuery((void *)(uintptr_t)slot, &mbi, sizeof(mbi)) == sizeof(mbi) &&
            mbi.State == MEM_COMMIT && (mbi.Protect & 0xFFu)) {
            g_jsonfix_count++;
            if (g_jsonfix_count <= 4) {
                printf("!! jsonfix #%d: null Json::Value::get on worker, default returned\n",
                       g_jsonfix_count);
                fflush(stdout);
            }
            c->Esi = *(unsigned *)(uintptr_t)slot;
            c->Eip = g_so_load_base + g_json_ret_off;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    /* A `call` through a function pointer that was taken from engine memory we
       only partly understand lands in a non-executable page.  The call has
       already pushed its return address, so the frame can be resumed as if the
       callee had returned zero - that keeps the process (and 0.16's task
       scheduler in particular) alive instead of dying on the spot. */
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        rec->NumberParameters > 1 &&
        (unsigned)rec->ExceptionInformation[1] == (unsigned)c->Eip &&
        g_callfix_count < 64u &&
        !nc_addr_exec((unsigned)c->Eip)) {
        unsigned int sp = (unsigned)c->Esp;
        MEMORY_BASIC_INFORMATION mbi;
        if (sp > 0x10000u &&
            VirtualQuery((void *)(uintptr_t)sp, &mbi, sizeof(mbi)) == sizeof(mbi) &&
            mbi.State == MEM_COMMIT && !(mbi.Protect & PAGE_GUARD) && (mbi.Protect & 0xFFu)) {
            unsigned int ret = *(unsigned *)(uintptr_t)sp;
            if (nc_addr_exec(ret)) {
                g_callfix_count++;
                printf("!! callfix #%u: call %08x resumed at %08x (esp %08x)\n",
                       g_callfix_count, (unsigned)c->Eip, ret, sp);
                fflush(stdout);
                c->Eip = ret;
                c->Esp = sp + 4;
                c->Eax = 0;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
        }
    }
    g_fault_reported++;
    /* Same bad indirect call, but no usable return address on the stack: lose
       the worker thread instead of the whole process.  Losing one queue worker
       costs throughput; losing the process costs everything. */
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        rec->NumberParameters > 1 &&
        (unsigned)rec->ExceptionInformation[1] == (unsigned)c->Eip &&
        !nc_addr_exec((unsigned)c->Eip) &&
        (rec->ExceptionInformation[0] == 8 || rec->ExceptionInformation[0] == 0)) {
        extern void nc_thread_name(unsigned long tid, void **start_out, unsigned *stack_out);
        void *st = NULL;
        unsigned sk = 0;
        nc_thread_name((unsigned long)GetCurrentThreadId(), &st, &sk);
        if (st) {
            printf("!! worker %08x lost at %08x\n", (unsigned)(uintptr_t)st, (unsigned)c->Eip);
            fflush(stdout);
            ExitThread(0);
        }
    }
    printf("!! fault code=%08lx eip=%08x off=%08x bad=%08x mode=%s\n",
           (unsigned long)rec->ExceptionCode,
           (unsigned)c->Eip,
           (unsigned)(c->Eip - g_so_load_base),
           (unsigned)(rec->NumberParameters > 1 ? (unsigned)rec->ExceptionInformation[1] : 0),
           (rec->NumberParameters > 0 && rec->ExceptionInformation[0] == 1) ? "write" : "read");
    {
        if (nc_mod_name((unsigned)c->Eip))
            printf("!!   eip module: %s\n", nc_mod_label((unsigned)c->Eip));
        printf("!!   bases: exe=%08x so=%08x eip-exe=%08x\n",
               (unsigned)(uintptr_t)GetModuleHandleA(NULL), (unsigned)g_so_load_base,
               (unsigned)c->Eip - (unsigned)(uintptr_t)GetModuleHandleA(NULL));
    }
    {
        /* Is the faulting thread running on a stack that is not its own?  That
           would let another thread's frame overwrite the locals here, which is
           exactly how a `std::function` manager ends up pointing into a stack. */
        NT_TIB *tib = (NT_TIB *)(uintptr_t)NtCurrentTeb();
        printf("!!   tib: stackBase=%08x stackLimit=%08x allocBase=%08x\n",
               (unsigned)(uintptr_t)tib->StackBase, (unsigned)(uintptr_t)tib->StackLimit,
               (unsigned)(uintptr_t)tib->StackBase);
        printf("!!   esp in own stack: %s\n",
               ((uintptr_t)c->Esp < (uintptr_t)tib->StackBase &&
                (uintptr_t)c->Esp >= (uintptr_t)tib->StackLimit) ? "yes" : "NO");
        {
            MEMORY_BASIC_INFORMATION mbi;
            if (VirtualQuery((void *)(uintptr_t)c->Esp, &mbi, sizeof(mbi)) == sizeof(mbi)) {
                printf("!!   esp region: base=%08x size=%08x type=%08x protect=%08x\n",
                       (unsigned)(uintptr_t)mbi.AllocationBase, (unsigned)mbi.RegionSize,
                       (unsigned)mbi.Type, (unsigned)mbi.Protect);
            }
        }
    }
    printf("!!   eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x\n",
           (unsigned)c->Eax, (unsigned)c->Ebx, (unsigned)c->Ecx, (unsigned)c->Edx,
           (unsigned)c->Esi, (unsigned)c->Edi, (unsigned)c->Ebp, (unsigned)c->Esp);
    printf("!!   rel: ecx-base=%08x esi-base=%08x eax-base=%08x edi-base=%08x ebx-base=%08x\n",
           (unsigned)(c->Ecx - g_so_load_base), (unsigned)(c->Esi - g_so_load_base),
           (unsigned)(c->Eax - g_so_load_base), (unsigned)(c->Edi - g_so_load_base),
           (unsigned)(c->Ebx - g_so_load_base));
    {
        extern void nc_thread_name(unsigned long tid, void **start_out, unsigned *stack_out);
        extern unsigned nc_thread_total(void);
        void *start = NULL;
        unsigned stk = 0;
        unsigned long tid = (unsigned long)GetCurrentThreadId();
        nc_thread_name(tid, &start, &stk);
        if (start) {
            printf("!!   thread tid=%lu start=%08x so+%08x (of %u)\n", tid,
                   (unsigned)(uintptr_t)start, (unsigned)(uintptr_t)start - g_so_load_base,
                   nc_thread_total());
        } else {
            printf("!!   thread tid=%lu (main or unregistered, total %u)\n", tid, nc_thread_total());
        }
    }
    {
        /* Which host DLL owns EIP, if it is not the engine library?  Tells a
           fault inside our own CRT/host glue apart from one inside the .so. */
        HANDLE snap = CreateToolhelp32Snapshot(0x00000008, GetCurrentProcessId());
        if (snap != INVALID_HANDLE_VALUE) {
            MODULEENTRY32 me;
            me.dwSize = sizeof(me);
            if (Module32First(snap, &me)) {
                do {
                    unsigned base = (unsigned)(uintptr_t)me.modBaseAddr;
                    if (c->Eip >= base && c->Eip < base + me.modBaseSize) {
                        printf("!!   eip in %s +%08x\n", me.szModule, (unsigned)(c->Eip - base));
                        break;
                    }
                } while (Module32Next(snap, &me));
            }
            CloseHandle(snap);
        }
    }
    {
        /* EBP chain: [ebp] = caller's ebp, [ebp+4] = return address.  This is the
           only unwinder available without symbols, and it is enough to name the
           calls that led here. */
        unsigned ebp = (unsigned)c->Ebp;
        unsigned *stk = (unsigned *)(uintptr_t)(c->Esp & ~3u);
        for (int si = 0; si < 160; si++) {
            unsigned w = stk[si];
            if (w < g_so_load_base) continue;
            if (w - g_so_load_base >= 0x2400000u) continue;
            printf("!!   so frame +%d: %08x so+%08x\n", si * 4, w, w - g_so_load_base);
        }
        printf("!!   align: esp%%16=%u ebp%%16=%u\n", (unsigned)c->Esp & 15u, ebp & 15u);
        {
            /* Object chain: when the jump lands in a heap address, the object
               whose vtable produced it is the interesting thing. */
            unsigned regs[6] = { (unsigned)c->Esi, (unsigned)c->Edi,
                                 (unsigned)c->Eax, (unsigned)c->Ecx,
                                 (unsigned)c->Edx, (unsigned)c->Ebx };
            for (int ri = 0; ri < 6; ri++) {
                unsigned p = regs[ri];
                MEMORY_BASIC_INFORMATION mbi;
                if (p < 0x10000u) continue;
                if (VirtualQuery((void *)(uintptr_t)p, &mbi, sizeof(mbi)) != sizeof(mbi)) continue;
                if (mbi.State != MEM_COMMIT || (mbi.Protect & 0x100)) continue; /* guard */
                printf("!!   r%d[%08x]: %08x %08x %08x %08x\n", ri, p,
                       ((unsigned *)(uintptr_t)p)[0], ((unsigned *)(uintptr_t)p)[1],
                       ((unsigned *)(uintptr_t)p)[2], ((unsigned *)(uintptr_t)p)[3]);
            }
        }
        /* registerUVs call frame: arg1 = &vector<pair<TextureUVCoordinateSet,
           Rect2D>>, arg2 = &TextureData.  Printing what the engine actually
           passed separates "the atlas image is the wrong size" from "the UV
           table belongs to a different atlas". */
        if ((unsigned)(c->Eip - g_so_load_base) == 0x006ca41bu) {
            unsigned *args = (unsigned *)(uintptr_t)ebp;
            unsigned vecp = args[2], tdp = args[3];
            printf("!!   ruvs: vec=%08x td=%08x\n", vecp, tdp);
            if (vecp > 0x10000u) {
                unsigned *v = (unsigned *)(uintptr_t)vecp;
                unsigned b = v[0], e = v[1];
                printf("!!   ruvs: begin=%08x end=%08x bytes=%d\n", b, e, (int)(e - b));
                if (b > 0x10000u && b < e) {
                    unsigned *el = (unsigned *)(uintptr_t)b;
                    int n = (int)(e - b) / 48;
                    if (n > 10) n = 10;
                    for (int k = 0; k < n; k++) {
                        unsigned *p = el + k * 12;
                        printf("!!   ruvs: el%d %d %d %d %d | %d %d %d %d | %d %d %d %d\n", k,
                               (int)p[0], (int)p[1], (int)p[2], (int)p[3],
                               (int)p[4], (int)p[5], (int)p[6], (int)p[7],
                               (int)p[8], (int)p[9], (int)p[10], (int)p[11]);
                    }
                }
            }
            if (tdp > 0x10000u) {
                unsigned *t = (unsigned *)(uintptr_t)tdp;
                printf("!!   ruvs: td w=%d h=%d data=%08x\n", (int)t[0], (int)t[1], t[2]);
            }
        }
        for (int i = 0; i < 24; i++) {
            unsigned *fp;
            unsigned ret, next;
            if (ebp < 0x10000u || (ebp & 3u)) break;
            fp = (unsigned *)(uintptr_t)ebp;
            ret = fp[1];
            next = fp[0];
            if (!ret) break;
            if (ret >= g_so_load_base && ret < g_so_load_base + 0x02000000u)
                printf("!!   ebp[%2d] %08x so+%08x\n", i, ret, ret - g_so_load_base);
            else if (nc_mod_name(ret))
                printf("!!   ebp[%2d] %08x %s\n", i, ret, nc_mod_label(ret));
            else
                printf("!!   ebp[%2d] %08x (outside so)\n", i, ret);
            if (next <= ebp) break;
            ebp = next;
        }
    }
    {
        unsigned *sp = (unsigned *)(uintptr_t)c->Esp;
        printf("!!   stack: %08x %08x %08x %08x %08x %08x\n",
               sp[0], sp[1], sp[2], sp[3], sp[4], sp[5]);
        /* Any word that looks like a return address into libminecraftpe is the
           fastest way to the caller, whatever intermediate library faulted. */
        int shown = 0;
        for (int i = 0; i < 0x400 && shown < 8; i++) {
            unsigned v = sp[i];
            if (v >= g_so_load_base && v < g_so_load_base + 0x02000000u) {
                printf("!!   so frame +%d: %08x so+%08x\n", i, v, v - g_so_load_base);
                shown++;
            }
        }
    }
    {
        /* Follow the object the faulting thunk was reading through (%esi here is
           the MinecraftClient instance).  A field that points at text instead of
           an object shows up immediately as a printable string. */
        unsigned esi = (unsigned)c->Esi;
        printf("!!   esi=%08x around +0x140..+0x160:\n", esi);
        for (unsigned o = 0x140; o <= 0x160; o += 4) {
            unsigned v = 0;
            void *a = (void *)(uintptr_t)(esi + o);
            if (!IsBadReadPtr(a, 4)) v = *(unsigned *)a;
            printf("!!     +%03x = %08x\n", o, v);
        }
        unsigned f = IsBadReadPtr((void *)(uintptr_t)(esi + 0x148), 4)
                         ? 0 : *(unsigned *)(uintptr_t)(esi + 0x148);
        printf("!!   [esi+0x148] = %08x\n", f);
        unsigned levels[2] = { f, 0 };
        if (f && !IsBadReadPtr((void *)(uintptr_t)(f + 4), 4))
            levels[1] = *(unsigned *)(uintptr_t)(f + 4);
        for (int lvl = 0; lvl < 2; lvl++) {
            unsigned p = levels[lvl];
            if (!p || IsBadReadPtr((void *)(uintptr_t)p, 64)) {
                printf("!!   level %d: %08x unreadable\n", lvl + 1, p);
                continue;
            }
            unsigned *q = (unsigned *)(uintptr_t)p;
            printf("!!   level %d @%08x:", lvl + 1, p);
            for (int i = 0; i < 12; i++) printf(" %08x", q[i]);
            printf("  ascii:");
            const char *ch = (const char *)(uintptr_t)p;
            for (int i = 0; i < 32; i++) putchar(ch[i] >= 32 && ch[i] < 127 ? ch[i] : '.');
            printf("\n");
        }
    }
    {
        const char *dump = getenv("NINE_DUMP");
        if (dump) {
            unsigned off = (unsigned)strtoul(dump, NULL, 16);
            unsigned *p = (unsigned *)(uintptr_t)(g_so_load_base + off);
            printf("!!   dump so+%08x:", off);
            for (int i = 0; i < 24; i++) printf(" %08x", p[i]);
            printf("\n");
        }
    }
    fflush(stdout);
    return EXCEPTION_CONTINUE_SEARCH;
}

void ninecraft_fault_veh_install(void) {
    static int done;
    if (done) return;
    done = 1;
    AddVectoredExceptionHandler(1, ninecraft_fault_veh);
}

/* ---- version-agnostic function hooks ----------------------------------------
   The per-version tables elsewhere patch by raw offset, which only holds for
   the build they were measured on.  Everything here finds its target by mangled
   name, so it keeps working for 0.12 through 0.16 as long as the signature did
   not change. */

/* ---- unpatch / call / repatch -----------------------------------------------
   A detour overwrites the callee's prologue, so a replacement that wants the
   original body first has to put those bytes back.  The engine's UI runs on the
   main thread only, so a short window with the patch off is safe. */
typedef struct {
    unsigned char *target;
    unsigned char saved[8];
    void *impl;
    int have;
} nc_patch_t;

static int nc_patch_save(nc_patch_t *p, void *target) {
    DWORD old;
    p->target = (unsigned char *)target;
    p->have = 0;
    if (!target) return 0;
    if (!VirtualProtect(target, 8, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(p->saved, target, 8);
    VirtualProtect(target, 8, old, &old);
    p->have = 1;
    return 1;
}

static void nc_patch_off(nc_patch_t *p) {
    DWORD old;
    if (!p->have || !p->target) return;
    if (VirtualProtect(p->target, 8, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(p->target, p->saved, 8);
        VirtualProtect(p->target, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p->target, 8);
    }
}

static void nc_patch_on(nc_patch_t *p) {
    DWORD old;
    long delta;
    if (!p->have || !p->target || !p->impl) return;
    delta = (long)((uintptr_t)p->impl - ((uintptr_t)p->target + 5));
    if (VirtualProtect(p->target, 8, PAGE_EXECUTE_READWRITE, &old)) {
        p->target[0] = 0xE9;
        *(long *)(p->target + 1) = delta;
        VirtualProtect(p->target, 8, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p->target, 8);
    }
}

/* Detour plus a record of the original bytes, so the real body stays
   reachable: nc_patch_off() to run it, nc_patch_on() to arm the detour again. */
static int nc_hook_keep(void *handle, const char *name, void *impl, int argc, unsigned pop, nc_patch_t *rec) {
    void *target = android_dlsym(handle, name);
    void *thunk;
    extern void *nc_thunk_make_named(void *impl, int argc, unsigned pop, const char *name);
    if (getenv("NINE_NOHOOKS") || !target) return 0;
    if (!nc_patch_save(rec, target)) return 0;
    thunk = nc_thunk_make_named(impl, argc, pop, name);
    if (!thunk) return 0;
    rec->impl = thunk;
    nc_patch_on(rec);
    return 1;
}

static void nc_write_jmp(void *at, void *impl) {
    unsigned char *p = (unsigned char *)at;
    DWORD old;
    long delta = (long)((uintptr_t)impl - ((uintptr_t)at + 5));
    if (!VirtualProtect(p, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    p[0] = 0xE9;
    *(long *)(p + 1) = delta;
    VirtualProtect(p, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 5);
}

static void nc_detour(void *handle, const char *name, void *impl) {
    void *target = android_dlsym(handle, name);
    if (!target) {
        printf("hooks: %s missing\n", name);
        return;
    }
    nc_write_jmp(target, impl);
}

/* Same, for the parts of the library that carry no name: an unnamed class's
   member can only be named by its offset, and an exported neighbour is used to
   learn where the image was mapped this run. */
void *nc_thunk_make_named(void *impl, int argc, unsigned pop, const char *name);

static void nc_detour_at(void *handle, const char *anchor, unsigned anchor_off,
                         unsigned target_off, void *impl, int argc, unsigned pop,
                         const char *label) {
    void *a = android_dlsym(handle, anchor);
    void *thunk;
    if (!a) {
        printf("hooks: anchor %s missing\n", anchor);
        return;
    }
    thunk = nc_thunk_make_named(impl, argc, pop, label);
    if (!thunk) return;
    nc_write_jmp((unsigned char *)a - anchor_off + target_off, thunk);
}

/* ---- ABI: how many argument bytes the ORIGINAL pops ---------------------
   These entry points do not share one convention.  Some end with `ret $4`
   (callee drops `this`, the caller drops the rest), others with a bare `ret`
   (caller drops everything).  Measured per symbol from the `.so` epilogues;
   0.12-0.16 agree on every entry below, and the values were cross-checked
   between 0.13.2 and 0.14.3.  A stub that pops the wrong amount leaves the
   engine's ESP off by 4, which only surfaces much later inside an unrelated
   SSE store (odd EBP -> fault on a `movdqa`).
   So every replacement is reached through a generated trampoline that copies
   the arguments and returns with the pop count of the function it stands in for. */
static const struct nc_pop_entry {
    const char *sym;
    unsigned short pop;
} nc_pop_table[] = {
    { "_ZN8Resource11loadTextureERK16ResourceLocation", 4 },
    { "_ZN8Resource4loadERK16ResourceLocationRSs", 0 },
    { "_ZN15UIDefRepository12loadDefsListERK16ResourceLocation", 0 },
    { "_ZN15UIDefRepository13_addNamespaceERKSs", 0 },
    { "_ZN19ResourcePackManagerC1ERKSs", 4 },
    /* caller-cleans (bare `ret`) */
    /* 0.15 Social::ImageService's ctor and crossplat's pool singleton both end
       in a plain `ret` and leave all arguments to the caller (verified from
       std::make_unique's frame: it reads its own locals at 0x18(%esp) right
       after the call, so ESP must come back untouched).  A 4-byte pop here
       shifts the caller's frame and the next string hand-off writes through
       garbage. */
    { "_ZN6Social12ImageServiceC1ERNS_11UserManagerERKSsb", 0 },
    { "_ZN6Social12ImageServiceC2ERNS_11UserManagerERKSsb", 0 },
    { "_ZN9crossplat10threadpool15shared_instanceEv", 0 },
    /* callee pops the hidden structure-return pointer, caller pops the rest */
    { "_ZN12StoreFactory12createStoresER15MinecraftClientR23StoreListenerMultistore", 4 },
    /* 0.16 spells the same factory without the MinecraftClient argument; it still
       pops the hidden vector-return pointer (ret $4). */
    { "_ZN12StoreFactory12createStoresER23StoreListenerMultistoreP25OculusPlatformMessagePump", 4 },
    { "_ZNK19AppPlatform_android15getSystemRegionEv", 0 },
    { "_ZN19AppPlatform_android12hideKeyboardEv", 0 },
    { "_ZN19AppPlatform_android11swapBuffersEv", 0 },
    { "_ZN19AppPlatform_android22getExternalStoragePathEv", 0 },
    { "_ZN19AppPlatform_android22getInternalStoragePathEv", 0 },
    { "_ZN19AppPlatform_android15getUserdataPathEv", 0 },
    { "_ZN19AppPlatform_android24getUserdataPathForLevelsEv", 0 },
    { "_ZN19AppPlatform_android19getPlatformTempPathEv", 0 },
    { "_ZN19AppPlatform_android14getScreenWidthEv", 0 },
    { "_ZN19AppPlatform_android15getScreenHeightEv", 0 },
    { "_ZN19AppPlatform_android22getPixelsPerMillimeterEv", 0 },
    { "_ZN19AppPlatform_android16isNetworkEnabledEb", 0 },
    { "_ZN19AppPlatform_android18getAvailableMemoryEv", 0 },
    { "_ZN19AppPlatform_android7loadPNGER9ImageDataRKSs15TextureLocation", 0 },
    { "_ZN19AppPlatform_android7loadTGAER9ImageDataRKSs15TextureLocation", 0 },
    { "_ZN4I18n12getLocaleForERKSs", 0 },
    { "_ZN4I18n13loadLanguagesEv", 0 },
    { "_ZN11JVMAttacher11forceDetachEv", 0 },
    { "_ZN11JVMAttacherC1EP7_JavaVM", 0 },
    { "_ZN11JVMAttacherC2EP7_JavaVM", 0 },
    { "_ZN3mce14RenderMaterial15_parseStateNameERKSs", 0 },
    { "_ZN19AppPlatform_android12getImagePathERKSsb", 4 },
    { "_ZN19AppPlatform_android7loadPNGER9ImageDataRKSsb", 0 },
    { "_ZN19AppPlatform_android7loadTGAER9ImageDataRKSsb", 0 },
    { "_ZN19AppPlatform_android12getImagePathERKSs", 4 },
    { "_ZNK12Localization10_getSimpleERKSs", 4 },
    { "_ZNK12Localization3getERKSsRSsRKSt6vectorISsSaISsEE", 0 },
    { "_ZN19AppPlatform_android16getApplicationIdEv", 4 },
    { "_ZN15MinecraftClient14checkForPiracyEv", 0 },
    { "_ZN11JVMAttacher6getEnvEv", 0 },
    { "_ZN7JavaEnvC1Ev", 0 },
    { "_ZN7JavaEnvC2Ev", 0 },
    { "_ZN8JavaUtil5getVMEv", 0 },
    { "_ZN19NativeStoreListenerC1ER13StoreListener", 0 },
    { "_ZN19NativeStoreListenerC2ER13StoreListener", 0 },
    { "_ZN12StoreFactory11createStoreER13StoreListener", 0 },
    { "_ZNK12Localization17getCommaSeperatorEv", 0 },
    { "_ZN9GameStore29registerLicenseChangeCallbackESt8functionIFvvEE", 0 },
    { "_ZN9GameStore16registerListenerER13StoreListener", 0 },
    { "_ZN9GameStore18unregisterListenerER13StoreListener", 0 },
    { "_ZN9GameStore18onStoreInitializedEb", 0 },
    { "_ZN9GameStore14queryPurchasesESt8functionIFv11QueryResultEE", 0 },
    { "_ZN9GameStore13queryProductsERKSt6vectorISsSaISsEESt8functionIFv11QueryResultEE", 0 },
    { "_ZN9GameStore8purchaseERKSsSt8functionIFv14PurchaseResultEE", 0 },
    { "_ZN9GameStore12purchaseGameESt8functionIFv14PurchaseResultEE", 0 },
    { "_ZNK9GameStore11isAvailableEv", 0 },
    { "_ZNK9GameStore29allowsQueryPurchasesOnStartupEv", 0 },
    { "_ZNK9GameStore7isTrialEv", 0 },
    /* callee pops `this` only (`ret $4`) */
    { "_ZNK7leveldb6Status8ToStringEv", 4 },
    { "_ZN19ExtendedCertificate11getIdentityERK11Certificate", 4 },
    { "_Z20_storageStateMessage17LevelStorageState", 4 },
    { "_ZN14BackupProxyEnv17NewSequentialFileERKSsPPN7leveldb14SequentialFileE", 4 },
    { "_ZN14BackupProxyEnv19NewRandomAccessFileERKSsPPN7leveldb16RandomAccessFileE", 4 },
    { "_ZN14BackupProxyEnv15NewWritableFileERKSsPPN7leveldb12WritableFileE", 4 },
    { "_ZN14BackupProxyEnv10DeleteFileERKSs", 4 },
    { "_ZN14BackupProxyEnv10RenameFileERKSsS1_", 4 },
    { "_ZN19AppPlatform_android13readAssetFileERKSs", 4 },
    { "_ZN21AppPlatform_android2313readAssetFileERKSs", 4 },
    { "_ZN11AppPlatform13readAssetFileERKSs", 4 },
    { "_ZN19AppPlatform_android12getImagePathERKSs15TextureLocation", 4 },
    { "_ZN19AppPlatform_android13getDateStringEi", 4 },
    { "_ZN19AppPlatform_android20getPlatformStringVarEi", 4 },
    { "_ZN19AppPlatform_android21getBroadcastAddressesEv", 4 },
    { "_ZN19AppPlatform_android12getModelNameEv", 4 },
    { "_ZN19AppPlatform_android11getDeviceIdEv", 4 },
    { "_ZN19AppPlatform_android10createUUIDEv", 4 },
    { "_ZNK12Localization15getLanguageCodeEv", 4 },
    { "_ZNK12Localization19getFullLanguageCodeEv", 4 },
    /* returns std::string by sret and pops just that pointer; 0.16 spells it as a
       member function (sret, this) but still ends in `ret $4`. */
    { "_ZN4xbox8services12java_interop16read_config_fileEv", 4 },
    /* telemetry HTTP (0.12-0.13): every one of these ends in a bare `ret`. */
    { "_ZN11JVMAttacher6getEnvEv", 0 },
    { "_ZN26HTTPRequestInternalAndroidC1ER11HTTPRequest", 0 },
    { "_ZN26HTTPRequestInternalAndroidC2ER11HTTPRequest", 0 },
    { "_ZN26HTTPRequestInternalAndroid4sendEv", 0 },
    { "_ZN26HTTPRequestInternalAndroid5abortEv", 0 },
    { NULL, 0 }
};

/* Reading the epilogue out of the image: a function either ends in `ret`
   (caller drops the arguments) or `ret imm16` (it drops them itself), and never
   mixes the two.  The first return opcode in the body therefore tells the
   convention, and stating it per symbol is more reliable than assuming that a
   whole engine version kept one style - 0.13.2 does not. */
static unsigned nc_pop_probe(void *fn) {
    const unsigned char *p = (const unsigned char *)fn;
    int i;
    if (!p) return 0xFFFFFFFFu;
    for (i = 0; i < 1024; i++) {
        if (p[i] == 0xC3) return 0;
        if (p[i] == 0xC2) return (unsigned)p[i + 1] | ((unsigned)p[i + 2] << 8);
    }
    return 0xFFFFFFFFu;
}

void *nc_thunk_make_named(void *impl, int argc, unsigned pop, const char *name);

/* Last engine return address seen by a thunk: tells a diagnostic which call site
   inside the library drove the hook, without a debugger. */
unsigned g_nc_last_caller;

unsigned nc_pop_for(const char *sym) {
    for (int i = 0; nc_pop_table[i].sym; i++) {
        if (!strcmp(nc_pop_table[i].sym, sym)) {
            return nc_pop_table[i].pop;
        }
    }
    /* 0.15 switched the compiler's member-function epilogue from `ret $4` to a
       plain `ret` with the caller dropping the arguments (checked on
       GameStore::allowsSubscriptions, Social::ImageService's ctor and
       crossplat's pool singleton: all leave ESP untouched).  Using the 0.13/14
       default there leaves the caller's frame 4 bytes short, which shows up
       much later as a write through a garbage string pointer. */
    if (version_id >= version_id_0_15_0) {
        return 0;
    }
    return 4; /* `ret $4`: what a GNU x86 member function normally does */
}

/* Diagnostic: the engine is supposed to call us with ESP == 12 (mod 16).  If it
   is not, the drift happened BEFORE this call site, and knowing which entry
   point sees it first is what makes the real culprit findable.  With
   NINE_ABILOG every entry is traced, which also shows the last hook the engine
   visited before it died. */
static int nc_trace_state;
void nc_trace_entry(const char *name, int esp_mod16) {
    static int budget = 24;
    if (nc_trace_state == 0) {
        nc_trace_state = getenv("NINE_ABILOG") ? 1 : -1;
    }
    if (nc_trace_state == 1) {
        printf("abi: call %s esp%%16=%d\n", name, esp_mod16);
        fflush(stdout);
        return;
    }
    if (esp_mod16 != 12 && budget-- > 0) {
        printf("!! abi: %s entered with esp%%16=%d (expected 12)\n", name, esp_mod16);
        fflush(stdout);
    }
}

/* Build a trampoline: copy `argc` stack arguments, call `impl` (cdecl), then
   return to the engine having removed `pop` argument bytes, exactly like the
   replaced body did.  Keeps EAX (the return value) intact. */
void *nc_thunk_make_named(void *impl, int argc, unsigned pop, const char *name) {
    unsigned char *m;
    int i = 0;
    int k;
    if (argc < 0) argc = 0;
    if (argc > 8) argc = 8;
    k = 4 * argc;
    m = (unsigned char *)VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!m) return NULL;
    /* trace / misalignment probe: always enter the helper, it decides */
    m[i++] = 0x89; m[i++] = 0xE0;                   /* mov  eax,esp        */
    m[i++] = 0x83; m[i++] = 0xE0; m[i++] = 0x0F;    /* and  eax,15         */
    m[i++] = 0x50;                                  /* push eax            */
    m[i++] = 0x68;                                  /* push name           */
    *(const char **)(m + i) = name; i += 4;
    m[i++] = 0xE8;                                  /* call nc_trace_entry */
    *(int *)(m + i) = (int)((unsigned char *)nc_trace_entry - (m + i + 4)); i += 4;
    m[i++] = 0x83; m[i++] = 0xC4; m[i++] = 0x08;    /* add  esp,8          */
    m[i++] = 0x53;                                  /* push ebx            */
    m[i++] = 0x89; m[i++] = 0xE3;                   /* mov  ebx,esp        */
    m[i++] = 0x8B; m[i++] = 0x43; m[i++] = 0x04;    /* mov  4(ebx),eax     */
    m[i++] = 0xA3;                                  /* mov  eax,last_caller */
    *(unsigned *)(m + i) = (unsigned)(uintptr_t)&g_nc_last_caller; i += 4;
    m[i++] = 0x81; m[i++] = 0xEC;                   /* sub  esp,k          */
    *(int *)(m + i) = k; i += 4;
    m[i++] = 0x83; m[i++] = 0xE4; m[i++] = 0xF0;    /* and  esp,-16        */
    m[i++] = 0x81; m[i++] = 0xC4;                   /* add  esp,k          */
    *(int *)(m + i) = k; i += 4;
    for (int a = argc - 1; a >= 0; a--) {
        m[i++] = 0xFF; m[i++] = 0x73;               /* push 8+4a(ebx)      */
        m[i++] = (unsigned char)(8 + 4 * a);
    }
    m[i++] = 0xE8;                                  /* call impl           */
    *(int *)(m + i) = (int)((unsigned char *)impl - (m + i + 4)); i += 4;
    m[i++] = 0x89; m[i++] = 0xDC;                   /* mov  esp,ebx        */
    m[i++] = 0x5B;                                  /* pop  ebx            */
    if (pop) {                                      /* ret  pop            */
        m[i++] = 0xC2;
        *(unsigned short *)(m + i) = (unsigned short)pop; i += 2;
    } else {
        m[i++] = 0xC3;
    }
    FlushInstructionCache(GetCurrentProcess(), m, (SIZE_T)i);
    return m;
}

void *nc_thunk_make(void *impl, int argc, unsigned pop) {
    return nc_thunk_make_named(impl, argc, pop, "?");
}

/* Detour `sym` to `impl`, guessing nothing: argc is how many stack dwords the
   implementation reads, pop comes from the table above. */
void nc_hook(void *handle, const char *name, void *impl, int argc) {
    unsigned pop, table, probed;
    void *real, *thunk;
    if (getenv("NINE_NOHOOKS")) return;
    table = nc_pop_for(name);
    pop = table;
    /* The table was measured from `.so` epilogues and is the one to trust; the
       image probe only fills in for entry points the table does not know, and
       only when it lands on a plausible argument count (a `c3` byte also occurs
       inside immediates, so a wild value has to be thrown away). */
    real = android_dlsym(handle, name);
    probed = real ? nc_pop_probe(real) : 0xFFFFFFFFu;
    if (probed != 0xFFFFFFFFu && probed <= 32) {
        int known = 0;
        for (int i = 0; nc_pop_table[i].sym; i++)
            if (!strcmp(nc_pop_table[i].sym, name)) { known = 1; break; }
        if (!known) pop = probed;
    }
    if (getenv("NINE_ABIPOPDBG")) {
        printf("pop: %s table=%u probe=%d used=%u\n", name, table,
               probed == 0xFFFFFFFFu ? -1 : (int)probed, pop);
        fflush(stdout);
    }
    thunk = nc_thunk_make_named(impl, argc, pop, name);
    if (!thunk) {
        printf("hooks: no memory for %s thunk\n", name);
        return;
    }
    nc_detour(handle, name, thunk);
}

/* Same, but the epilogue is spelled out instead of looked up.  0.16 keeps the
   `ret $4` on the std::string returning i18n getters while the 0.15 default
   assumes a bare `ret`, and a hook that returns without popping the hidden
   return slot leaks four bytes on every call - the caller's frame then walks a
   little further up the stack each time until some unrelated function is
   entered with a garbage `this` (0.16 died in I18n::getCurrentLanguage). */
void nc_hook_pop(void *handle, const char *name, void *impl, int argc, unsigned pop) {
    if (getenv("NINE_NOHOOKS")) return;
    void *thunk = nc_thunk_make_named(impl, argc, pop, name);
    if (!thunk) {
        printf("hooks: no memory for %s thunk\n", name);
        return;
    }
    nc_detour(handle, name, thunk);
}

/* Stubs below are plain cdecl: the trampoline does the popping. */
#define NC_POP1
#define NC_POP2

/* JavaEnv::JavaEnv() dereferences JavaUtil::getVM(), which is null without a
   JVM.  The object it should have produced is an all-zero "no java" handle. */
static void * NC_POP1 nc_java_env_ctor(void *self) {
    *(void **)self = NULL;
    *((char *)self + 4) = 0;
    *((char *)self + 5) = 0;
    return self;
}

/* Return 0 (no JVM) for the store/telemetry probes instead of jumping into a
   Java call on a null VM. */
/* The piracy check walks a store object the Android build only fills in from
   the Play Store service; without it the second dereference lands in garbage.
   Nothing here is licensed by Google Play, so the check is a no-op. */
static void NC_POP1 nc_noop_self(void *self) { (void)self; }

/* BackgroundWorker::Job holds two std::function objects whose _M_manager slot
   is a code pointer into the engine.  0.16 keeps Jobs in a lock-free queue and
   on some paths those slots reach the destructor still holding heap garbage,
   which is then called as a function and lands anywhere.  Destroy the functor
   only when the manager really points at engine code; otherwise just forget it
   (leaks the capture, which is far better than a jump into the stack). */
static int nc_ptr_in_so(unsigned int p) {
    if (p < g_so_load_base) return 0;
    return (p - g_so_load_base) < 0x2400000u;
}
static void NC_POP1 nc_job_clear_guard(void *job) {
    unsigned int *j = (unsigned int *)job;
    int k;
    if (!job) return;
    for (k = 0; k < 2; k++) {
        unsigned int *fn = j + k * 4;          /* std::function body */
        unsigned int mgr = fn[2];              /* _M_manager */
        if (mgr) {
            fn[2] = 0;
            if (nc_ptr_in_so(mgr)) {
                ((void (*)(void *, void *, int))mgr)(fn, fn, 3);
            }
        }
    }
}

static void *nc_ret_zero(void) { return NULL; }
static int nc_ret_false_p1(void *self) { (void)self; return 0; }
static int nc_ret_true_p1(void *self) { (void)self; return 1; }
static void * NC_POP1 nc_ret_zero_p1(void *self) { (void)self; return NULL; }

/* NativeStoreListener's constructor resolves JNI classes and builds a Java
   object through a null JNIEnv.  The store is unused in a local world, so the
   listener is left as a zeroed handle. */
static void * NC_POP2 nc_native_listener_ctor(void *self, void *listener) {
    (void)listener;
    memset(self, 0, 8);
    return self;
}

/* StoreFactory::createStore() walks into the Play store stack, which is pure
   JNI.  Report "no store": the single player flow never touches it, and the
   GameStore layer already has a "not available" path. */
static void * NC_POP1 nc_no_store(void *listener) { (void)listener; return NULL; }

/* GameStore keeps its Store* at +4, and that pointer only ever comes out of the
   JNI store factory, so on this host it holds whatever the dead JNI shim left
   behind.  0.12's MinecraftClient::startLocalServer asks the store for its state
   right after it spins a world up and takes anything but 1 as a failure, which
   is where "Create World!" used to die.  Hand it a stub whose whole vtable
   answers "licensed/available", installed the first time the engine registers a
   license callback (that call is made from MinecraftClient::init, which is also
   where the GameStore pointer is stored). */
static int nc_store_state_stub(void *self) { (void)self; return 1; }

static void *nc_store_stub_obj(void) {
    static void *vt[32];
    static void *obj;
    if (!obj) {
        for (int i = 0; i < 32; i++) vt[i] = (void *)nc_store_state_stub;
        obj = malloc(8);
        if (obj) {
            ((void **)obj)[0] = vt;
            ((void **)obj)[1] = NULL;
        }
    }
    return obj;
}

static int nc_looks_like_object(void *p) {
    if (!p || IsBadReadPtr(p, 8)) return 0;
    void *vt = *(void **)p;
    if (!vt || IsBadReadPtr(vt, 4)) return 0;
    unsigned a = (unsigned)(uintptr_t)vt;
    if (a >= g_so_load_base && a - g_so_load_base < 0x2400000u) return 1;
    return nc_mod_name(a) != 0;
}

static void *nc_game_store_license_cb(void *self, void *fn) {
    (void)fn;
    /* Only 0.12 asks the store for a state during world creation; 0.13 and
       later never touch the pointer, and giving them an object they did not
       expect made them walk off into the heap. */
    if (self && version_id < version_id_0_13_0) {
        void **slot = (void **)((char *)self + 4);
        if (!nc_looks_like_object(*slot)) {
            void *fake = nc_store_stub_obj();
            if (fake) {
                *slot = fake;
                printf("store: GameStore@%p missing store, stub installed\n", self);
                fflush(stdout);
            }
        }
    }
    return self;
}

/* 0.15 replaced the single-store factory with one that fills a vector of
   unique_ptr<Store>.  Its first act is AndroidStore::createGooglePlayStore,
   which takes a virtual through the JNI-backed platform object and faults on a
   null there.  Hand back an empty vector: arg0 is the hidden structure-return
   pointer (the callee pops it, hence pop 4 in the table). */
static void *nc_no_stores(void *out, void *client, void *listener) {
    (void)client; (void)listener;
    *(void **)out = NULL;
    *((void **)out + 1) = NULL;
    *((void **)out + 2) = NULL;
    return out;
}

/* Social::ImageService is built on cpprestsdk, whose Android build calls
   crossplat::threadpool::shared_instance() the first time it is touched.  That
   function aborts unless the pool was constructed against a JVM ("The CppREST
   SDK must be initialized before first use on android"), and both it and the
   Xbox Live layer behind it only ever fetch profile images.  Leave the service
   empty so UserManager can finish constructing. */
static void *nc_noop_p3_self(void *self, void *a, void *b) {
    (void)a; (void)b;
    memset(self, 0, 16);
    return self;
}

/* crossplat::threadpool::shared_instance() lazily builds its singleton with
   crossplat::get_jvm_env(); with no JVM it logs "The CppREST SDK must be
   initialized before first use on android" and calls abort().  Build the pool
   ourselves instead (its threads are plain pthreads here, no JVM needed), so
   anything in the Social/HTTP layer that reaches for it gets a live object. */
static void *nc_pool_singleton;
static void *nc_pool_ctor;
static void *nc_threadpool_shared(void) {
    if (!nc_pool_singleton) {
        if (!nc_pool_ctor) {
            void *h = android_dlopen("libminecraftpe.so", ANDROID_RTLD_LAZY);
            if (h) nc_pool_ctor = android_dlsym(h, "_ZN9crossplat10threadpoolC2Ej");
        }
        nc_pool_singleton = calloc(1, 0x200);
        if (!nc_pool_ctor) {
            puts("hooks: threadpool ctor not found, returning empty singleton");
        } else {
            ((void (*)(void *, unsigned))nc_pool_ctor)(nc_pool_singleton, 1);
            printf("hooks: threadpool built locally at %p\n", nc_pool_singleton);
        }
    }
    return nc_pool_singleton;
}

static void nc_make_string_into(void *dst, const char *text);

/* xbox::services::java_interop::read_config_file() returns a std::string by
   value: arg0 is the hidden return slot, and the callee pops it (the body ends
   with `ret $4`).  Fill it with an empty JSON object. */
static void *nc_json_empty(void *ret) {
    nc_make_string_into(ret, "{}");
    return ret;
}

/* Nothing that talks to the (absent) Play store may run: all of these walk the
   store object and then a JNIEnv that does not exist.  They all return void, so
   a no-op with the matching pop count keeps the caller's stack intact. */
static void NC_POP1 nc_noop_p1(void *self) { (void)self; }
static void NC_POP2 nc_noop_p2(void *self, void *a) { (void)self; (void)a; }
static void nc_noop_p3(void *self, void *a, void *b) { (void)self; (void)a; (void)b; }

/* Leaving a world tears the LevelRenderer down before the play screen is gone,
   and the draw-setup strategy still asks it for the clear colour on the way out
   (0.13.2: LevelRenderer::setupClearColor read 0x1a80 of a null `this` right
   after "quit to title").  Hand back an opaque black colour instead of faulting;
   the frame is on its way off screen anyway. */
static void *nc_real_clear_color;
/* A private copy of the original body: nc_detour overwrites the entry with our
   jump, so the "real" address cannot be called any more (that recursed until
   the stack died).  The function is a handful of loads plus `ret $4` with no
   pc-relative reference, so a byte copy is a valid implementation. */
static void *nc_copy_clear_color;
static void __attribute__((naked)) nc_clear_color_guard(void) {
    __asm__ __volatile__(
        "mov 8(%%esp), %%eax\n\t"      /* this */
        "test %%eax, %%eax\n\t"
        "je 1f\n\t"
        "jmp *%0\n\t"                /* non-null: behave exactly as shipped */
        "1:\n\t"
        "mov 4(%%esp), %%ecx\n\t"      /* sret colour: black, alpha 1 */
        "movl $0x00000000, (%%ecx)\n\t"
        "movl $0x00000000, 4(%%ecx)\n\t"
        "movl $0x00000000, 8(%%ecx)\n\t"
        "movl $0x3f800000, 12(%%ecx)\n\t"
        "ret $4\n\t"
        : : "m"(nc_copy_clear_color));
}
/* Swallows any call up to eight arguments and returns nothing: cdecl callee
   never looks at what the caller pushed. */
static void nc_void_noop8(void *a, void *b, void *c, void *d, void *e, void *f,
                          void *g, void *h) {
    (void)a; (void)b; (void)c; (void)d; (void)e; (void)f; (void)g; (void)h;
}
/* ---- i18n -------------------------------------------------------------
   I18n::loadLanguages parses languages.json through the Android asset path and
   then I18n::getLocaleFor searches the list it built.  On a 0.14.3 build that
   combination is short-circuited too; the same is needed for every other
   version, otherwise the two ends of the pair disagree (an empty list is walked
   as if it were full, and the strings inside it are garbage) and the process
   dies inside Json/string cleanup.  Skipping the parse leaves the built-in
   string table in place, which is what the UI uses for English. */
typedef void *(*nc_string_ctor_t)(void *self, const char *text, const void *alloc);
static nc_string_ctor_t nc_string_ctor;
static char nc_empty_alloc[8];

static void nc_gnustl_init(void) {
    void *h;
    if (nc_string_ctor) return;
    h = android_dlopen("libgnustl_shared.so", ANDROID_RTLD_LAZY);
    if (h) nc_string_ctor = (nc_string_ctor_t)android_dlsym(h, "_ZNSsC1EPKcRKSaIcE");
    if (!nc_string_ctor) puts("hooks: gnustl string ctor not found");
}

/* Build a COW rep by hand for builds that carry no libgnustl at all (0.16
   statically links its string code, so even the constructors are absent).  The
   layout is the old libstdc++ one: [size][capacity][refcount][chars...] with the
   string object holding a pointer to the chars.  The refcount is parked high so
   the engine's dispose path only ever decs it and never hands our block to
   gnustl's operator delete (cross-heap free). */
static void nc_cow_string_into(void *dst, const char *text, size_t len) {
    char *rep = (char *)malloc(12 + len + 1);
    if (!rep) {
        *(char **)dst = (char *)"";
        return;
    }
    *(unsigned int *)rep = (unsigned int)len;
    *(unsigned int *)(rep + 4) = (unsigned int)len;
    *(int *)(rep + 8) = 0x3fffffff;
    if (len) memcpy(rep + 12, text, len);
    rep[12 + len] = '\0';
    *(char **)dst = rep + 12;
}

/* In-place: build a gnustl string in caller-provided storage. */
static void nc_make_string_into(void *dst, const char *text) {
    nc_gnustl_init();
    memset(dst, 0, 4);
    if (!nc_string_ctor) {
        /* A bare literal pointer is NOT a gnustl string: the engine's copy
           constructor reads the refcount at data-4 and increments it, i.e.
           writes into .rodata (the 0.16 eip=...69f write fault on "en_US"). */
        nc_cow_string_into(dst, text, strlen(text));
        return;
    }
    nc_string_ctor(dst, text, nc_empty_alloc);
}

/* Build the answer with gnustl's own constructor, on a fresh block every call.
   A shared static is not usable here: the engine copies the value out and then
   destroys the string it was handed, which unlinks the refcounted buffer - a
   second use of the same static would then write into freed memory.  The few
   leaked bytes are cheaper than that crash. */
static void *nc_make_string(const char *text) {
    void *obj = calloc(1, 8);
    if (!obj) return NULL;
    nc_make_string_into(obj, text);
    return obj;
}

/* leveldb only says *why* an open failed through Status::ToString(), and the
   engine turns that into a generic "can't be opened." dialog.  The body is
   reconstructed here instead of called (a replaced entry point cannot reach
   itself).  Status is one `const char* state_`: null means OK, otherwise
   [0..3] = message length, [4] = status code, [5..] = message. */
static void *nc_status_tostring(void *ret, const void *status) {
    const unsigned char *st = status ? *(const unsigned char *const *)status : NULL;
    char buf[640];
    if (!st) {
        strcpy(buf, "OK");
    } else {
        unsigned len = *(const unsigned *)st;
        int code = st[4];
        if (len > 560) len = 560;
        snprintf(buf, sizeof(buf), "code=%d %.*s", code, (int)len, (const char *)(st + 5));
        printf("db: leveldb status %s\n", buf);
        fflush(stdout);
    }
    nc_make_string_into(ret, buf);
    return ret;
}

/* ---- BackupProxyEnv forwards ------------------------------------------
   Every mutating Env entry point of a world's store goes through
   BackupProxyEnv, which mirrors the database into a backup copy.  That worker
   belongs to the Android/Play-services side and never runs here, so its
   "modifications paused" byte and its bookkeeping can only ever say no: a
   rename or delete would come back as an IOError with no text at all, leaving
   a freshly created world's database half written.  All five entry points are
   forwarded straight to the wrapped Env instead.

   Each of them ends in `ret $4`, so the forward cannot be an ordinary call:
   the callee drops the hidden return-value argument itself, and the compiler
   would then pop all four again.  The push/call/pop pair is spelled out by
   hand and only 12 of the 16 pushed bytes are released. */
static void *nc_call4(void *fn, void *a0, void *a1, void *a2, void *a3) {
    void *args[5];
    void *ret;
    args[0] = a0; args[1] = a1; args[2] = a2; args[3] = a3; args[4] = fn;
    /* The frame slot holding &args is read exactly once, before ESP moves; every
       push then indexes through the pointer, so nothing depends on where GCC put
       the locals. */
    __asm__ __volatile__(
        "movl  %1, %%edx\n\t"
        "pushl 12(%%edx)\n\t"
        "pushl  8(%%edx)\n\t"
        "pushl  4(%%edx)\n\t"
        "pushl  0(%%edx)\n\t"
        "call  *16(%%edx)\n\t"
        "addl  $12, %%esp"
        : "=a"(ret)
        : "r"(&args[0])
        : "edx", "memory");
    return ret;
}

/* Status is one `const char* state_`: null is OK, else [4] is the code. */
static int nc_status_code_of(const void *sret) {
    const unsigned char *st = sret ? *(const unsigned char *const *)sret : NULL;
    return st ? st[4] : 0;
}

/* BackupProxyEnv stores the wrapped Env at +8; the vtable slot is the same as
   on the proxy because it derives from EnvWrapper. */
static void *nc_env_forward(void *sret, void *self, void *name, void *pp,
                            unsigned slot, const char *label) {
    void *env = *(void **)((char *)self + 8);
    void *fn = env ? *(void **)((char *)(*(void **)env) + slot) : NULL;
    void *r;
    if (!fn) return NULL;
    r = nc_call4(fn, sret, env, name, pp);
    if (getenv("NINE_DBDBG")) {
        const char *path = name ? *(const char *const *)name : "?";
        printf("db: %s %s -> st=%d fn=%p\n", label, path ? path : "?",
               nc_status_code_of(sret), fn);
        fflush(stdout);
    }
    return r;
}

static void * NC_POP2 nc_bp_new_seq(void *sret, void *self, void *name, void *pp) {
    void *r = nc_env_forward(sret, self, name, pp, 0x08, "NewSequentialFile");
    if (getenv("NINE_DBDBG") && pp && *(void **)pp) {
        void *obj = *(void **)pp;
        printf("db:   seq obj=%p vt=%p read=%p\n", obj, *(void **)obj,
               ((void **)*(void **)obj)[2]);
        fflush(stdout);
    }
    return r;
}
static void * NC_POP2 nc_bp_new_rand(void *sret, void *self, void *name, void *pp) {
    return nc_env_forward(sret, self, name, pp, 0x0c, "NewRandomAccessFile");
}
static void * NC_POP2 nc_bp_new_write(void *sret, void *self, void *name, void *pp) {
    return nc_env_forward(sret, self, name, pp, 0x10, "NewWritableFile");
}
static void * NC_POP2 nc_bp_delete(void *sret, void *self, void *name) {
    return nc_env_forward(sret, self, name, NULL, 0x20, "DeleteFile");
}
static void * NC_POP2 nc_bp_rename(void *sret, void *self, void *from, void *to) {
    return nc_env_forward(sret, self, from, to, 0x30, "RenameFile");
}

/* ---- leveldb ReadFileToString ----------------------------------------
   The engine reads CURRENT and MANIFEST-* through this helper, which after a
   short read asks the FILE for "the EOF flag": it tests a bit at offset 0xC of
   the stream, the layout bionic uses (`_flags` there, `__SEOF = 0x20`).  The
   host's FILE puts a different flag word there, so hitting the end of a file
   looks like an I/O error and the message that comes out is whatever errno
   happened to hold - here a stale ENOENT naming CURRENT, which is how a brand
   new world's database "fails to open" a file it just wrote.

   The body is replaced with a plain read loop, so the whole file is returned
   and no flag word is consulted.  A Status is one pointer: null means OK, and
   the failing case is built with the engine's own constructor. */
static void *nc_ldb_status_ctor;
static void *nc_ldb_str_append;
static void *nc_ldb_str_clear;
static void *nc_ldb_so;

static void nc_ldb_init(void) {
    void *h;
    if (nc_ldb_status_ctor) return;
    h = nc_ldb_so;
    if (h) {
        nc_ldb_status_ctor = android_dlsym(h, "_ZN7leveldb6StatusC1ENS0_4CodeERKNS_5SliceES4_");
    }
    h = android_dlopen("libgnustl_shared.so", ANDROID_RTLD_LAZY);
    if (h) {
        nc_ldb_str_append = android_dlsym(h, "_ZNSs6appendEPKcj");
        nc_ldb_str_clear = android_dlsym(h, "_ZNSs5clearEv");
    }
    if (!nc_ldb_status_ctor || !nc_ldb_str_append)
        puts("db: ReadFileToString shim incomplete");
}

static void nc_ldb_status_io(void *sret, const char *path) {
    struct { const char *p; unsigned n; } msg;
    *(void **)sret = NULL;
    if (!nc_ldb_status_ctor || !path) return;
    msg.p = path;
    msg.n = (unsigned)strlen(path);
    ((void (*)(void *, int, const void *, const void *))nc_ldb_status_ctor)(sret, 5, &msg, &msg);
}

static void * NC_POP2 nc_read_file_to_string(void *sret, void *env, void *fname, void *data) {
    const char *path = fname ? *(const char *const *)fname : NULL;
    (void)env;
    nc_ldb_init();
    *(void **)sret = NULL;
    if (data && nc_ldb_str_clear) ((void (*)(void *))nc_ldb_str_clear)(data);
    if (!path) { nc_ldb_status_io(sret, ""); return sret; }
    {
        FILE *f = fopen(path, "rb");
        char buf[8192];
        size_t n;
        if (!f) { printf("db: ReadFileToString cannot open %s\n", path); nc_ldb_status_io(sret, path); return sret; }
        while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
            if (nc_ldb_str_append) ((void (*)(void *, const char *, unsigned))nc_ldb_str_append)(data, buf, (unsigned)n);
        }
        fclose(f);
        if (getenv("NINE_DBDBG")) {
            printf("db: ReadFileToString %s ok\n", path);
            fflush(stdout);
        }
    }
    return sret;
}

static void * NC_POP2 nc_ldb_seq_read(void *sret, void *self, void *np, void *result, void *scratch) {
    FILE *f = self ? *(FILE **)((char *)self + 8) : NULL;
    size_t want = (size_t)np;
    size_t got = 0;
    *(void **)sret = NULL;
    if (getenv("NINE_DBDBG")) {
        static int shown;
        if (shown < 6) {
            shown++;
            printf("db: seqread self=%p f=%p want=%u scratch=%p\n", self, (void *)f,
                   (unsigned)want, scratch);
            fflush(stdout);
        }
    }
    if (f && want) got = fread(scratch, 1, want, f);
    if (result) {
        *(char **)result = (char *)scratch;
        *((unsigned *)((char *)result + 4)) = (unsigned)got;
    }
    return sret;
}

static void * NC_POP2 nc_storage_state_message(void *sret, void *state) {
    char buf[64];
    snprintf(buf, sizeof(buf), "storage state %d", (int)(intptr_t)state);
    printf("db: %s\n", buf);
    fflush(stdout);
    nc_make_string_into(sret, buf);
    return sret;
}

static void * NC_POP2 nc_ext_identity(void *sret, void *cert) {
    /* ExtendedCertificate::getIdentity() reads the "identity" member out of the
       certificate's extra-data JSON and hands it to mce::UUID::fromString().
       The certificate here is the never-populated self-signed one (the sign-in
       path is stubbed out), so getExtraData() dereferences a null value and
       faults the moment the level-creation progress handler asks for the
       local player's identity.  Hand back a fixed UUID instead: it is only used
       as the entity/player key for this save. */
    static const unsigned char id[16] = {
        0xb5, 0xc9, 0xe2, 0xa1, 0x3f, 0x4d, 0x4e, 0x6a,
        0x9b, 0x7c, 0x1d, 0x2e, 0x3f, 0x4a, 0x5b, 0x6c
    };
    (void)cert;
    memcpy(sret, id, sizeof(id));
    return sret;
}

/* Diagnostic probes for the 0.16 texture chain (NINE_TEXDBG). */
static void *nc_tex_handle;
static void *(*nc_texdata_ctor)(void *);

/* 0.16 keeps its asset tree in a layout the resource-pack manager cannot see
   from a Windows directory, so every pack lookup comes back empty and the font
   atlas stays unloaded (Font::init then walks a null pixel buffer).  Replace
   the single per-location loader with one that reads the pack tree directly and
   hands the bytes to the library's own decoder. */
static void nc_resource_load_texture(void *ret, void *loc) {
    if (!nc_texdata_ctor && nc_tex_handle) {
        nc_texdata_ctor = android_dlsym(nc_tex_handle, "_ZN11TextureDataC1Ev");
    }
    if (nc_texdata_ctor) nc_texdata_ctor(ret);
    if (loc) {
        AppPlatform_linux$loadImageFromFile(ret, loc);
    }
}

/* 0.16 also fetches non-texture resources (UI json, materials, lists) through
   Resource::load(ResourceLocation const&, std::string&); same broken pack
   lookup, so feed it from the same resolver. */
extern int nc_resource_read_text(void *out_string, const char *name);

static int nc_location_name(void *loc, char *buf, int cap) {
    int off;
    for (off = 0; off <= 8; off += 4) {
        char *s = *(char **)((char *)loc + off);
        int len;
        if (!s) continue;
        len = *(int *)(s - 0xc);
        if (len < 0 || len > cap - 1) continue;
        if (len > 0 && (s[0] < 0x20 || s[0] > 0x7e)) continue;
        memcpy(buf, s, (size_t)len);
        buf[len] = '\0';
        return 1;
    }
    return 0;
}

static int nc_resource_load(void *loc, void *out_string) {
    char name[512];
    int ok;
    if (!nc_location_name(loc, name, (int)sizeof(name))) {
        if (getenv("NINE_ASSETDBG")) { printf("res: (no name) loc=%p\n", loc); fflush(stdout); }
        nc_resource_read_text(out_string, "");
        return 0;
    }
    if (getenv("NINE_ASSETDBG")) { printf("res: ask [%s]\n", name); fflush(stdout); }
    ok = nc_resource_read_text(out_string, name);
    return ok;
}

static void nc_print_gnu_string(void *loc) {    char *s = loc ? *(char **)loc : NULL;
    int len = 0;
    if (!s) { printf("(null)"); return; }
    len = *(int *)(s - 0xc);
    if (len < 0 || len > 200) len = (int)strlen(s);
    printf("\"%.*s\"", len, s);
}

static void *nc_tex_load_probe(void *self, void *loc, int flag) {
    printf("  tex: ");
    nc_print_gnu_string(loc);
    printf("  self=%p flag=%d\n", self, flag);
    fflush(stdout);
    return NULL;
}

static void nc_ui_probe_raw(const char *tag, void *a1) {
    unsigned *w = (unsigned *)a1;
    printf("  ui%s: %p words=%08x %08x %08x %08x\n", tag, a1,
           w ? w[0] : 0, w ? w[1] : 0, w ? w[2] : 0, w ? w[3] : 0);
    for (int off = 0; off <= 12; off += 4) {
        char *s = *(char **)((char *)a1 + off);
        if (!s) continue;
        printf("    +%d %p len=%d [%.40s]\n", off, s, *(int *)(s - 0xc), s);
    }
    fflush(stdout);
}

static void *nc_ui_probe(void *a1) {
    nc_ui_probe_raw("", a1);
    return 0;
}

static void *nc_ui_defs_probe(void *a1) {
    nc_ui_probe_raw("/defs", a1);
    return 0;
}

static void *nc_packmgr_ctor_probe(void *path) {
    const unsigned *w = (const unsigned *)path;
    printf("  packroot: %p words=%08x %08x %08x %08x [",
           path, w ? w[0] : 0, w ? w[1] : 0, w ? w[2] : 0, w ? w[3] : 0);
    nc_print_gnu_string(path);
    printf("]\n");
    fflush(stdout);
    return path;
}

void *nc_aa_get_asset_manager(void);

static void nc_leveldb_backup_guards(void *handle) {    nc_ldb_so = handle;
    nc_hook(handle, "_ZN21AppPlatform_android2315getAssetManagerEv",
            (void *)nc_aa_get_asset_manager, 0);
    nc_hook(handle, "_Z20_storageStateMessage17LevelStorageState",
            (void *)nc_storage_state_message, 2);
    if (getenv("NINE_DBDBG")) {
        printf("db: base probe bp_seq=%p env=%p\n",
               android_dlsym(handle, "_ZN14BackupProxyEnv17NewSequentialFileERKSsPPN7leveldb14SequentialFileE"),
               android_dlsym(handle, "_ZNK7leveldb6Status8ToStringEv"));
        fflush(stdout);
    }
    nc_hook(handle, "_ZN14BackupProxyEnv17NewSequentialFileERKSsPPN7leveldb14SequentialFileE",
            (void *)nc_bp_new_seq, 4);
    nc_hook(handle, "_ZN14BackupProxyEnv19NewRandomAccessFileERKSsPPN7leveldb16RandomAccessFileE",
            (void *)nc_bp_new_rand, 4);
    nc_hook(handle, "_ZN14BackupProxyEnv15NewWritableFileERKSsPPN7leveldb12WritableFileE",
            (void *)nc_bp_new_write, 4);
    nc_hook(handle, "_ZN14BackupProxyEnv10DeleteFileERKSs", (void *)nc_bp_delete, 3);
    nc_hook(handle, "_ZN14BackupProxyEnv10RenameFileERKSsS1_", (void *)nc_bp_rename, 4);
}

static void * NC_POP1 nc_i18n_get_locale(void *region) {
    (void)region;
    return nc_make_string("en_US");
}

/* 0.16 hands the result back through the hidden return slot (argc = 1 is that
   slot), so the string has to be built in place rather than returned in eax. */
/* Neutral replacements used while bringing a version up.  Both spellings keep
   the caller's stack balanced: the engine passes `this` (and one bool) in the
   argument block. */
static void NC_POP1 nc_noop_pop1(void *a) { (void)a; }
static void NC_POP2 nc_noop_pop2(void *a, unsigned b) { (void)a; (void)b; }

static void NC_POP1 nc_probe_load(void *self) {
    printf("opt: load entered self=%p\n", self); fflush(stdout);
}
static void NC_POP2 nc_probe_def(void *self, unsigned b) {
    printf("opt: def entered self=%p b=%u\n", self, b); fflush(stdout);
}

static void NC_POP2 nc_i18n_get_locale_into(void *ret, void *arg) {    (void)arg;
    nc_make_string_into(ret, "en_US");
}

/* Font::init() asks for the current language and feeds the returned word into
   getFullLanguageCode; answering here keeps the engine's own global language
   object - never populated in this port - out of the picture. */
const char *nc_lang_code(void);

static void NC_POP2 nc_i18n_get_current_language(void *ret) {
    /* Below 0.15 the engine only builds a glyph atlas for the language it
       booted with, so answering anything but en_US there breaks the font
       (and the menus) - those builds keep the constant. */
    nc_make_string_into(ret, version_id >= version_id_0_15_0 ? nc_lang_code() : "en_US");
}

static void nc_i18n_load_languages(void) {
    static int once = 0;
    if (!once) { once = 1; puts("hooks: I18n::loadLanguages skipped"); }
}

/* With the parse skipped the engine still asks the current Localization for its
   codes; the object handed back is a zeroed fallback, so every getter returns a
   string whose internal pointer is null and the first copy dies inside gnustl.
   Hand out real gnustl strings instead. */
/* Both of these return std::string *by value*, so the caller passes a hidden
   return-value pointer ahead of `this`: build the result into it with gnustl's
   own constructor and pop both arguments. */
static void NC_POP2 nc_locale_language_code(void *ret, void *self) {
    (void)self;
    nc_make_string_into(ret, "en");
}

static void NC_POP2 nc_locale_full_code(void *ret, void *self) {
    (void)self;
    nc_make_string_into(ret, "en_US");
}

static char NC_POP1 nc_locale_separator(void *self) { (void)self; return ','; }

/* Localization::_getSimple walks a std::map<..> of translated keys.  On the
   0.12 - 0.14.1 libraries the table is not in the state the engine expects
   (the map header holds junk), and the very first lookup dies inside the rb
   tree walk.  Returning the key itself keeps the UI in English instead of
   faulting; behaviour is otherwise unchanged. */
static void nc_localization_simple(char *ret, void *self, void *key) {
    extern char *android_string_to_str(void *);
    const char *s = key ? android_string_to_str(key) : NULL;
    (void)self;
    nc_make_string_into(ret, s ? s : "");
}

/* 0.16 reaches the same broken map walk through _getSimple directly (the
   translate call is not the only caller), so answer the key there too. */
static void NC_POP2 nc_localization_simple2(char *ret, void *key) {
    extern char *android_string_to_str(void *);
    const char *s = key ? android_string_to_str(key) : NULL;
    nc_make_string_into(ret, s ? s : "");
}

/* Localization::get(key, out, substitutions) - the public translate call, and
   the one the UI actually uses.  It inlines the map walk (_getSimple's body is
   folded into it), so detouring _getSimple alone never took effect: the engine
   kept walking its broken table and asked for a length_error string.

   0.14.3 ships a built-in English table that survives that, but 0.12 - 0.13.2
   build their table from assets/lang/<code>-pocket.lang and that load leaves
   nodes the engine then walks off the end of (fault at so+0x35918b).  So the
   text comes from the .lang file directly: parse it once into a flat table and
   answer get() from there, expanding the two placeholder styles the files use -
   printf style (%s, %d, %1$s) from the substitution vector, and %dotted.key
   references into the same table. */
#define NC_LANG_BUCKETS 4096

typedef struct {
    char code[16];
    char *buf;          /* key\0value\0key\0value\0... */
    unsigned used, cap;
    int *bucket;        /* index into `ents`, -1 terminated chains */
    int *ents;          /* node: next, key_off, val_off */
    int nents, capents;
    int loaded, failed;
} nc_lang_tab_t;

/* One table per language.  The engine builds the language picker out of one
   Localization object per language and asks each of them for "language.name";
   answering every one of those from a single en_US table is what made the whole
   list read "English (US)". */
#define NC_LANG_MAX 32
static nc_lang_tab_t g_lang_tabs[NC_LANG_MAX];
static nc_lang_tab_t *g_langp = &g_lang_tabs[0];
#define g_lang (*g_langp)

static unsigned nc_lang_hash(const char *s) {
    unsigned h = 2166136261u;
    while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; }
    return h;
}

static int nc_lang_push(const char *s, unsigned len) {
    if (g_lang.used + len + 1 > g_lang.cap) {
        unsigned cap = g_lang.cap ? g_lang.cap * 2 : 262144;
        while (cap < g_lang.used + len + 1) cap *= 2;
        char *nb = (char *)realloc(g_lang.buf, cap);
        if (!nb) return -1;
        g_lang.buf = nb;
        g_lang.cap = cap;
    }
    int off = (int)g_lang.used;
    memcpy(g_lang.buf + off, s, len);
    g_lang.buf[off + len] = '\0';
    g_lang.used += len + 1;
    return off;
}

static void nc_lang_add(const char *key, unsigned klen, const char *val, unsigned vlen) {
    if (g_lang.nents >= g_lang.capents) {
        int cap = g_lang.capents ? g_lang.capents * 2 : 4096;
        int *ne = (int *)realloc(g_lang.ents, (size_t)cap * 3 * sizeof(int));
        if (!ne) return;
        g_lang.ents = ne;
        g_lang.capents = cap;
    }
    int ko = nc_lang_push(key, klen);
    int vo = nc_lang_push(val, vlen);
    if (ko < 0 || vo < 0) return;
    unsigned h = nc_lang_hash(g_lang.buf + ko) & (NC_LANG_BUCKETS - 1);
    int id = g_lang.nents++;
    g_lang.ents[id * 3 + 0] = g_lang.bucket[h];
    g_lang.ents[id * 3 + 1] = ko;
    g_lang.ents[id * 3 + 2] = vo;
    g_lang.bucket[h] = id;
}

static const char *nc_lang_find_in(nc_lang_tab_t *t, const char *key) {
    unsigned h;
    int id;
    if (!t || !t->loaded || !t->bucket || !key) return NULL;
    h = nc_lang_hash(key) & (NC_LANG_BUCKETS - 1);
    for (id = t->bucket[h]; id >= 0; id = t->ents[id * 3 + 0]) {
        if (!strcmp(t->buf + t->ents[id * 3 + 1], key))
            return t->buf + t->ents[id * 3 + 2];
    }
    return NULL;
}

static const char *nc_lang_find(const char *key) {
    const char *v = nc_lang_find_in(g_langp, key);
    /* A language file taken from another build can be missing keys this build
       asks for; the boot language is always the complete one, so fall back to
       it rather than printing the raw key. */
    if (!v && g_langp != &g_lang_tabs[0]) v = nc_lang_find_in(&g_lang_tabs[0], key);
    return v;
}

/* Same lookup in an explicitly chosen table (the language picker asks a dozen
   locale objects at once, so the caller must not have to flip the global
   "active" table around those calls). */
static const char *nc_lang_find_t(nc_lang_tab_t *t, const char *key) {
    const char *v = nc_lang_find_in(t, key);
    if (!v && t != &g_lang_tabs[0]) v = nc_lang_find_in(&g_lang_tabs[0], key);
    return v;
}

extern struct { char *home_path; char *game_path; } game_parameters;

static void nc_lang_load(void) {
    static const char *patterns[] = {
        /* 0.14.x ships them under assets/loc, 0.12 - 0.13 under assets/lang */
        "/assets/loc/%s-pocket.lang",
        "/assets/loc/%s.lang",
        "/assets/lang/%s-pocket.lang",
        "/assets/lang/%s.lang",
        /* 0.16 moved the translations into the vanilla resource pack */
        "/assets/resourcepacks/vanilla/client/texts/%s.lang",
        NULL
    };
    char path[1024];
    FILE *f = NULL;
    long size;
    char *data;
    const char *code = g_lang.code[0] ? g_lang.code : "en_US";
    if (g_lang.loaded || g_lang.failed) return;
    if (!g_lang.code[0]) snprintf(g_lang.code, sizeof(g_lang.code), "%s", code);
    g_lang.loaded = 1;
    g_lang.bucket = (int *)malloc(NC_LANG_BUCKETS * sizeof(int));
    if (!g_lang.bucket) return;
    for (int i = 0; i < NC_LANG_BUCKETS; i++) g_lang.bucket[i] = -1;
    for (int i = 0; patterns[i] && !f; i++) {
        char rel[512];
        if (!game_parameters.game_path) break;
        snprintf(rel, sizeof(rel), patterns[i], g_lang.code);
        snprintf(path, sizeof(path), "%s%s", game_parameters.game_path, rel);
        f = fopen(path, "rb");
    }
    if (!f) {
        g_lang.failed = 1;
        return;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0) { fclose(f); g_lang.failed = 1; return; }
    data = (char *)malloc((size_t)size + 1);
    if (!data) { fclose(f); g_lang.failed = 1; return; }
    if (fread(data, 1, (size_t)size, f) != (size_t)size) {
        fclose(f); free(data); g_lang.failed = 1; return;
    }
    fclose(f);
    data[size] = '\0';
    {
        char *p = data, *end = data + size;
        while (p < end) {
            char *nl = memchr(p, '\n', (size_t)(end - p));
            char *line_end = nl ? nl : end;
            if (p[0] != '#' && p[0] != '\r' && p[0] != '\n') {
                char *eq = memchr(p, '=', (size_t)(line_end - p));
                if (eq) {
                    char *ke = eq;
                    char *ve = line_end;
                    char *hash;
                    /* Trailing spaces belong to the value, a stray CR does not */
                    if (ve > eq && ve[-1] == '\r') ve--;
                    /* The 0.16 asset files append the key again as a tab-led
                       "#key" comment; it is not part of the text. */
                    for (hash = eq + 1; hash + 1 < ve; hash++) {
                        if (*hash == '\t' && hash[1] == '#') { ve = hash; break; }
                    }
                    while (ve > eq + 1 && (ve[-1] == ' ' || ve[-1] == '\t')) ve--;
                    while (ke > p && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
                    nc_lang_add(p, (unsigned)(ke - p), eq + 1, (unsigned)(ve - eq - 1));
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    free(data);
    printf("lang: %d entries from %s\n", g_lang.nents, path);
    fflush(stdout);
}

/* gnustl is copy-on-write: the string object holds a pointer to the character
   data, so one dereference reaches the text. */
static const char *nc_gnu_str(const void *s) {
    const char *p;
    if (!s) return "";
    p = *(const char *const *)s;
    return p ? p : "";
}

/* Reading a substitution string through the engine's std::string is the single
   most crash-prone spot in the whole localisation shim: the vector header and
   the element objects come from a different libstdc++ (gnustl COW vs the newer
   SSO builds), so the first word of an element is not always a valid pointer.
   Every read below is validated first and every copy is length-bounded. */
static int nc_mem_readable(const void *p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    const unsigned char *q = (const unsigned char *)p;
    const unsigned char *end = q + n;
    while (q < end) {
        uintptr_t region_end;
        if (!q) return 0;
        if (VirtualQuery((void *)q, &mbi, sizeof(mbi)) != sizeof(mbi)) return 0;
        if (mbi.State != MEM_COMMIT) return 0;
        if (!(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY |
                             PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                             PAGE_EXECUTE_WRITECOPY))) return 0;
        region_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (region_end <= (uintptr_t)q) return 0;
        q = (const unsigned char *)region_end;
    }
    return 1;
}

/* True while the bytes up to the first NUL all look like text.  The element of
   the substitution vector is either a COW pointer or an inline (SSO) string;
   when neither layout matches, the fallback used to hand raw object bytes to
   the label and the screen printed things like "em16fe5fe16b" instead of the
   page number. */
static int nc_text_like(const char *p) {
    int i;
    if (!p || !nc_mem_readable(p, 1)) return 0;
    for (i = 0; i < 63; i++) {
        unsigned char c;
        if (!nc_mem_readable(p + i, 1)) return 0;
        c = (unsigned char)p[i];
        if (c == 0) return i > 0;
        if (c < 0x20 && c != '\t') return 0;
    }
    return 1;
}

/* The text of one substitution, or "" when the element is not something we can
   safely dereference. */
static const char *nc_sub_text(const void *item) {
    const char *p;
    if (!nc_mem_readable(item, sizeof(void *))) return "";
    p = *(const char *const *)item;
    if (p && nc_text_like(p)) return p;
    /* SSO layout: the characters live inside the element object itself. */
    if (nc_text_like((const char *)item)) return (const char *)item;
    return "";
}

static void nc_lang_copy(char *out, int *po, int cap, const char *v, int maxlen) {
    int o = *po;
    int n = 0;
    while (o < cap - 1 && n < maxlen) {
        if (!nc_mem_readable(v, 1)) break;
        if (!*v) break;
        out[o++] = *v++;
        n++;
    }
    out[o] = '\0';
    *po = o;
}

/* Point the active table at `code`, loading it on first use.  Anything we have
   not got a file for keeps the table it had, so an unknown locale still shows
   readable text instead of blank rows. */
static void nc_lang_select_ex(const char *code, int force) {
    nc_lang_tab_t *prev = g_langp;
    nc_lang_tab_t *free_slot = NULL;
    int i;
    if (!code || !code[0]) return;
    /* 0.12 - 0.13 only build their glyph atlas for the language they booted
       with.  Handing them a different table mid-run draws every CJK character
       out of the wrong atlas (the "garbled pause menu" report), so there the
       single booted table stays authoritative - except for the language picker
       itself, whose row names are the one thing that has to be read from each
       language's own table, or every row reads "English (US)". */
    if (version_id < version_id_0_14_0 && !force) return;
    if (!force && g_lang.code[0] && !strcmp(g_lang.code, code)) return;
    for (i = 0; i < NC_LANG_MAX; i++) {
        if (g_lang_tabs[i].code[0] && !strcmp(g_lang_tabs[i].code, code)) {
            g_langp = &g_lang_tabs[i];
            return;
        }
    }
    /* Slot 0 is the fallback table: it is never handed out again, otherwise a
       language we have no file for would leave every string untranslated. */
    for (i = 1; i < NC_LANG_MAX; i++) {
        if (!g_lang_tabs[i].code[0]) { free_slot = &g_lang_tabs[i]; break; }
    }
    if (!free_slot) return;
    g_langp = free_slot;
    g_langp->loaded = 0;
    g_langp->failed = 0;
    snprintf(g_lang.code, sizeof(g_lang.code), "%s", code);
    nc_lang_load();
    if (g_lang.failed || g_lang.nents <= 0) {
        /* No file for this language: go back to the table that was active. */
        g_lang.code[0] = '\0';
        g_langp = (prev && prev->loaded && prev->nents > 0) ? prev : &g_lang_tabs[0];
    }
}

static void nc_lang_select(const char *code) {
    nc_lang_select_ex(code, 0);
}

/* Find (or load) the table for `code` and hand it back without disturbing the
   globally active table.  The language picker asks one locale object per row in
   the same frame, so whoever flips the global table has to put it back before
   returning or every other label on the screen loses its translation. */
static nc_lang_tab_t *nc_lang_slot(const char *code) {
    nc_lang_tab_t *keep = g_langp;
    nc_lang_tab_t *slot = NULL;
    int i;
    if (!code || !code[0]) return &g_lang_tabs[0];
    for (i = 0; i < NC_LANG_MAX; i++)
        if (g_lang_tabs[i].code[0] && !strcmp(g_lang_tabs[i].code, code))
            return &g_lang_tabs[i];
    for (i = 1; i < NC_LANG_MAX; i++)
        if (!g_lang_tabs[i].code[0]) { slot = &g_lang_tabs[i]; break; }
    if (!slot) return &g_lang_tabs[0];
    g_langp = slot;
    slot->loaded = 0;
    slot->failed = 0;
    snprintf(g_lang.code, sizeof(g_lang.code), "%s", code);
    nc_lang_load();
    if (slot->failed || slot->nents <= 0) {
        slot->code[0] = '\0';
        slot = &g_lang_tabs[0];
    }
    g_langp = keep;
    return slot;
}

/* Which table is live right now, and how a caller that has no Localization
   object (the I18n facade) tells us which one to read. */
const char *nc_lang_code(void) {
    return g_lang.code[0] ? g_lang.code : "en_US";
}

void nc_lang_set_code(const char *code) {
    if (code && code[0]) nc_lang_select(code);
}

/* Which language does this Localization object belong to?  The engine keeps the
   full code in a std::string member; the exact offset differs between builds, so
   scan the first words for something that reads like "xx_YY". */
static const char *nc_obj_code(const void *self) {
    static char code[8];
    const void *const *w = (const void *const *)self;
    int i;
    if (!self || !nc_mem_readable(self, 16 * sizeof(void *))) return NULL;
    for (i = 0; i < 16; i++) {
        const char *p = (const char *)w[i];
        if (!p || !nc_mem_readable(p, 6)) continue;
        if (p[0] >= 'a' && p[0] <= 'z' && p[1] >= 'a' && p[1] <= 'z' &&
            p[2] == '_' && p[3] >= 'A' && p[3] <= 'Z' && p[4] >= 'A' && p[4] <= 'Z' &&
            (p[5] == '\0' || p[5] == '-' || p[5] == '.')) {
            memcpy(code, p, 5);
            code[5] = '\0';
            return code;
        }
    }
    return NULL;
}

static int nc_lang_is_ident(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.';
}

/* Expand `fmt` into `out`.  `subs` is a std::vector<std::string>. */
static void nc_lang_expand_t(const char *fmt, const void *subs, char *out, int cap, int depth,
                             nc_lang_tab_t *tab) {
    int o = 0;
    int next_sub = 0;
    const unsigned *vec = (const unsigned *)subs;
    unsigned nsubs = 0;
    const void *const *items = NULL;
    if (vec && nc_mem_readable(vec, 12) && vec[0] && vec[1] >= vec[0]) {
        unsigned bytes = vec[1] - vec[0];
        nsubs = bytes / 4u;
        if (nsubs > 32u) nsubs = 32u;            /* format strings never take more */
        if (nc_mem_readable((const void *)(uintptr_t)vec[0], nsubs * 4u))
            items = (const void *const *)(uintptr_t)vec[0];
        else
            nsubs = 0;
    }
    while (nc_mem_readable(fmt, 1) && *fmt && o < cap - 1) {
        if (*fmt != '%') { out[o++] = *fmt++; continue; }
        if (fmt[1] == '%') { out[o++] = '%'; fmt += 2; continue; }
        {
            int idx = 0, digits = 0, k = 1;
            while (fmt[k] >= '0' && fmt[k] <= '9') { idx = idx * 10 + (fmt[k] - '0'); k++; digits++; }
            if (digits && fmt[k] == '$') {
                k++;
            } else {
                k = 1;
                idx = 0;
                digits = 0;
            }
            if (fmt[k] == 's' || fmt[k] == 'd' || fmt[k] == 'i' || fmt[k] == 'f' ||
                fmt[k] == 'u' || fmt[k] == 'x' || fmt[k] == 'X') {
                int which = (digits && fmt[k - 1] == '$') ? idx - 1 : next_sub++;
                if (which < 0) which = 0;
                if (items && (unsigned)which < nsubs) {
                    const char *v = nc_sub_text(items[which]);
                    nc_lang_copy(out, &o, cap, v, 4096);
                }
                fmt += k + 1;
                continue;
            }
            if (nc_lang_is_ident(fmt[1]) && depth < 8) {
                char key[256];
                int n = 0;
                const char *q = fmt + 1;
                while (*q && nc_lang_is_ident((unsigned char)*q) && n < (int)sizeof(key) - 1)
                    key[n++] = *q++;
                key[n] = '\0';
                {
                    const char *v = nc_lang_find_t(tab, key);
                    if (v) {
                        nc_lang_expand_t(v, subs, out + o, cap - o, depth + 1, tab);
                        o = (int)strlen(out);
                    }
                }
                fmt = q;
                continue;
            }
        }
        out[o++] = *fmt++;
    }
    out[o] = '\0';
}

static void nc_localization_get_ref(void *self, void *key, void *out, void *subs) {
    extern char *android_string_to_str(void *);
    extern int android_string_real_enabled;
    extern void (*android_string_real_assign)(void *self, const char *s, unsigned n);
    extern void android_string_gnu_assign(void *__this, char *__s);
    static char buf[8192];
    const char *fmt;
    const char *hit;
    nc_lang_tab_t *tab;
    fmt = key ? nc_sub_text(key) : "";
    if (version_id < version_id_0_14_0) {
        /* 0.12 - 0.13 only build the glyph atlas of the language they booted
           with, so a string from another table looks garbled on screen.  The
           picker's own row names are the one exception: each row must read its
           own language, which we can do without switching the live table. */
        nc_lang_select(nc_obj_code(self));
        nc_lang_load();
        tab = g_langp;
        if (fmt && (strstr(fmt, "language.name") || strstr(fmt, "language.region")))
            tab = nc_lang_slot(nc_obj_code(self));
    } else {
        nc_lang_select(nc_obj_code(self));
        nc_lang_load();
        tab = g_langp;
        if (fmt && (strstr(fmt, "language.name") || strstr(fmt, "language.region")))
            tab = nc_lang_slot(nc_obj_code(self));
    }
    fmt = key ? nc_sub_text(key) : "";
    hit = nc_lang_find_t(tab, fmt);
    buf[0] = '\0';
    if (hit) {
        nc_lang_expand_t(hit, subs, buf, (int)sizeof(buf), 0, tab);
    } else {
        /* Unknown key: leave the reference form intact so a missing translation
           still reads as text rather than blank. */
        nc_lang_expand_t(fmt, subs, buf, (int)sizeof(buf), 0, tab);
    }
    if (!buf[0] && fmt[0]) {
        snprintf(buf, sizeof(buf), "%s", fmt);
    }
    if (getenv("NINE_LOCDBG")) {
        printf("loc: [%s] hit=%d -> [%s] real=%d self=%p code=%s tab=%s\n", fmt, hit != NULL, buf,
               android_string_real_enabled, self, nc_obj_code(self) ? nc_obj_code(self) : "?",
               tab->code[0] ? tab->code : "en_US");
        fflush(stdout);
    }
    if (android_string_real_enabled && android_string_real_assign) {
        android_string_real_assign(out, buf, (unsigned)strlen(buf));
    } else {
        android_string_gnu_assign(out, buf);
    }
    (void)android_string_to_str;
}

/* 0.16 returns bool from a three argument get(key, out, subs); the older
   libraries take a fourth (hidden return) slot, so the shim needs its own
   arity - feeding four through a three argument frame walks the stack. */
static int NC_POP2 nc_localization_get_ref3(void *key, void *out, void *subs) {
    nc_localization_get_ref(NULL, key, out, subs);
    return 1;
}

/* Localization::_getSimple(key) - the plain lookup.  0.14.3 folds its body into
   get(), but 0.12 - 0.15 keep it as its own exported entry point and the menus
   call it directly, so hooking only get() left those builds walking their own
   (broken) table and printing raw keys like "menu.play".  (sret, this, key),
   the sret pointer is popped by the callee. */
static void nc_localization_simple3(char *ret, void *self, void *key) {
    static char buf[4096];
    extern int android_string_real_enabled;
    extern void (*android_string_real_assign)(void *self, const char *s, unsigned n);
    extern void android_string_gnu_assign(void *__this, char *__s);
    const char *k = key ? nc_sub_text(key) : "";
    const char *hit;
    {
        static int dbg = -1;
        if (dbg < 0) dbg = getenv("NINE_LOCDBG") ? 1 : 0;
        if (dbg) {
            const char *c = nc_obj_code(self);
            printf("loc3: key=[%s] obj=%p code=%s code_now=%s self0=%p\n", k ? k : "(null)",
                   self, c ? c : "?", nc_lang_code(), self ? *(void **)self : NULL);
            fflush(stdout);
        }
    }
    nc_lang_select(nc_obj_code(self));
    nc_lang_load();
    {
        nc_lang_tab_t *tab = (k && strstr(k, "language.name"))
                                 ? nc_lang_slot(nc_obj_code(self)) : g_langp;
        hit = k && k[0] ? nc_lang_find_t(tab, k) : NULL;
    }
    snprintf(buf, sizeof(buf), "%s", hit ? hit : (k ? k : ""));
    if (android_string_real_enabled && android_string_real_assign)
        android_string_real_assign(ret, buf, (unsigned)strlen(buf));
    else
        android_string_gnu_assign(ret, buf);
}

static void *nc_i18n_get_subs(char *ret, void *key, void *subs) {
    static char buf[8192];
    const char *fmt = key ? nc_sub_text(key) : "";
    const char *hit;
    nc_lang_load();
    hit = fmt && fmt[0] ? nc_lang_find(fmt) : NULL;
    buf[0] = '\0';
    nc_lang_expand_t(hit ? hit : fmt, subs, buf, (int)sizeof(buf), 0, g_langp);
    if (!buf[0]) snprintf(buf, sizeof(buf), "%s", fmt ? fmt : "");
    nc_make_string_into(ret, buf);
    if (getenv("NINE_I18NDBG")) {
        printf("i18n: [%s] hit=%d -> [%s]\n", fmt ? fmt : "", hit != NULL, buf);
        fflush(stdout);
    }
    return ret;
}

static void *nc_i18n_get(char *ret, void *key) {
    return nc_i18n_get_subs(ret, key, NULL);
}

/* 0.15 returns pair<bool, std::string> from the same entry point: the "found"
   flag sits at +0 and the text at +4.  Writing a bare std::string there (the
   layout 0.12 - 0.14.1 use) left the 0.15 world list drawing raw keys such as
   "selectWorld.create" while every other label translated fine. */
static void *nc_localization_simple_pair(void *ret, void *self, void *key) {
    static char buf[4096];
    extern int android_string_real_enabled;
    extern void (*android_string_real_assign)(void *self, const char *s, unsigned n);
    extern void android_string_gnu_assign(void *__this, char *__s);
    const char *k = key ? nc_sub_text(key) : "";
    const char *hit;
    char *text = (char *)ret + 4;
    nc_lang_select(nc_obj_code(self));
    nc_lang_load();
    {
        nc_lang_tab_t *tab = (k && strstr(k, "language.name"))
                                 ? nc_lang_slot(nc_obj_code(self)) : g_langp;
        hit = k && k[0] ? nc_lang_find_t(tab, k) : NULL;
    }
    snprintf(buf, sizeof(buf), "%s", hit ? hit : (k ? k : ""));
    *(unsigned char *)ret = hit ? 1 : 0;
    if (android_string_real_enabled && android_string_real_assign)
        android_string_real_assign(text, buf, (unsigned)strlen(buf));
    else
        android_string_gnu_assign(text, buf);
    return ret;
}

/* Touch versus desktop on 0.12 - 0.13.2.  0.14.3 answers the same questions
   through its Options object (see probe_patch.c); the older builds bake the
   answer into three getters, and every HUD layout, screen family and cursor
   decision hangs off them.  Report the host's choice instead. */
static int g_touch_pref = 0;
void nc_set_touch_pref(int v) { g_touch_pref = v ? 1 : 0; }

/* The control mode the *player* picked, as opposed to g_touch_pref (what the
   engine is told about its own UI family, which has to stay "touch" on every
   build that only ships the pocket screens).  Options::getUseTouchScreen /
   setUseTouchScreen are the pair the settings screen's own "Play with touch"
   row reads and writes, so hooking that pair turns the engine's row into the
   touch / keyboard switch - the same single option 0.11 and earlier edited and
   AppPlatform::isTouchscreen() then read on every frame. */
static int g_ctrl_touch_pref = 1;
int nc_ctrl_touch_get(void) { return g_ctrl_touch_pref; }
void nc_ctrl_touch_from_host(int v) { g_ctrl_touch_pref = v ? 1 : 0; }

static int nc_opt_get_use_touch(void *self) {
    (void)self;
    return g_ctrl_touch_pref;
}

static void nc_opt_set_use_touch(void *self, int v) {
    extern void ninecraft_host_touch_option(int);
    (void)self;
    printf("input: setUseTouchScreen(%d)\n", v);
    fflush(stdout);
    g_ctrl_touch_pref = v ? 1 : 0;
    ninecraft_host_touch_option(g_ctrl_touch_pref);
}

/* MinecraftClient::handleInputModeChanged(InputMode) is the broadcast the
   engine fires after the player picks a control method; watching it shows which
   value means touch on each build. */
static int g_last_client_mode = -1;
static void nc_client_input_mode_changed(void *self, int mode) {
    (void)self;
    if (mode != g_last_client_mode) {
        g_last_client_mode = mode;
        printf("input: handleInputModeChanged(%d)\n", mode);
        fflush(stdout);
    }
}

/* The settings screen's "Keyboard and mouse / Controller / Touch" tabs all end
   up in MinecraftInputHandler::updateInputMode, which is the same broadcast the
   engine's input layer uses when the device changes.  Watching it tells us both
   which value means "touch" and when the player picked a control method in the
   engine's own UI, so the host can follow without any widget of its own. */
static int g_last_input_mode = -1;
static void nc_input_update_mode(void *self, int mode) {
    (void)self;
    if (mode != g_last_input_mode) {
        g_last_input_mode = mode;
        printf("input: updateInputMode(%d)\n", mode);
        fflush(stdout);
    }
}

static int nc_use_touchscreen(void *self) {
    (void)self;
    return g_touch_pref;
}

/* Json::Value::get(key, default) on a Value that never got its object built (a
   definition JSON this build could not parse) dereferences a null map and kills
   the process - that is the "0.15 cannot create a world" fault, hit inside
   Block::getVisualShape on a chunk-building worker thread.  The entry point
   cannot be detoured (the replacement has to call it), so its GOT slots are
   repointed instead: our wrapper answers the default for an unreadable Value
   and forwards everything else to the real body. */
static void *(*nc_real_json_get)(const void *, const char *, const void *);
static int nc_json_null_logged;

static const void *nc_json_get(const void *self, const char *key, const void *def) {
    if (!self || !nc_mem_readable((const void *)self, 8)) {
        if (nc_json_null_logged < 8) {
            nc_json_null_logged++;
            printf("json: null get(%s) -> default\n", key ? key : "?");
            fflush(stdout);
        }
        return def;
    }
    return nc_real_json_get(self, key, def);
}

void nc_install_json_guard(void *handle) {    extern uintptr_t g_dbg_so_base;
    void *real = android_dlsym(handle, "_ZNK4Json5Value3getEPKcRKS0_");
    uintptr_t lo, hi, p;
    unsigned slots = 0;
    MEMORY_BASIC_INFORMATION mbi;
    if (!real) real = android_dlsym(handle, "_ZNK4Json5Value3getERKSsRKS0_");
    printf("json: guard probe real=%p base=%p\n", real, (void *)g_dbg_so_base);
    fflush(stdout);
    if (!real || !g_dbg_so_base) return;
    nc_real_json_get = real;
    lo = g_dbg_so_base;
    hi = lo + 0x2800000u;
    p = lo;
    while (p < hi) {
        if (!VirtualQuery((const void *)p, &mbi, sizeof(mbi))) break;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY))) {
            uintptr_t s = (uintptr_t)mbi.BaseAddress;
            uintptr_t e = s + mbi.RegionSize;
            DWORD old;
            if (e > hi) e = hi;
            for (; s + 4 <= e; s += 4) {
                if (*(volatile unsigned *)s != (unsigned)(uintptr_t)real) continue;
                if (!VirtualProtect((void *)s, 4, PAGE_READWRITE, &old)) continue;
                *(unsigned *)s = (unsigned)(uintptr_t)nc_json_get;
                VirtualProtect((void *)s, 4, old, &old);
                slots++;
            }
        }
        p = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    }
    printf("json: guard on %u slots\n", slots);
    if (version_id >= version_id_0_15_0 && version_id < version_id_0_16_0) {
        /* .so RVA of the deref that dies, the branch it should have taken, and
           the GOT displacement used to reload the shared null Value. */
        g_json_fault_off = 0x1524b67u;
        g_json_ret_off = 0x1524c17u;
        g_json_got_disp = 0x4b20u;
        printf("json: 0.15 resumable fault armed\n");
    }
    fflush(stdout);
}

/* The settings screen on these builds has no row for USE_TOUCHSCREEN: Pocket
   editions were always touch, so the option object exists but nothing lists it.
   Options::set/get match a row to its option by the id stored at option+0, and
   the row's label is the option's own name key, so overwriting a harmless PC-side
   row's option object with the touchscreen one turns that row into the
   "control scheme" switch the desktop builds had, with the engine drawing and
   toggling it.  "Cellular data" and "Broadcast to Xbox Live" are dead on a Win32
   host, which makes the last mobile-only row the safest donor. */
unsigned nc_touch_row_state;

/* --- the control-scheme row --------------------------------------------------
   These builds keep the "play with touch" option object but never list it, so a
   desktop player has no way to say "keyboard and mouse".  The last mobile-only
   row of the Game page (cellular data) is dead on a Win32 host: point that row's
   value at the host's control switch instead and the engine keeps drawing it,
   keeps its on/off widget, and saves through the same Options code. */
static nc_patch_t g_p_getbool, g_p_setbool, g_p_btnctor, g_p_btnisset, g_p_btntoggle;
void *g_nc_donor_opt;
static int g_donor_scanned;
static unsigned g_btn_opt_off;

/* The row widget keeps its option pointer somewhere in its first 0x60 bytes;
   learn the slot from the constructor instead of guessing per version. */
static void nc_btn_ctor(void *self, const void *opt) {
    unsigned *w = (unsigned *)self;
    nc_patch_off(&g_p_btnctor);
    ((void (*)(void *, const void *))(uintptr_t)g_p_btnctor.target)(self, opt);
    nc_patch_on(&g_p_btnctor);
    if (!g_btn_opt_off && self && opt) {
        for (unsigned o = 0; o < 0x60; o += 4) {
            if (*(unsigned *)((char *)self + o) == (unsigned)(uintptr_t)opt) {
                g_btn_opt_off = o;
                printf("opt: row option slot +0x%x\n", o);
                fflush(stdout);
                break;
            }
        }
    }
}

static const void *nc_btn_opt(void *self) {
    if (!self || !g_btn_opt_off) return NULL;
    return *(const void **)((char *)self + g_btn_opt_off);
}

static int nc_btn_is_set(void *self, void *options) {
    int r;
    if (nc_btn_opt(self) && nc_btn_opt(self) == g_nc_donor_opt) return g_touch_pref;
    nc_patch_off(&g_p_btnisset);
    r = ((int (*)(void *, void *))(uintptr_t)g_p_btnisset.target)(self, options);
    nc_patch_on(&g_p_btnisset);
    return r;
}

static void nc_btn_toggle(void *self, void *options) {
    extern void ninecraft_host_touch_option(int);
    if (nc_btn_opt(self) && nc_btn_opt(self) == g_nc_donor_opt) {
        printf("touch: control scheme -> %d\n", g_touch_pref ? 0 : 1);
        fflush(stdout);
        ninecraft_host_touch_option(g_touch_pref ? 0 : 1);
        return;
    }
    nc_patch_off(&g_p_btntoggle);
    ((void (*)(void *, void *))(uintptr_t)g_p_btntoggle.target)(self, options);
    nc_patch_on(&g_p_btntoggle);
}

/* An Options::Option is 8 bytes: an unused id word, then the localization key
   the row is labelled with.  Only that key is inspected - the bytes after it
   belong to the next option object. */
static int nc_opt_named(const void *opt, const char *needle) {
    const unsigned *w = (const unsigned *)opt;
    unsigned v = w[1];
    const char *s;
    if (v < 0x10000u || IsBadReadPtr((const void *)(uintptr_t)v, 8)) return 0;
    s = (const char *)(uintptr_t)v;
    return strstr(s, needle) != NULL;
}

static int nc_get_bool(void *self, const void *opt) {
    int r;
    nc_patch_off(&g_p_getbool);
    r = ((int (*)(void *, const void *))(uintptr_t)g_p_getbool.target)(self, opt);
    nc_patch_on(&g_p_getbool);
    if (getenv("NINE_OPTSPY")) {
        static const void *seen[64];
        static int n;
        int i, dup = 0;
        for (i = 0; i < n; i++) if (seen[i] == opt) dup = 1;
        if (!dup && n < 64) {
            const unsigned *w = (const unsigned *)opt;
            seen[n++] = opt;
            printf("optspy: %p:", opt);
            for (i = 0; i < 10; i++) printf(" %08x", w[i]);
            printf("  strs:");
            for (i = 0; i < 10; i++) {
                unsigned v = w[i];
                if (v > 0x10000u && v < 0x7fffffffu) {
                    const char *s = (const char *)(uintptr_t)v;
                    int ok = 1, k;
                    for (k = 0; k < 8; k++) if (s[k] < 32 || s[k] > 126) { ok = 0; break; }
                    if (ok) printf(" [%d]=%s", i, s);
                }
            }
            printf("\n");
            fflush(stdout);
        }
    }
    if (!g_nc_donor_opt && !g_donor_scanned && opt) {
        g_donor_scanned = 1;
        if (nc_opt_named(opt, "xboxlivevisible")) {
            g_nc_donor_opt = (void *)opt;
            printf("opt: control-scheme row bound to %p\n", (void *)opt);
            fflush(stdout);
            return g_touch_pref;
        }
        g_donor_scanned = 0;
    }
    if (opt && opt == g_nc_donor_opt) return g_touch_pref;
    return r;
}

static void nc_set_bool(void *self, const void *opt, int value) {
    if (opt && opt == g_nc_donor_opt) {
        extern void ninecraft_host_touch_option(int);
        printf("touch: control scheme -> %d\n", value ? 1 : 0);
        fflush(stdout);
        ninecraft_host_touch_option(value ? 1 : 0);
        return;
    }
    nc_patch_off(&g_p_setbool);
    ((void (*)(void *, const void *, int))(uintptr_t)g_p_setbool.target)(self, opt, value);
    nc_patch_on(&g_p_setbool);
}

void nc_install_control_row(void *handle) {
    if (getenv("NINE_NOCTRLROW")) return;
    if (nc_hook_keep(handle, "_ZN7Options15getBooleanValueEPKNS_6OptionE",
                     (void *)nc_get_bool, 2, 0, &g_p_getbool))
        printf("opt: bool getter hooked\n");
    if (nc_hook_keep(handle, "_ZN7Options3setEPKNS_6OptionEb", (void *)nc_set_bool, 3, 0, &g_p_setbool))
        printf("opt: bool setter hooked\n");
    nc_hook_keep(handle, "_ZN12OptionButtonC1ERKN7Options6OptionE", (void *)nc_btn_ctor, 2, 0, &g_p_btnctor);
    nc_hook_keep(handle, "_ZN12OptionButtonC2ERKN7Options6OptionE", (void *)nc_btn_ctor, 2, 0, &g_p_btnctor);
    nc_hook_keep(handle, "_ZN12OptionButton5isSetEP7Options", (void *)nc_btn_is_set, 2, 0, &g_p_btnisset);
    nc_hook_keep(handle, "_ZN12OptionButton6toggleEP7Options", (void *)nc_btn_toggle, 2, 0, &g_p_btntoggle);
}

/* Diagnostic: find the option-name strings the settings rows are labelled with,
   so the option object that owns one can be located without symbol guessing. */
void nc_opt_strings(void) {
    extern uintptr_t g_dbg_so_base;
    static int done;
    static const char *need[] = {"touchscreen", "TouchScreen", "cellular", "Cellular"};
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t lo = g_dbg_so_base, hi = lo + 0x2800000u, p;
    char fn[32];
    if (done || !lo) return;
    done = 1;
    snprintf(fn, sizeof(fn), "optstr.txt");
    FILE *f = fopen("optstr.log", "w");
    for (p = lo; p < hi; ) {
        if (!VirtualQuery((const void *)p, &mbi, sizeof(mbi))) break;
        if (mbi.State == MEM_COMMIT && (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_EXECUTE_READ | PAGE_WRITECOPY))) {
            uintptr_t s = (uintptr_t)mbi.BaseAddress, e = s + mbi.RegionSize;
            if (e > hi) e = hi;
            for (; s + 24 < e; s += 1) {
                for (int k = 0; k < 4; k++) {
                    if (memcmp((void *)s, need[k], strlen(need[k]))) continue;
                    if (f) {
                        fprintf(f, "%08x %.48s  prev:", (unsigned)(s - lo), (char *)s);
                        for (int w = 1; w <= 6; w++)
                            fprintf(f, " %08x", *(unsigned *)(uintptr_t)(s - 4 * w));
                        fprintf(f, "\n");
                    }
                    s += 8;
                    break;
                }
            }
        }
        p = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    }
    if (f) fclose(f);
    if (1) {
        unsigned slots[4] = {0x1cfe87c, 0x1cfe86c, 0x1cfe870, 0x1cfe8b4};
        FILE *g = fopen("optslots.log", "w");
        for (int i = 0; i < 4 && g; i++) {
            unsigned ov = *(unsigned *)(g_dbg_so_base + slots[i]);
            fprintf(g, "slot %08x -> %08x:", slots[i], ov);
            if (ov > 0x10000u && ov < g_dbg_so_base + 0x2800000u) {
                unsigned *o = (unsigned *)(uintptr_t)ov;
                for (int w = 0; w < 8; w++) fprintf(g, " %08x", o[w]);
                for (int w = 0; w < 8; w++) {
                    unsigned sv = o[w];
                    if (sv > g_dbg_so_base && sv < g_dbg_so_base + 0x2800000u) {
                        char *cs = (char *)(uintptr_t)sv;
                        int ok = 1;
                        for (int k = 0; k < 6; k++) if (cs[k] < 32 || cs[k] > 126) ok = 0;
                        if (ok) fprintf(g, "  [%d]=%s", w, cs);
                    }
                }
            }
            fprintf(g, "\n");
        }
        if (g) fclose(g);
    }
}
void nc_touch_row_hijack(void *handle) {
    extern uintptr_t g_dbg_so_base;
    static int done;
    unsigned char *u, *a;
    void **pu, **pa;
    unsigned touch_off = 0, donor_off = 0;
    if (done || !g_dbg_so_base) return;
    if (version_id >= version_id_0_15_0 && version_id < version_id_0_16_0) {
        touch_off = 0x1d33780u;
        donor_off = 0x1d33980u;
    }
    if (touch_off && donor_off) {
        pu = (void **)(g_dbg_so_base + touch_off);
        pa = (void **)(g_dbg_so_base + donor_off);
    } else {
        pu = (void **)android_dlsym(handle, "_ZN7Options6Option15USE_TOUCHSCREENE");
        pa = (void **)android_dlsym(handle, "_ZN7Options6Option19ALLOW_CELLULAR_DATAE");
    }
    if (!pu || !pa || !*pu || !*pa) {
        if (getenv("NINE_OPTDUMP"))
            printf("opth: pu=%p pa=%p *pu=%p *pa=%p dsym=%p/%p\n", (void *)pu, (void *)pa,
                   pu ? *pu : NULL, pa ? *pa : NULL,
                   android_dlsym(handle, "_ZN7Options6Option15USE_TOUCHSCREENE"),
                   android_dlsym(handle, "_ZN7Options6Option19ALLOW_CELLULAR_DATAE"));
        return;
    }
    u = (unsigned char *)*pu;
    a = (unsigned char *)*pa;
    if (u == a) { done = 1; return; }
    done = 1;
    nc_touch_row_state = 1;
    if (getenv("NINE_OPTDUMP")) {
        printf("opt: touch  @%p:", (void *)u);
        for (int i = 0; i < 0x20; i++) printf(" %02x", u[i]);
        printf("\nopt: donor  @%p:", (void *)a);
        for (int i = 0; i < 0x20; i++) printf(" %02x", a[i]);
        printf("\n");
        fflush(stdout);
    }
    if (getenv("NINE_NOOPTHIJACK")) return;
    memcpy(a, u, 0x20);
    printf("opt: cellular row now drives the control scheme\n");
    fflush(stdout);
}

/* InputMode: 2 is Touch.  1 is the mouse/gamepad family, which is what a
   desktop host wants: the HUD keeps the hotbar and the crosshair, and clicks
   become world clicks instead of screen taps. */
static int nc_input_mode(void *self) {
    (void)self;
    return g_touch_pref ? 2 : 1;
}

/* 0.15/0.16 pick the on-screen control set from the "holo" input mode, which is
   what a device reports when it comes and goes.  Overriding the getter lets the
   host ask for one mode without a rebuild; the original is called whenever the
   override is not set, so normal play is untouched. */
static int (*nc_real_holo_mode)(void *);
static int nc_holo_mode(void *self) {
    const char *want = getenv("NINE_HOLOMODE");
    if (want) return atoi(want);
    if (nc_real_holo_mode) return nc_real_holo_mode(self);
    return g_touch_pref ? 1 : 0;
}

/* 0.15/0.16: the touch/desktop decision lives in the Options object - the HUD,
   the input handler and the settings screen all read the same flag.  Write it
   the way the engine's own option widget does: Options::set(Option const*, bool)
   on the USE_TOUCHSCREEN entry, then the input-mode notification so the HUD is
   rebuilt in the new mode. */
extern void *handle;
int nc_set_touch_option_modern(void *client, int value) {
    void *(*get_options)(void *);
    int (*set_bool)(void *, const void *, int);
    void (*update_mode)(void *, int);
    void *use_touch_sym;
    void *opts;
    if (!client || !handle) return 0;
    get_options = (void *(*)(void *))android_dlsym(handle, "_ZN15MinecraftClient10getOptionsEv");
    set_bool = (int (*)(void *, const void *, int))android_dlsym(handle, "_ZN7Options3setEPKNS_6OptionEb");
    use_touch_sym = android_dlsym(handle, "_ZN7Options6Option15USE_TOUCHSCREENE");
    if (!get_options || !set_bool || !use_touch_sym) return 0;
    opts = get_options(client);
    if (!opts) return 0;
    /* The symbol is the Option object itself, not a pointer to it. */
    set_bool(opts, use_touch_sym, value != 0);
    update_mode = (void (*)(void *, int))android_dlsym(handle, "_ZN7Options15updateInputModeE9InputMode");
    if (update_mode) update_mode(opts, value ? 2 : 1);
    return 1;
}

/* RenderMaterial::_parseStateName maps a material's "state" token to an entry in
   the engine's fixed pass-state table.  A resource set newer than the engine
   carries tokens that the table does not know, the lookup yields null and the
   caller dereferences it.  Log the token, and when NINE_STATE_FIX is on map the
   unknown token onto any state the engine does recognise (the visual result is
   close enough to keep rendering instead of crashing). */
static void *(*nc_real_parse_state)(void *self, const void *name);

static void *nc_parse_state(void *self, const void *name) {
    void *found = nc_real_parse_state ? nc_real_parse_state(self, name) : NULL;
    const char *token = name ? *(const char **)name : NULL;
    if (found) {
        return found;
    }
    printf("hooks: material state [%s] unknown to this engine\n", token ? token : "(null)");
    fflush(stdout);
    if (!getenv("NINE_STATE_FIX")) {
        return NULL;
    }
    static void *substitute;
    if (!substitute) {
        static const char *candidates[] = {
            "DisableCulling", "EnableCulling", "DisableAlphaWrite", "Blend",
            "AlphaTest", "ChangeColor", "DisableColorWrite", "EnableColorWrite",
        };
        for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
            void *probe = nc_make_string(candidates[i]);
            void *hit = nc_real_parse_state ? nc_real_parse_state(self, probe) : NULL;
            if (hit) {
                substitute = hit;
                printf("hooks: substituting state [%s]\n", candidates[i]);
                fflush(stdout);
                break;
            }
        }
    }
    return substitute;
}

/* AppPlatform_android::getSystemRegion() is read through a vtable slot, so the
   replacement has to pop its own `this` like the real body does; a cdecl stub
   silently shifts the caller's stack by four bytes per call and the misaligned
   SSE store that follows lands somewhere else entirely. */
void * NC_POP1 ninecraft_dummy_region(void *self) {
    (void)self;
    return nc_make_string("en_US");
}

void ninecraft_generic_hooks(void *handle) {
    if (!getenv("NINE_I18N_SKIP")) {
        /* Skipping the parse leaves the localization list empty, which the rest
           of the engine then walks; only do it when the asset tree has no
           languages at all. */
    } else {
        nc_hook(handle, "_ZN4I18n13loadLanguagesEv", (void *)nc_i18n_load_languages, 0);
    }
    /* 0.16's localization members answer with COW strings built through a
       different code path than 0.15 and every attempt to stand in for them
       corrupts the caller's frame (MinecraftClient::init's Options construction
       ends in a jump to heap).  Its own table works as long as the .lang assets
       load, so leave it alone there; NINE_LOCALE_REAL=0 forces the old hooks
       back on for debugging. */
    if (!getenv("NINE_LOCALE_REAL") && version_id < version_id_0_16_0) {
        if (version_id >= version_id_0_16_0) {
            /* 0.16 keeps `ret $4` on all of these, so the hidden return slot is
               popped by the callee; the shared table assumes the 0.15 bare-ret
               spelling and would leak four bytes per call. */
            /* 0.16 keeps one-word COW strings, so a returned string is a lone
               hidden pointer; the `...Ev` names still take the source language
               string as a second stack argument (Font::init passes the data
               word straight through).  Passing only the hidden pointer left
               that argument on the stack and every call leaked four bytes
               until the caller's frame pointed at garbage. */
            nc_hook_pop(handle, "_ZN4I18n12getLocaleForERKSs", (void *)nc_i18n_get_locale_into, 2, 4);
            nc_hook_pop(handle, "_ZNK12Localization15getLanguageCodeEv", (void *)nc_locale_language_code, 2, 4);
            nc_hook_pop(handle, "_ZNK12Localization19getFullLanguageCodeEv", (void *)nc_locale_full_code, 2, 4);
            nc_hook_pop(handle, "_ZNK12Localization17getCommaSeperatorEv", (void *)nc_locale_separator, 0, 0);
            nc_hook_pop(handle, "_ZN4I18n18getCurrentLanguageEv", (void *)nc_i18n_get_current_language, 1, 4);
        } else {
            nc_hook(handle, "_ZN4I18n12getLocaleForERKSs", (void *)nc_i18n_get_locale, 1);
            nc_hook(handle, "_ZNK12Localization15getLanguageCodeEv", (void *)nc_locale_language_code, 2);
            nc_hook(handle, "_ZNK12Localization19getFullLanguageCodeEv", (void *)nc_locale_full_code, 2);
            nc_hook(handle, "_ZNK12Localization17getCommaSeperatorEv", (void *)nc_locale_separator, 1);
        }
    }
    if (version_id >= version_id_0_16_0) {
        /* 0.16 starts a RakNet peer before it can list LAN worlds, and that
           startup fails here because the port has no epoll yet: activate()
           then leaves the peer NULL and findServers() dereferences it.  Answer
           "no servers" instead of dying; the list is empty either way. */
        nc_hook(handle, "_ZN19RakNetServerLocator11findServersEii", (void *)nc_noop_self, 1);
        printf("lan: findServers answered empty for 0.16\n");
        fflush(stdout);
    }
    if (getenv("NINE_JOBGUARD")) {
        nc_hook(handle, "_ZN16BackgroundWorker3Job5clearEv", (void *)nc_job_clear_guard, 1);
        printf("worker: Job::clear guarded\n");
        fflush(stdout);
    }
    if (getenv("NINE_NOWORKER")) {
        nc_hook(handle, "_ZN16BackgroundWorker6_startEv", (void *)nc_noop_self, 1);
        printf("worker: _start disabled by NINE_NOWORKER\n");
        fflush(stdout);
    }
    if (!getenv("NINE_LOC_ENGINE") && version_id < version_id_0_16_0) {
        /* _getSimple is folded into Localization::get by the compiler (the map
           walk is inlined there), and its own epilogue is not uniform - some
           paths pop `this`, others do not - so hooking it both missed the real
           call sites and could unbalance ESP by 4.  Only the public call is
           replaced, and it is answered from the .lang table instead.

           0.14.3 has no .lang assets at all (its English is compiled in) and
           its own table works, so the replacement is installed only for the
           builds that ship translations and choke on them. */
        nc_lang_load();
        if (g_lang.nents > 100) {
            if (version_id >= version_id_0_16_0) {
                nc_hook(handle, "_ZNK12Localization3getERKSsRSsRKSt6vectorISsSaISsEE",
                        (void *)nc_localization_get_ref3, 3);
                nc_hook_pop(handle, "_ZNK12Localization10_getSimpleERKSs",
                            (void *)nc_localization_simple_pair, 3, 4);
            } else {
                nc_hook(handle, "_ZNK12Localization3getERKSsRSsRKSt6vectorISsSaISsEE",
                        (void *)nc_localization_get_ref, 4);
                nc_hook_pop(handle, "_ZNK12Localization10_getSimpleERKSs",
                            (void *)(version_id >= version_id_0_15_0
                                         ? nc_localization_simple_pair
                                         : nc_localization_simple3), 3, 4);
            }
            if (version_id >= version_id_0_15_0 && !getenv("NINE_NOI18N")) {
                /* 0.15/0.16 hand menu text to the I18n facade, so both of its
                   lookups have to answer too or the labels stay raw while the
                   world list and the language screen are drawn. */
                nc_hook_pop(handle, "_ZN4I18n3getERKSs", (void *)nc_i18n_get, 2, 4);
                nc_hook_pop(handle, "_ZN4I18n3getERKSsRKSt6vectorISsSaISsEE",
                            (void *)nc_i18n_get_subs, 3, 4);
            }
        } else {
            printf("loc: no .lang table, engine translation kept\n");
            fflush(stdout);
        }
    }
    {
        /* Touch versus desktop, the way 0.11 and earlier decide it: the engine
           asks AppPlatform::isTouchscreen() (0.12+) or its own
           MinecraftClient::useTouchscreen() (0.15+) whenever it lays out the HUD,
           so answering from the shared preference is enough to add or drop the
           on-screen controls without touching any screen definition.

           The input-mode getters are deliberately left alone unless
           NINE_TOUCHMODE asks for them: reporting a desktop input mode to
           0.12 - 0.15 makes them select a screen family their resource pack does
           not ship, and they fault on the missing pieces. */
        if (version_id >= version_id_0_15_0) {
            nc_hook(handle, "_ZN3App14useTouchscreenEv", (void *)nc_use_touchscreen, 1);
            nc_hook(handle, "_ZN15MinecraftClient14useTouchscreenEv", (void *)nc_use_touchscreen, 1);
        }
        /* The settings screen's "Play with touch" row.  Its getter is what the
           row displays and its setter is what a click calls, so answering both
           from the host's switch makes that row the touch / keyboard button on
           0.13 - 0.16 (0.12 has no such accessor pair). */
        if (version_id >= version_id_0_13_0) {
            nc_hook(handle, "_ZNK7Options17getUseTouchScreenEv", (void *)nc_opt_get_use_touch, 1);
            nc_hook(handle, "_ZN7Options17setUseTouchScreenEb", (void *)nc_opt_set_use_touch, 2);
            nc_hook(handle, "_ZN21MinecraftInputHandler15updateInputModeE17GamePlayInputMode",
                    (void *)nc_input_update_mode, 2);
            nc_hook(handle, "_ZN15MinecraftClient22handleInputModeChangedE9InputMode",
                    (void *)nc_client_input_mode_changed, 2);
        }
        if (version_id >= version_id_0_12_1) nc_install_control_row(handle);
        /* 0.15/0.16 pick the on-screen control set from the "holo" input mode.
           Expose it so the host can select a mode at run time and find out which
           value means "no touch controls" before wiring it to the option. */
        if (version_id >= version_id_0_15_0) {
            nc_real_holo_mode = (int (*)(void *))android_dlsym(handle, "_ZN21MinecraftInputHandler18getHoloUIInputModeEv");
            if (nc_real_holo_mode) {
                nc_hook(handle, "_ZN21MinecraftInputHandler18getHoloUIInputModeEv", (void *)nc_holo_mode, 1);
            } else {
                printf("touch: no holo input mode getter\n");
                fflush(stdout);
            }
        }
        extern int g_nc_version_legacy_touch;
        if (getenv("NINE_TOUCHMODE") && g_nc_version_legacy_touch) {
            nc_hook(handle, "_ZNK12InputHandler19getCurrentInputModeEv", (void *)nc_input_mode, 2);
            nc_hook(handle, "_ZNK21MinecraftInputHandler19getCurrentInputModeEv", (void *)nc_input_mode, 2);
        }
    }
    if (getenv("NINE_LENDBG")) {
        extern void nc_install_noreturn_trap(const char *sym, void *impl);
        extern void nc_length_error_trap(void);
        nc_install_noreturn_trap("_ZSt20__throw_length_errorPKc", (void *)nc_length_error_trap);
    }

    /* nc_install_json_guard() is called from main.c once g_dbg_so_base is known. */    nc_hook(handle, "_ZN15MinecraftClient14checkForPiracyEv", (void *)nc_noop_self, 1);
    nc_hook(handle, "_ZN7JavaEnvC1Ev", (void *)nc_java_env_ctor, 1);
    nc_hook(handle, "_ZN7JavaEnvC2Ev", (void *)nc_java_env_ctor, 1);
    {
        /* Detouring this one is only safe as an experiment: the replacement
           wants to consult the original body, and dlsym hands back the address
           we just overwrote, so calling it recurses.  Left off until the
           original is reachable through a real trampoline. */
        if (getenv("NINE_STATE_FIX")) {
            const char *psn = "_ZN3mce14RenderMaterial15_parseStateNameERKSs";
            nc_real_parse_state = (void *(*)(void *, const void *))android_dlsym(handle, psn);
            if (nc_real_parse_state) {
                printf("hooks: parseStateName detoured (experimental)\n");
                nc_hook(handle, psn, (void *)nc_parse_state, 2);
            }
        }
    }
    nc_hook(handle, "_ZN19NativeStoreListenerC1ER13StoreListener", (void *)nc_native_listener_ctor, 2);
    nc_hook(handle, "_ZN19NativeStoreListenerC2ER13StoreListener", (void *)nc_native_listener_ctor, 2);
    nc_hook(handle, "_ZN12StoreFactory11createStoreER13StoreListener", (void *)nc_no_store, 1);
    nc_hook(handle, "_ZN12StoreFactory12createStoresER15MinecraftClientR23StoreListenerMultistore", (void *)nc_no_stores, 3);
    nc_hook(handle, "_ZN12StoreFactory12createStoresER23StoreListenerMultistoreP25OculusPlatformMessagePump", (void *)nc_no_stores, 3);
    nc_hook(handle, "_ZN6Social12ImageServiceC1ERNS_11UserManagerERKSsb", (void *)nc_noop_p3_self, 3);
    nc_hook(handle, "_ZN6Social12ImageServiceC2ERNS_11UserManagerERKSsb", (void *)nc_noop_p3_self, 3);
    nc_hook(handle, "_ZN9crossplat10threadpool15shared_instanceEv", (void *)nc_threadpool_shared, 0);
    /* get_jvm_env() aborts when the JVM it caches is null (built by
       get_jvm_env's caller during platform init).  The pool's worker threads
       only use the env to attach/detach from Java, so a null answer is the
       right one here. */
    nc_hook(handle, "_ZN9crossplat11get_jvm_envEv", (void *)nc_ret_zero, 0);
    /* 0.15 GameStore holds a store pointer it dereferences (allowsSubscriptions:
       `mov 8(%eax),%eax; mov (%eax),...`).  With the Play store stubbed out that
       pointer is null, so every one of these that walks it has to answer from
       here instead. */
    nc_hook(handle, "_ZNK9GameStore19allowsSubscriptionsEv", (void *)nc_ret_false_p1, 1);
    nc_hook(handle, "_ZNK9GameStore29requiresRetorePurchasesButtonEv", (void *)nc_ret_false_p1, 1);
    nc_hook(handle, "_ZNK9GameStore14isGameLicensedEv", (void *)nc_ret_true_p1, 1);
    /* UserAuthentication::regenerateSelfSigned mints a self-signed identity
       certificate through ExtendedCertificate/Certificate; on this build that
       path ends in a null dereference before it produces anything (it wants
       the account keys the Xbox Live sign-in would have installed).  A local
       world never presents the certificate, so leave the identity as is. */
    nc_hook(handle, "_ZN18UserAuthentication20regenerateSelfSignedERKSs", (void *)nc_noop_p2, 2);
    /* xbox::services ctor chain during MinecraftClient::init:
       xbox_live_app_config -> local_config_impl::read -> java_interop::
       read_config_file, which goes straight into JNI with no VM behind it and
       faults on a null env.  Its only job is to hand back the text of
       xboxservices.config; an empty JSON object parses cleanly and leaves the
       title id / sandbox at "not configured", which is the truth here. */
    nc_hook(handle, "_ZN4xbox8services12java_interop16read_config_fileEv", (void *)nc_json_empty, 2);
    if (version_id >= version_id_0_15_0) {
        /* 0.15 re-applies the locale through the platform (JNI) whenever the UI
           is rebuilt - a window resize is enough to reach it, and it faults on
           the null env.  The host's own .lang table is already installed by
           then, so the engine's copy of the string table is all that would
           change. */
        nc_hook(handle, "_ZN19AppPlatform_android18updateLocalizationERKSs", (void *)nc_noop_p2, 2);
        /* LevelDB only reports a failed store open through this string; the
           engine swallows it and shows "can't be opened.". */
        nc_hook(handle, "_ZNK7leveldb6Status8ToStringEv", (void *)nc_status_tostring, 2);
        nc_leveldb_backup_guards(handle);
        /* 0.15's SoundSystemFMOD keeps its FMOD::Sound* cache in an unordered
           map that the shim fills with handles the shim never wrote back:
           playMusic() dereferences one and faults at `mov 0x8(%esi)` with
           esi = 0x2d000000, which happens the moment a screen change asks for
           background music (including the level-creation screen).  The host's
           mixer is not what plays these files anyway, so drop the calls. */
        nc_hook(handle, "_ZN15SoundSystemFMOD9playMusicERKSsS1_", (void *)nc_void_noop8, 3);
        nc_hook(handle, "_ZN15SoundSystemFMOD9playAtERKSsfffff", (void *)nc_void_noop8, 7);
        nc_hook(handle, "_ZN15SoundSystemFMOD9stopMusicEv", (void *)nc_noop_p1, 1);
        nc_hook(handle, "_ZN19ExtendedCertificate11getIdentityERK11Certificate",
                (void *)nc_ext_identity, 2);
        /* Opening a world publishes it on LAN, which goes through
           Social::Multiplayer::setGameHostInfo -> getLocalConnectionInfo ->
           AppPlatform_android::getIPAddresses -> JNI (no VM here) and dies on a
           null jmethodID.  Nothing in this port is reachable from the network,
           so the host announcement is dropped. */
        nc_hook(handle, "_ZN6Social11Multiplayer15setGameHostInfoEP5Level",
                (void *)nc_noop_p2, 2);
    }
    nc_hook(handle, "_ZN11JVMAttacherC1EP7_JavaVM", (void *)nc_native_listener_ctor, 2);
    nc_hook(handle, "_ZN11JVMAttacherC2EP7_JavaVM", (void *)nc_native_listener_ctor, 2);
    nc_hook(handle, "_ZN11JVMAttacher11forceDetachEv", (void *)nc_noop_p1, 1);
    /* Analytics: sendEvent builds an HTTPRequest, posts it through the JNI
       transport this platform does not have, and then frees the header strings
       the (never filled) request left behind - 0.13.2 and 0.14.1 fault inside
       their own sendEvent after "quit to title", disposing a string whose data
       pointer is 1.  The event is pure telemetry, so the posting entry points
       stay inert; nothing else in the game reads their result.  Both end in a
       bare `ret`, checked in the 0.13.2 and 0.14.1 images. */
    nc_hook_pop(handle, "_ZN6Social9Telemetry15HttpEventLogger9sendEventERKSs",
                (void *)nc_noop_p2, 2, 0);
    nc_hook_pop(handle, "_ZN6Social9Telemetry15HttpEventLogger9sendEventERKNS0_14TelemetryEventE",
                (void *)nc_noop_p2, 2, 0);
    /* Same teardown window: the level renderer is gone but still asked for the
       clear colour.  Guarded rather than dropped, because it is used every frame
       of normal play.  sret pointer + this + float, callee pops `this`. */
    nc_real_clear_color = android_dlsym(handle, "_ZN13LevelRenderer15setupClearColorEf");
    if (nc_real_clear_color) {
        void *cp = VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (cp) {
            memcpy(cp, nc_real_clear_color, 48);
            FlushInstructionCache(GetCurrentProcess(), cp, 48);
            nc_copy_clear_color = cp;
            nc_hook_pop(handle, "_ZN13LevelRenderer15setupClearColorEf",
                        (void *)nc_clear_color_guard, 3, 4);
        }
    }
    /* GameStore's entry points all read the store that was never created. */
    nc_hook(handle, "_ZN9GameStore29registerLicenseChangeCallbackESt8functionIFvvEE", (void *)nc_game_store_license_cb, 2);
    nc_hook(handle, "_ZN9GameStore16registerListenerER13StoreListener", (void *)nc_noop_p2, 2);
    nc_hook(handle, "_ZN9GameStore18unregisterListenerER13StoreListener", (void *)nc_noop_p2, 2);
    nc_hook(handle, "_ZN9GameStore18onStoreInitializedEb", (void *)nc_noop_p2, 2);
    nc_hook(handle, "_ZN9GameStore14queryPurchasesESt8functionIFv11QueryResultEE", (void *)nc_noop_p2, 2);
    nc_hook(handle, "_ZN9GameStore13queryProductsERKSt6vectorISsSaISsEESt8functionIFv11QueryResultEE", (void *)nc_noop_p3, 3);
    nc_hook(handle, "_ZN9GameStore8purchaseERKSsSt8functionIFv14PurchaseResultEE", (void *)nc_noop_p3, 3);
    nc_hook(handle, "_ZN9GameStore12purchaseGameESt8functionIFv14PurchaseResultEE", (void *)nc_noop_p2, 2);
    /* The store object these read through was never created; report the store as
       absent so the trial / startup-query paths stay on the "not available"
       branch instead of dereferencing null. */
    nc_hook(handle, "_ZNK9GameStore11isAvailableEv", (void *)nc_ret_zero_p1, 1);
    nc_hook(handle, "_ZNK9GameStore29allowsQueryPurchasesOnStartupEv", (void *)nc_ret_zero_p1, 1);
    nc_hook(handle, "_ZNK9GameStore7isTrialEv", (void *)nc_ret_zero_p1, 1);
    /* Anything that asks for the VM now gets "none" rather than crashing. */
    if (getenv("NINE_NO_JVM")) {
        nc_hook(handle, "_ZN8JavaUtil5getVMEv", (void *)nc_ret_zero, 0);
    }
    printf("hooks: generic installed (javaenv)\n");
}

static LONG WINAPI ninecraft_unhandled_filter(EXCEPTION_POINTERS *info) {
    EXCEPTION_RECORD *rec = info->ExceptionRecord;
    printf("!! crash code=%08lx addr=%p\n", (unsigned long)rec->ExceptionCode, rec->ExceptionAddress);
    fflush(stdout);
    /* Walk a few frames from the context to spot library/exe return sites. */
    DWORD *frame = (DWORD *)info->ContextRecord->Esp;
    for (int i = 0; i < 10 && frame; i++) {
        void *ret = (void *)frame[i];
        printf("   frame[%d] = %p\n", i, ret);
    }
    fflush(stdout);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

void ninecraft_crash_handler_install(void) {
#ifdef _WIN32
    SetUnhandledExceptionFilter(ninecraft_unhandled_filter);
#endif
}


#include <stdlib.h>

static void *ninecraft_caller_frame(int depth) {
    void **fp = (void **)__builtin_frame_address(0);
    for (int i = 0; i < depth && fp; i++) {
        fp = (void **)fp[0];
    }
    return fp ? fp[1] : NULL;
}

extern void ninecraft_fatal_note(const char *, unsigned int, unsigned int, unsigned int, unsigned int);


/* Android's bionic pthreads map the whole thread stack up front, so code that
 * allocates a big local array (leveldb's zlib workspace is 128 KB) never trips
 * over an uncommitted page.  Windows commits stacks lazily, and such a frame
 * jumps straight over the guard page into reserved-but-uncommitted memory:
 * an instant access violation deep inside libminecraftpe.  Commit the whole
 * stack of the current thread so both behave the same. */
volatile unsigned int g_stack_low = 0;
volatile unsigned int g_stack_high = 0;

void ninecraft_commit_stack(void) {
    unsigned int base = 0, limit = 0;
    if (getenv("NINE_NOSTACKCOMMIT")) return;
    __asm__ volatile("movl %%fs:4, %0" : "=r"(base));
    __asm__ volatile("movl %%fs:8, %0" : "=r"(limit));
    if (!base || !limit || base <= limit) return;
    /* fs:8 is only the *currently committed* bottom; the reservation can be far
       larger and the engine's 128 KB frame jumps straight over the guard page
       into reserved-but-uncommitted memory.  Commit the whole reservation, then
       put a fresh guard page at the very bottom so that real exhaustion is
       reported as a guard violation instead of silently walking off the stack
       into whatever allocation happens to sit below it. */
    MEMORY_BASIC_INFORMATION mbi;
    if (VirtualQuery((void *)(uintptr_t)limit, &mbi, sizeof(mbi)) == sizeof(mbi)) {
        unsigned int low = (unsigned int)(uintptr_t)mbi.AllocationBase;
        if (low && low < limit) limit = low;
    }
    if (base - limit > (256u << 20)) return;   /* sanity */
    unsigned int p = (limit + 0xFFFu) & ~0xFFFu;
    /* One bulk commit.  Page-at-a-time VirtualAlloc meant 8192 kernel calls for
       a 32 MB reservation, which showed up as a multi-second freeze the first
       time the engine touched a deep frame. */
    if (p < base && VirtualAlloc((void *)(uintptr_t)p, base - p, MEM_COMMIT, PAGE_READWRITE)) {
        g_stack_low = limit;
        g_stack_high = base;
        VirtualProtect((void *)(uintptr_t)limit, 0x1000u, PAGE_READWRITE | PAGE_GUARD, NULL);
        return;
    }
    unsigned int done = 0;
    for (; p < base; p += 0x1000u) {
        if (VirtualAlloc((void *)(uintptr_t)p, 0x1000u, MEM_COMMIT, PAGE_READWRITE)) {
            done++;
        }
    }
    VirtualProtect((void *)(uintptr_t)limit, 0x1000u, PAGE_READWRITE | PAGE_GUARD, NULL);
    g_stack_low = limit;
    g_stack_high = base;
    printf("probe: committed %u pages of stack (%08x..%08x)\n", done, limit, base);
    fflush(stdout);
}

/* The engine is built for ARM's 16-byte stack discipline (AAPCS arranges for
   `esp + 4` to be 16-aligned on every call).  0.12 - 0.13.2 world generation
   leans on that: FuzzyZoomLayer inlines a zoom/temperature recalc and spills
   the packed arguments with `movdqa %xmm0,0x10(%esp)`, which faults on Windows
   when the caller is off by four.  Rather than chase every caller, every
   aligned vector move in the library is relaxed to its unaligned twin - same
   meaning, a couple of cycles slower, and no dependence on stack slack. */
static int nc_is_code(DWORD p) {
    return (p & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

void nc_patch_unaligned_sse(void *anchor) {
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char *p, *stop;
    int patched = 0;
    if (!anchor || getenv("NINE_NO_SSEFIX")) return;
    printf("sse: scanning from %p\n", anchor);
    fflush(stdout);
    if (VirtualQuery(anchor, &mbi, sizeof(mbi)) != sizeof(mbi)) return;
    p = (unsigned char *)mbi.AllocationBase;
    stop = p + (32u << 20);
    while (p < stop && VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
        unsigned char *rstart = (unsigned char *)mbi.BaseAddress;
        unsigned char *rend = rstart + mbi.RegionSize;
        if (mbi.State == MEM_COMMIT && nc_is_code(mbi.Protect)) {
            DWORD old;
            if (VirtualProtect(rstart, mbi.RegionSize, PAGE_EXECUTE_READWRITE, &old)) {
                unsigned char *q = rstart;
                while (q + 3 <= rend) {
                    if (q[0] == 0x66 && q[1] == 0x0F && (q[2] == 0x6F || q[2] == 0x7F)) {
                        q[0] = 0xF3;   /* movdqa/movapd -> movdqu/movupd */
                        patched++;
                    } else if (q[0] == 0x66 && q[1] == 0x0F && (q[2] == 0x28 || q[2] == 0x29)) {
                        q[2] = (q[2] == 0x28) ? 0x10 : 0x11;
                        patched++;
                    }
                    q++;
                }
                /* The SSE1 forms carry no prefix and need the operand decoded:
                   only stack-relative forms (base esp/ebp through SIB) are
                   alignment hazards, everything else is left untouched. */
                q = rstart;
                while (q + 4 <= rend) {
                    if (q[0] == 0x0F && (q[1] == 0x28 || q[1] == 0x29) &&
                        (q == rstart || (q[-1] != 0x66 && q[-1] != 0xF3))) {
                        unsigned modrm = q[2];
                        unsigned mod = modrm >> 6, rm = modrm & 7;
                        int hazard = 0;
                        if (mod != 3) {
                            if (rm == 4) {
                                unsigned base = q[3] & 7;
                                if (base == 4 || base == 5) hazard = 1;   /* [esp+..], [ebp+..] */
                            } else if (rm == 5 && mod != 0) {
                                hazard = 1;                                /* [ebp+disp] */
                            }
                        }
                        if (hazard) {
                            q[1] = (q[1] == 0x28) ? 0x10 : 0x11;
                            patched++;
                        }
                    }
                    q++;
                }
                VirtualProtect(rstart, mbi.RegionSize, old, &old);
            }
        }
        p = rend;
        if (rend <= rstart) break;
    }
    printf("sse: %d aligned vector moves relaxed\n", patched);
    fflush(stdout);
}

void ninecraft_exit_hook(int code) {    if (code != 0) {
        ninecraft_fatal_note("exit", (unsigned int)code,
                             (unsigned int)(uintptr_t)__builtin_return_address(0), 0, 0);
    }
    printf("!! exit(%d) called from %p\n", code, __builtin_return_address(0));
    for (int i = 1; i <= 6; i++) {
        printf("   bt[%d] = %p\n", i, ninecraft_caller_frame(i));
    }
    fflush(stdout);
    _exit(code);
}

void ninecraft_abort_hook(void) {
    ninecraft_fatal_note("abort", 0, (unsigned int)(uintptr_t)__builtin_return_address(0), 0, 0);
    void *sp = NULL;
    __asm__ volatile("movl %%esp, %0" : "=r"(sp));
    printf("!! abort called from %p (own hook %p, sp %p)\n", __builtin_return_address(0),
           (void *)ninecraft_abort_hook, sp);
    /* Which module owns that address?  Tells a host-CRT abort apart from one
       inside the engine so library. */
    {
        unsigned target = (unsigned)(uintptr_t)__builtin_return_address(0);
        printf("   abort target so+%08x (base %08x)`n", target - g_so_load_base, g_so_load_base);
        HANDLE snap = CreateToolhelp32Snapshot(0x00000008 /*TH32CS_SNAPMODULE*/, GetCurrentProcessId());
        if (snap != INVALID_HANDLE_VALUE) {
            MODULEENTRY32 me;
            me.dwSize = sizeof(me);
            if (Module32First(snap, &me)) {
                do {
                    unsigned base = (unsigned)(uintptr_t)me.modBaseAddr;
                    if (target >= base && target < base + me.modBaseSize) {
                        printf("   module: %s base=%08x size=%08x off=%08x\n", me.szModule, base,
                               (unsigned)me.modBaseSize, target - base);
                        break;
                    }
                } while (Module32Next(snap, &me));
            }
            CloseHandle(snap);
        }
    }
    ninecraft_debug_stack("abort");
    unsigned *scan = (unsigned *)sp;
    for (int i = 0; i < 96; i++) {
        unsigned addr = scan[i];
        /* Only candidates inside our own mappings, so garbage stays out. */
        if (addr > 0x00400000u && addr < 0x20000000u) {
            printf("   cand[%2d] = %08x\n", i, addr);
        }
    }
    fflush(stdout);
    _exit(3);
}

/* Diagnostic trap for std::length_error: the exception is thrown from inside
   the engine's own gnustl, so the only way to learn who asked for the huge
   length is to stand on the throwing entry point itself.  The replacement never
   returns, which is fine for a noreturn callee - it prints the caller frames
   that live inside libminecraftpe and leaves. */
void nc_length_error_trap(void) {
    void *sp = NULL;
    __asm__ volatile("movl %%esp, %0" : "=r"(sp));
    printf("!! length_error thrown, ret=%p\n", __builtin_return_address(0));
    unsigned *scan = (unsigned *)sp;
    int shown = 0;
    for (int i = 0; i < 0x800 && shown < 12; i++) {
        unsigned v = scan[i];
        if (v >= g_so_load_base && v < g_so_load_base + 0x02000000u) {
            printf("   le frame +%d: %08x so+%08x\n", i, v, v - g_so_load_base);
            shown++;
        }
    }
    fflush(stdout);
    _exit(9);
}

void nc_install_noreturn_trap(const char *sym, void *impl) {
    unsigned addr = (unsigned)(uintptr_t)android_dlsym((void *)0xffffffffu, sym);
    if (!addr) {
        printf("lenbg: %s not found\n", sym);
        fflush(stdout);
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect((void *)(uintptr_t)addr, 8, PAGE_EXECUTE_READWRITE, &old)) {
        printf("lenbg: cannot write %s\n", sym);
        fflush(stdout);
        return;
    }
    unsigned char *p = (unsigned char *)(uintptr_t)addr;
    p[0] = 0xE9;
    *(int *)(p + 1) = (int)((unsigned)(uintptr_t)impl - (addr + 5));
    VirtualProtect((void *)(uintptr_t)addr, 8, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)addr, 8);
    printf("lenbg: trapped %s at %08x\n", sym, addr);
    fflush(stdout);
}

void ninecraft_exit_setup_hooks(void) {    add_custom_hook("exit", (void *)ninecraft_exit_hook);
    add_custom_hook("_exit", (void *)ninecraft_exit_hook);
    add_custom_hook("abort", (void *)ninecraft_abort_hook);
}


static int ninecraft_new_counter = 0;

void *ninecraft_new_hook(unsigned int size) {
    /* malloc is already remapped to our OS allocator by the CRT shim. */
    void *ptr = malloc(size ? size : 1);
    if (0) {
        printf("new(%u) = %p from %p\n", size, ptr, __builtin_return_address(0));
        fflush(stdout);
        ninecraft_new_counter++;
    }
    return ptr;
}

void ninecraft_del_hook(void *ptr) {
    free(ptr);
}

void ninecraft_cxa_throw(void *obj, void *tinfo, void (*dest)(void *)) {
    const char **ti = (const char **)tinfo;
    const char *name = (ti && ti[1]) ? ti[1] : "?";
    printf("!! __cxa_throw type=%s obj=%p from %p\n", name, obj, __builtin_return_address(0));
    /* Itanium vtable: [0] D1, [1] D0, [2] what().  Printing the message is
       what turns "some runtime_error" into a location. */
    if (obj && *(void ***)obj) {
        void **vt = *(void ***)obj;
        for (int slot = 2; slot <= 3; slot++) {
            const char *(*fn)(void *) = (const char *(*)(void *))vt[slot];
            if (!fn) continue;
            const char *s = fn(obj);
            if (s && (unsigned char)s[0] >= 0x20 && s[0]) {
                printf("   what[%d]: %s\n", slot, s);
            }
        }
    }
    for (int i = 1; i <= 6; i++) {
        printf("   bt[%d] = %p\n", i, ninecraft_caller_frame(i));
    }
    fflush(stdout);
    _exit(9);
}

/* gnustl's std::random_device opens /dev/urandom and throws
   std::runtime_error("random_device::random_device(const std::string&)") when
   that fails.  On Windows it always fails, so any engine code that seeds a
   generator (new world seed, world list shuffling, ...) would abort the whole
   process.  Replace _M_init/_M_getval/_M_fini with a portable xorshift. */
static unsigned int ninecraft_rd_state = 0x9e3779b9u;
static int ninecraft_rd_calls = 0;

void ninecraft_rd_init(void *self, const void *token) {
    (void)token;
    /* Keep the object in the "no file" state its destructor expects. */
    *(void **)self = 0;
    *(int *)((char *)self + 4) = -1;
    if (ninecraft_rd_calls < 3) {
        printf("random_device: _M_init bypassed (%p)\n", self);
        fflush(stdout);
    }
}

unsigned int ninecraft_rd_getval(void *self) {
    (void)self;
    unsigned int x = ninecraft_rd_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    ninecraft_rd_state = x ^ (unsigned int)GetTickCount() ^ (unsigned int)(uintptr_t)self;
    if (ninecraft_rd_calls++ < 3) {
        printf("random_device: getval -> %u\n", ninecraft_rd_state);
        fflush(stdout);
    }
    return ninecraft_rd_state;
}

void ninecraft_rd_fini(void *self) {
    (void)self;
}

void ninecraft_cxx_setup_hooks(void) {
    /* new/delete hooks disabled: they break gnustl internal allocations */
    add_custom_hook("__cxa_throw", (void *)ninecraft_cxa_throw);
    add_custom_hook("_ZNSt13random_device7_M_initERKSs", (void *)ninecraft_rd_init);
    add_custom_hook("_ZNSt13random_device9_M_getvalEv", (void *)ninecraft_rd_getval);
    add_custom_hook("_ZNSt13random_device7_M_finiEv", (void *)ninecraft_rd_fini);
    add_custom_hook("_ZNSt13random_device14_M_init_pretr1ERKSs", (void *)ninecraft_rd_init);
    add_custom_hook("_ZNSt13random_device16_M_getval_pretr1Ev", (void *)ninecraft_rd_getval);
}


/* Generic trace probes: print a line, then tail-call the real implementation
   (same signature, x86 cdecl = arguments passed through untouched). */
static void *ninecraft_probe_real_sound_engine = NULL;
static void *ninecraft_probe_real_options = NULL;
static void *ninecraft_probe_real_setup_renderer = NULL;

void ninecraft_probe_sound_engine(void *self, void *options) {
    printf("probe: SoundEngine ctor self=%p\n", self);
    fflush(stdout);
    ((void (*)(void *, void *))ninecraft_probe_real_sound_engine)(self, options);
}

void ninecraft_probe_options(void *self, void *other) {
    printf("probe: Options ctor self=%p\n", self);
    fflush(stdout);
    ((void (*)(void *, void *))ninecraft_probe_real_options)(self, other);
}

void ninecraft_probe_setup_renderer(void *self) {
    printf("probe: setupRenderer self=%p\n", self);
    fflush(stdout);
    ((void (*)(void *))ninecraft_probe_real_setup_renderer)(self);
}

void ninecraft_trace_hooks(void *handle) {
    void *sound = android_dlsym(handle, "_ZN11SoundEngineC1ER7Options");
    void *opts = android_dlsym(handle, "_ZN7OptionsC1ERKSs");
    void *setup = android_dlsym(handle, "_ZN15MinecraftClient13setupRendererEv");
    printf("probe: symbols sound=%p options=%p setup=%p\n", sound, opts, setup);
    if (sound) {
        ninecraft_probe_real_sound_engine = sound;
        add_custom_hook("_ZN11SoundEngineC1ER7Options", (void *)ninecraft_probe_sound_engine);
    }
    if (opts) {
        ninecraft_probe_real_options = opts;
        add_custom_hook("_ZN7OptionsC1ERKSs", (void *)ninecraft_probe_options);
    }
    if (setup) {
        ninecraft_probe_real_setup_renderer = setup;
        add_custom_hook("_ZN15MinecraftClient13setupRendererEv", (void *)ninecraft_probe_setup_renderer);
    }
}


#include <stdarg.h>

int ninecraft_android_log_print(int prio, const char *tag, const char *fmt, ...) {
    va_list ap;
    /* The engine emits its FPS/Tick/Render statistics through this logger every
       two seconds, and each line ends in an fflush.  Every flush costs a write
       syscall on the shared console/file and occasionally blocks for ~120 ms,
       which lands mid-update() and shows up as a hitch on a fixed 2 s period.
       The statistics are of no use to a player, so they are dropped while the
       rest of the log passes through. */
    if (fmt && !strncmp(fmt, "FPS(vsynced)", 12)) return 0;
    /* A console in a remote session repaints on every flush, and a repaint can
       cost far more than the frame it interrupts.  One line per tag per half
       second keeps crash and error lines while dropping the chatter that the
       engine would otherwise emit dozens of times a second. */
    {
        static const char *last_tag;
        static unsigned int last_ms;
        unsigned int now_ms = GetTickCount();
        if (tag == last_tag && (unsigned int)(now_ms - last_ms) < 500u) return 0;
        last_tag = tag;
        last_ms = now_ms;
    }
    printf("[log:%d:%s] ", prio, tag ? tag : "");
    va_start(ap, fmt);
    if (fmt) vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    return 0;
}

/* The engine occasionally hands memcpy()/memmove() a source pointer whose
   storage is already gone (a freed gnustl string or a stale texture buffer);
   the copy then dies inside our android_memcpy with a wild read.  Validate
   both ranges first, report the offending caller once, and skip the copy
   instead of taking the whole process down. */
/* A blast copies block data hundreds of thousands of times, and every copy used
   to cost two VirtualQuery syscalls (source and destination).  Sampling a 20-TNT
   burst showed 1997 of 2048 main-thread samples inside NtQueryVirtualMemory: the
   engine was not slow, the guard was.  Remembering the few regions the copies
   actually live in turns that into a handful of integer compares.  Only regions
   that already passed the real check are remembered, and heap memory stays
   committed for the life of the process, so a remembered range cannot hide a
   faulting read. */
#define RG_SLOTS 16
static uintptr_t rg_lo[RG_SLOTS], rg_hi[RG_SLOTS];
static int rg_next;

static int range_cached(uintptr_t a, uintptr_t end) {
    int i;
    for (i = 0; i < RG_SLOTS; i++)
        if (rg_hi[i] && a >= rg_lo[i] && end < rg_hi[i]) return 1;
    return 0;
}

static void range_remember(uintptr_t lo, uintptr_t hi) {
    int i;
    if (!lo || hi <= lo) return;
    for (i = 0; i < RG_SLOTS; i++)
        if (rg_lo[i] == lo && rg_hi[i] == hi) return;
    rg_lo[rg_next] = lo;
    rg_hi[rg_next] = hi;
    rg_next = (rg_next + 1) % RG_SLOTS;
}

static int ninecraft_range_ok(const void *p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t start, end, a;
    static int norg = -1;
    if (norg < 0) norg = getenv("NINE_NORG") ? 1 : 0;
    if (!p || !n) return 1;
    start = (uintptr_t)p;
    end = start + n - 1;
    if (!norg && range_cached(start, end)) return 1;
    for (a = start; a <= end; ) {
        if (!VirtualQuery((LPCVOID)a, &mbi, sizeof(mbi))) return 0;
        if (mbi.State != MEM_COMMIT) return 0;
        if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
        if (a == start && end < (uintptr_t)mbi.BaseAddress + mbi.RegionSize)
            range_remember((uintptr_t)mbi.BaseAddress,
                           (uintptr_t)mbi.BaseAddress + mbi.RegionSize);
        a = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
        if (a <= start) return 0;
    }
    return 1;
}

static unsigned g_memcpy_refused = 0;

/* A refused copy used to leave the destination untouched, i.e. full of heap
   garbage that the engine then read as pointers -- that is what eventually
   showed up as a read of 0x2896a38a inside ntdll's heap code.  Make the failure
   deterministic instead: when the source range is unusable we zero the
   destination (NULL pointers/empty strings are something the engine does check
   for), and when the destination is unusable there is nothing sane to do but
   skip.  Both cases are counted so a run can tell whether this path is still
   being hit at all. */
static void guard_report(const char *what, void *dst, const void *src, size_t n, int nz) {
    g_memcpy_refused++;
    if (nz <= 3 || (g_memcpy_refused % 1000u) == 0u) {
        printf("%s: REFUSED #%u dst=%p src=%p n=%u caller=%p\n",
               what, g_memcpy_refused, dst, src, (unsigned)n,
               __builtin_return_address(0));
        fflush(stdout);
    }
}

void *ninecraft_guard_memcpy(void *dst, const void *src, size_t n) {
    int src_ok, dst_ok;
    if (n == 0) {
        return dst;
    }
    src_ok = ninecraft_range_ok(src, n);
    dst_ok = ninecraft_range_ok(dst, n);
    if (!src_ok || !dst_ok) {
        extern void ninecraft_debug_stack(const char *);
        guard_report("memcpy", dst, src, n, (int)g_memcpy_refused);
        if (g_memcpy_refused == 1u) {
            ninecraft_debug_stack("memcpy-refused");
        }
        if (dst_ok) {
            memset(dst, 0, n > (size_t)65536 ? (size_t)65536 : n);
        }
        return dst;
    }
    return memcpy(dst, src, n);
}

void *ninecraft_guard_memmove(void *dst, const void *src, size_t n) {
    int src_ok, dst_ok;
    if (n == 0) {
        return dst;
    }
    src_ok = ninecraft_range_ok(src, n);
    dst_ok = ninecraft_range_ok(dst, n);
    if (!src_ok || !dst_ok) {
        guard_report("memmove", dst, src, n, (int)g_memcpy_refused);
        if (dst_ok) {
            memset(dst, 0, n > (size_t)65536 ? (size_t)65536 : n);
        }
        return dst;
    }
    return memmove(dst, src, n);
}

int ninecraft_android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) {
    if (fmt && !strncmp(fmt, "FPS(vsynced)", 12)) return 0;
    printf("[log:%d:%s] ", prio, tag ? tag : "");
    if (fmt) vprintf(fmt, ap);
    printf("\n");
    fflush(stdout);
    return 0;
}

void ninecraft_log_setup_hooks(void) {
    add_custom_hook("__android_log_print", (void *)ninecraft_android_log_print);
    add_custom_hook("__android_log_vprint", (void *)ninecraft_android_log_vprint);
}

/* ------------------------------------------------------------------------- *
 * AAssetManager directory enumeration (0.16+).
 *
 * 0.15 walked its asset tree through AppPlatform::readAssetFile and never
 * touched the NDK, so this shim did not exist.  0.16 imports
 * AAssetManager_openDir / AAssetDir_getNextFileName / AAssetDir_close to list
 * a directory of the resource pack, and without them the resource manager
 * comes up empty and the whole load aborts.  The NDK handle is opaque to the
 * library, so a plain host-side object is enough: the names of the real files
 * under <game>/assets/<dir>, handed out one per call.
 * ------------------------------------------------------------------------- */
#define NC_ASSET_DIR_SLOTS 4
#define NC_ASSET_DIR_MAXNAMES 1024

typedef struct {
    char (*names)[128];
    int count;
    int cursor;
} nc_asset_dir_t;

static nc_asset_dir_t nc_asset_dirs[NC_ASSET_DIR_SLOTS];
static int nc_asset_dir_next;

static const char *nc_asset_root(void) {
    static char buf[1024];
    if (game_parameters.game_path && game_parameters.game_path[0]) {
        snprintf(buf, sizeof(buf), "%s/assets", game_parameters.game_path);
        return buf;
    }
    return "assets";
}

static nc_asset_dir_t *nc_asset_dir_alloc(void) {
    nc_asset_dir_t *dir = &nc_asset_dirs[nc_asset_dir_next++ % NC_ASSET_DIR_SLOTS];
    if (dir->names == NULL) {
        dir->names = (char (*)[128])malloc(sizeof(char[128]) * NC_ASSET_DIR_MAXNAMES);
    }
    dir->count = 0;
    dir->cursor = 0;
    return dir;
}

void *nc_AAssetManager_openDir(void *mgr, const char *dir_name) {
    char pattern[1200];
    WIN32_FIND_DATAA fd;
    HANDLE h;
    nc_asset_dir_t *dir;

    (void)mgr;
    dir = nc_asset_dir_alloc();
    if (dir->names == NULL) {
        return NULL;
    }
    if (dir_name == NULL) {
        dir_name = "";
    }
    while (dir_name[0] == '/') {
        dir_name++;
    }
    /* The engine also lists host-side directories (world folders, the resource
       pack download cache).  Those arrive as absolute paths, so they must not be
       re-rooted under the asset tree. */
    if (strchr(dir_name, ':') != NULL || dir_name[0] == '\\') {
        snprintf(pattern, sizeof(pattern), "%s%/*", dir_name);
        if (strchr(pattern, '/') == NULL) {
            snprintf(pattern, sizeof(pattern), "%s\\*", dir_name);
        }
    } else if (dir_name[0]) {
        snprintf(pattern, sizeof(pattern), "%s/%s/*", nc_asset_root(), dir_name);
    } else {
        snprintf(pattern, sizeof(pattern), "%s/*", nc_asset_root());
    }
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == '.') {
                continue;
            }
            if (dir->count >= NC_ASSET_DIR_MAXNAMES) {
                break;
            }
            /* Android's AAssetDir lists sub directories too; File::forEachIn
               relies on that to recurse into resourcepacks/<pack>/client. */
            snprintf(dir->names[dir->count], 128, "%s", fd.cFileName);
            dir->count++;
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    if (getenv("NINE_ASSETDBG")) {
        printf("assetdir: [%s] -> %d entries\n", dir_name, dir->count);
        fflush(stdout);
    }
    return dir;
}

const char *nc_AAssetDir_getNextFileName(void *dir) {
    nc_asset_dir_t *d = (nc_asset_dir_t *)dir;
    if (d == NULL || d->names == NULL || d->cursor >= d->count) {
        return NULL;
    }
    return d->names[d->cursor++];
}

void nc_AAssetDir_rewind(void *dir) {
    nc_asset_dir_t *d = (nc_asset_dir_t *)dir;
    if (d) {
        d->cursor = 0;
    }
}

void nc_AAssetDir_close(void *dir) {
    nc_asset_dir_t *d = (nc_asset_dir_t *)dir;
    if (d) {
        d->count = 0;
        d->cursor = 0;
    }
}

/* ------------------------------------------------------------------------- *
 * AAsset file opens (0.16+).
 *
 * 0.16 reads every resource-pack file through AAssetManager_open +
 * AAsset_getBuffer, so the NDK asset layer has to exist too; with it missing
 * the pack manager lists the packs but every payload read comes back empty,
 * which leaves the UI definition repository (and the font atlas) blank.
 * The whole file is slurped into the handle, which is what AASSET_MODE_BUFFER
 * callers expect.
 * ------------------------------------------------------------------------- */
typedef struct {
    char *data;
    long size;
} nc_asset_file_t;

/* 0.16 gates every asset-tree walk behind AppPlatform_android::getAssetManager()
   returning non-NULL (the Java AssetManager).  File::forEachIn() bails out to its
   error path when that call yields 0, so the resource pack stack stayed empty and
   the UI definition repository never saw ui/_ui_defs.json.  The token only ever
   reaches the AAsset* entry points, all of which are ours, so a dummy suffices. */
static int nc_dummy_asset_mgr = 1;

void *nc_aa_get_asset_manager(void) {
    if (getenv("NINE_ASSETDBG")) {
        printf("assetmgr: asked -> dummy\n");
        fflush(stdout);
    }
    return (void *)&nc_dummy_asset_mgr;
}

void *nc_AAssetManager_open(void *mgr, const char *filename, int mode) {
    char path[1400];
    FILE *f;
    long size;
    nc_asset_file_t *asset;

    (void)mgr;
    (void)mode;
    if (filename == NULL) {
        return NULL;
    }
    while (filename[0] == '/') {
        filename++;
    }
    snprintf(path, sizeof(path), "%s/%s", nc_asset_root(), filename);
    f = fopen(path, "rb");
    if (!f && (strchr(filename, ':') != NULL || filename[0] == '\\')) {
        /* absolute host path (cache/config files the engine keeps beside assets) */
        snprintf(path, sizeof(path), "%s", filename);
        f = fopen(path, "rb");
    }
    if (!f) {
        /* Resource locations are also spelled without the pack prefix. */
        snprintf(path, sizeof(path), "%s/resourcepacks/vanilla/client/%s",
                 nc_asset_root(), filename);
        f = fopen(path, "rb");
    }
    if (!f) {
        if (getenv("NINE_ASSETDBG")) {
            printf("assetopen: missing [%s]\n", filename);
            fflush(stdout);
        }
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 0) { fclose(f); return NULL; }
    asset = (nc_asset_file_t *)malloc(sizeof(*asset));
    if (!asset) { fclose(f); return NULL; }
    asset->data = (char *)malloc((size_t)size + 1);
    if (!asset->data) { free(asset); fclose(f); return NULL; }
    asset->size = (fread(asset->data, 1, (size_t)size, f) == (size_t)size) ? size : 0;
    asset->data[size] = '\0';
    fclose(f);
    if (getenv("NINE_ASSETDBG")) {
        printf("assetopen: [%s] %ld bytes\n", filename, asset->size);
        fflush(stdout);
    }
    return asset;
}

const void *nc_AAsset_getBuffer(void *asset) {
    nc_asset_file_t *a = (nc_asset_file_t *)asset;
    return a ? a->data : NULL;
}

long nc_AAsset_getLength(void *asset) {
    nc_asset_file_t *a = (nc_asset_file_t *)asset;
    return a ? a->size : 0;
}

long nc_AAsset_getRemainingLength(void *asset) {
    return nc_AAsset_getLength(asset);
}

void nc_AAsset_close(void *asset) {
    nc_asset_file_t *a = (nc_asset_file_t *)asset;
    if (!a) return;
    free(a->data);
    free(a);
}

void ninecraft_asset_setup_hooks(void) {
    add_custom_hook("AAssetManager_openDir", (void *)nc_AAssetManager_openDir);
    add_custom_hook("AAssetDir_getNextFileName", (void *)nc_AAssetDir_getNextFileName);
    add_custom_hook("AAssetDir_rewind", (void *)nc_AAssetDir_rewind);
    add_custom_hook("AAssetDir_close", (void *)nc_AAssetDir_close);
    add_custom_hook("AAssetManager_open", (void *)nc_AAssetManager_open);
    add_custom_hook("AAsset_getBuffer", (void *)nc_AAsset_getBuffer);
    add_custom_hook("AAsset_getLength", (void *)nc_AAsset_getLength);
    add_custom_hook("AAsset_getRemainingLength", (void *)nc_AAsset_getRemainingLength);
    add_custom_hook("AAsset_close", (void *)nc_AAsset_close);
}

/* 0.16 ships its own GLAD: every gl entry point is a `glad_glXxx` variable in
   the library's .bss, filled by the library's own gladLoadGLES2Loader().  The
   engine only calls that once it already owns a render context - long after
   mce::RenderContextOGL asks gl::getOpenGLVendor() for GL_VENDOR through a NULL
   slot, which is where app_init dies at eip=00000000.  So run the library's own
   loader right after dlopen and hand it a callback resolving names against the
   port's hooks first and the host desktop GL second: the library then fills the
   table itself, which beats guessing where those variables live. */
static void *nc_host_gl_proc(const char *name) {
    static HMODULE gl;
    static void *(*wgl_get_proc)(const char *);
    void *p = NULL;

    if (!gl) {
        gl = GetModuleHandleA("opengl32.dll");
        if (!gl) gl = LoadLibraryA("opengl32.dll");
        if (gl) *(void **)(&wgl_get_proc) = (void *)GetProcAddress(gl, "wglGetProcAddress");
    }
    if (!gl) return NULL;
    *(void **)(&p) = (void *)GetProcAddress(gl, name);
    if (p) return p;
    if (wgl_get_proc) return wgl_get_proc(name);
    return NULL;
}

static int nc_glad_unsupported(void) {
    return 0;
}

static int g_glad_requests = 0;
int g_engine_has_glad_table = 0;

/* Diagnostic: log which ResourceLocation the engine tries to load. */
static void nc_log_texload(void *location) {
    char *s = location ? *(char **)location : NULL;
    int len = 0;
    if (!s) { printf("  tex: (null)\n"); fflush(stdout); return; }
    len = *(int *)(s - 0xc);
    if (len < 0 || len > 200) len = (int)strlen(s);
    printf("  tex: [%.*s]\n", len, s);
    fflush(stdout);
}

static void *nc_glad_loader(const char *name) {
    void *p;

    if (!name) return NULL;
    if (getenv("NINE_GLADSTUB")) {
        return (void *)nc_glad_unsupported;
    }
    p = get_hooked_symbol((char *)name);
    /* The host driver happily hands out entry points the engine cannot call
       (its request comes from a static table it then jumps through), which is
       what killed 0.16 before the first frame.  Default to our own set and let
       NINE_HOSTGL bring the old host fallback back for A/B testing. */
    if (!getenv("NINE_HOSTGL")) {
        if (!p) p = (void *)nc_glad_unsupported;
        return p;
    }
    if (!p) p = nc_host_gl_proc(name);
    if (!p) p = (void *)nc_glad_unsupported;
    if (getenv("NINE_GLADDBG")) {
        printf("  glad: %s -> %p\n", name, p);
    }
    return p;
}

void ninecraft_bind_glad(void *handle) {
    typedef int (*glad_load_t)(void *(*)(const char *));
    extern unsigned android_so_base(void *);
    glad_load_t load;
    int ok;

    if (!handle) return;
    {
        /* Sanity check: the port's own glGetString must return normally when
           called through a plain cdecl pointer, because the library's GLAD
           table will call it that way. */
        typedef const char *(*gs_t)(unsigned);
        gs_t gs;
        const char *v;
        extern int version_id;
        *(void **)(&gs) = get_hooked_symbol("glGetString");
        if (gs) {
            v = gs(0x1F02);
            printf("  probe: hooked glGetString -> %s (version_id=%d)\n", v ? v : "(null)", version_id);
            fflush(stdout);
        }
    }
    *(void **)(&load) = android_dlsym(handle, "gladLoadGLES2Loader");
    if (!load) {
        puts("  glad: no gladLoadGLES2Loader in this build");
        return;
    }
    g_engine_has_glad_table = 1;
    printf("  glad: loading table through library loader (base=%x)\n",
           android_so_base(handle));
    {
        extern unsigned android_so_base(void *);
        unsigned base = android_so_base(handle);
        if (base) {
            /* mce::TextureGroup::mCanLoadTextures gates every Resource::loadTexture
               call; the engine never sets it on this startup path, so the font
               atlas stays empty and Font::init walks a null pixel buffer. */
            *(volatile unsigned char *)(uintptr_t)(base + 0x23d9074) = 1;
            /* R_386_GLOB_DAT for _ZTV20MinecraftOptionValue ends up holding a
               stray code address instead of the vtable, so the object built by
               MinecraftOptionValue::MinecraftOptionValue gets a `this` whose
               first slot is not a vtable and MinecraftClient::init dies on
               `call *0x4(%ecx)` right after the Options ctor.  Re-point the GOT
               slot at the vtable the library defines. */
            {
                void *vt = android_dlsym(handle, "_ZTV20MinecraftOptionValue");
                if (vt) {
                    *(volatile void **)(uintptr_t)(base + 0x22f78b8u) = vt;
                    printf("  got: _ZTV20MinecraftOptionValue -> %p\n", vt);
                    fflush(stdout);
                    if (getenv("NINE_VTDBG")) {
                        unsigned *w = (unsigned *)vt;
                        printf("  vt: %08x %08x %08x %08x %08x %08x\n",
                               w[0], w[1], w[2], w[3], w[4], w[5]);
                        fflush(stdout);
                    }
                }
            }
            nc_tex_handle = handle;
            /* MinecraftClient::init spells out an inlined
               `unique_ptr<OptionValueInterface> tmp(new MinecraftOptionValue(this))`
               at 0x8068f6..0x80695a and hands it to Options(...) by invisible
               reference, so the ctor owns the very storage of `tmp`.  The copy
               the compiler emits afterwards (`mov 0x3f0(%esp),%eax; test; call
               *0x4(%vptr)`) is the destructor of an already released temporary:
               bionic leaves the stale block untouched, the Windows heap writes
               chunk links into it, and the virtual call jumps into data.  Skip
               the redundant destroy - the object is owned by the Options
               instance from here on. */
            {
                unsigned char *site = (unsigned char *)(uintptr_t)(base + 0x806968u);
                DWORD old = 0;
                if (VirtualProtect(site, 2, PAGE_EXECUTE_READWRITE, &old)) {
                    site[0] = 0xEB;
                    site[1] = 0x0C;
                    VirtualProtect(site, 2, old, &old);
                    FlushInstructionCache(GetCurrentProcess(), site, 2);
                }
            }
            if (getenv("NINE_NO_OPTSLOAD")) {
                nc_hook(handle, "_ZN7Options5_loadEv", (void *)nc_probe_load, 1);
                printf("  opts: Options::_load disabled\n");
                fflush(stdout);
            }
            if (getenv("NINE_NO_OPTSDEF")) {
                nc_hook(handle, "_ZN7Options18_initDefaultValuesEb", (void *)nc_probe_def, 2);
                printf("  opts: _initDefaultValues disabled\n");
                fflush(stdout);
            }
            if (getenv("NINE_PLTDBG")) {
                static const struct { const char *n; unsigned slot; } plt[] = {
                    { "_ZN20MinecraftOptionValueC1EP15MinecraftClient", 0x22fdd60u },
                    { "_ZN7OptionsC1ERKSsbSt10unique_ptrI20OptionValueInterfaceSt14default_deleteIS3_EEb", 0x22fdd64u },
                    { "_ZN11AppPlatform9singletonEv", 0u },
                };
                for (unsigned pi = 0; pi < sizeof(plt) / sizeof(plt[0]); pi++) {
                    void *want = android_dlsym(handle, plt[pi].n);
                    printf("  plt: %s slot=%08x dlsym=%p\n", plt[pi].n,
                           plt[pi].slot ? *(unsigned *)(uintptr_t)(base + plt[pi].slot) : 0u,
                           want);
                }
                fflush(stdout);
            }
            nc_hook(handle, "_ZN8Resource11loadTextureERK16ResourceLocation",
                    (void *)nc_resource_load_texture, 2);
            nc_hook(handle, "_ZN8Resource4loadERK16ResourceLocationRSs",
                    (void *)nc_resource_load, 2);
            if (getenv("NINE_UIDBG")) {
                nc_hook(handle, "_ZN15UIDefRepository12loadDefsListERK16ResourceLocation",
                        (void *)nc_ui_defs_probe, 1);
                nc_hook(handle, "_ZN15UIDefRepository13_addNamespaceERKSs",
                        (void *)nc_ui_probe, 1);
            }
        }
    }
    ok = load(nc_glad_loader);
    printf("  glad: loader returned %d after %d request(s)\n", ok, g_glad_requests);
}

/* The 0.16 library also references three tessellation helpers directly (they
   are undefined imports, so a weak binding leaves a NULL call target). */
static void nc_gl_primitive_bounding_box(void) {
}

void ninecraft_bind_gl_extra(void) {
    add_custom_hook("glPrimitiveBoundingBox", (void *)nc_gl_primitive_bounding_box);
    add_custom_hook("glPrimitiveBoundingBoxEXT", (void *)nc_gl_primitive_bounding_box);
    add_custom_hook("glPrimitiveBoundingBoxOES", (void *)nc_gl_primitive_bounding_box);
}
