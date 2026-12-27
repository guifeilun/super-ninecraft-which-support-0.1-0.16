#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

uintptr_t g_so_base = 0;
uintptr_t g_dbg_so_base = 0;
int g_nc_version_legacy_touch = 0;
static void toggle_touch_option(void);

#ifdef _WIN32
#include <SDL_syswm.h>
#include <windows.h>
#include <tlhelp32.h>
#include <mmsystem.h>
extern struct SDL_Window *_window;
extern int g_ui_w, g_ui_h;

/* The AMD OpenGL driver on this machine dies inside SwapBuffers (Present) as
   soon as the window is mirrored to the Oray virtual display, taking the whole
   process down with an access violation in ntdll.  Reading the finished frame
   back and blitting it with GDI keeps the driver out of the present path, which
   is stable at this resolution (720x480).  Enabled with NINE_PRESENT=soft. */
static int g_sp_state = 0;      /* 0 = not tried, 1 = ok, -1 = unavailable */
static int g_sp_w = 0, g_sp_h = 0;
static HDC g_sp_dc = NULL;
static HBITMAP g_sp_bmp = NULL;
static void *g_sp_bits = NULL;
static BITMAPINFO g_sp_bi;
/* The GDI blit drives user32/gdi32 which live on the process heap; doing it
   from the game's render thread while the UI thread keeps using GDI is a
   plausible source of the heap corruption we chase.  So the pixels are read
   back on the render thread and the blit is handed to the SDL/main thread
   through this flag.  NINE_NOGDI=1 skips the blit entirely (A/B switch). */
static volatile LONG g_sp_pending = 0;
static int g_sp_main_only = -1;

static int sp_main_only(void) {
    if (g_sp_main_only < 0) g_sp_main_only = getenv("NINE_PRESENT_RENDER_THREAD") ? 0 : 1;
    return g_sp_main_only;
}

/* Measured on the RX 570 box: the driver's own SwapBuffers with the swap
   interval at 0 runs for many minutes without a fault, while the GDI read-back
   present (and vsync'ed swapping) dies after 50-250 s.  So the default is the
   plain driver swap with vsync off; NINE_PRESENT=soft brings the read-back
   path back, NINE_VSYNC=1 re-enables the swap interval. */
/* Sub-millisecond wait for the frame pacer.  Sleep()/SDL_Delay() quantise to the
   scheduler tick (up to 15.6 ms), which is useless for pacing a frame that has
   a few milliseconds of slack left.  A high-resolution waitable timer gives
   ~0.5 ms accuracy, and the caller spins the last fraction of a millisecond. */
static void pace_wait_ms(double ms) {
    static HANDLE timer = NULL;
    static int timer_broken = 0;
    LARGE_INTEGER due;
    if (ms <= 0.0) return;
    if (!timer && !timer_broken) {
        timer = CreateWaitableTimerExW(NULL, NULL, 0x00000001 /*HIGH_RESOLUTION*/, 0x1F0003 /*TIMER_ALL_ACCESS*/);
        if (!timer) timer = CreateWaitableTimerW(NULL, FALSE, NULL);
        if (!timer) timer_broken = 1;
    }
    if (!timer) {
        Sleep((DWORD)(ms + 0.5));
        return;
    }
    due.QuadPart = -(LONGLONG)(ms * 10000.0);
    if (!SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE)) {
        timer_broken = 1;
        Sleep((DWORD)(ms + 0.5));
        return;
    }
    WaitForSingleObject(timer, (DWORD)(ms + 100.0));
}

static int soft_present_ready(void) {
    const char *m = getenv("NINE_PRESENT");
    if (m && !strcmp(m, "soft")) return 1;
    return 0;                                  /* default: driver swap */
}

static int soft_present_init(void) {
    SDL_SysWMinfo wi;
    HWND hwnd;
    SDL_VERSION(&wi.version);
    if (!SDL_GetWindowWMInfo(_window, &wi)) return 0;
    hwnd = wi.info.win.window;
    if (!hwnd) return 0;
    g_sp_dc = GetDC(hwnd);
    if (!g_sp_dc) return 0;
    memset(&g_sp_bi, 0, sizeof(g_sp_bi));
    g_sp_bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    g_sp_bi.bmiHeader.biPlanes = 1;
    g_sp_bi.bmiHeader.biBitCount = 32;
    g_sp_bi.bmiHeader.biCompression = BI_RGB;
    g_sp_bi.bmiHeader.biHeight = g_sp_h;      /* positive: bottom-up, like GL */
    g_sp_bi.bmiHeader.biWidth = g_sp_w;
    g_sp_bmp = CreateDIBSection(g_sp_dc, &g_sp_bi, DIB_RGB_COLORS, &g_sp_bits, NULL, 0);
    return g_sp_bmp && g_sp_bits;
}

static void soft_present(void) {
    int dw = g_ui_w > 0 ? g_ui_w : 720;
    int dh = g_ui_h > 0 ? g_ui_h : 480;
    if (g_sp_state == 0) {
        g_sp_w = dw; g_sp_h = dh;
        g_sp_state = soft_present_init() ? 1 : -1;
        printf("present: soft mode %s (%dx%d)\n", g_sp_state > 0 ? "ok" : "unavailable", dw, dh);
        fflush(stdout);
    }
    if (g_sp_state < 0) return;
    if (dw != g_sp_w || dh != g_sp_h) {
        if (g_sp_bmp) { DeleteObject(g_sp_bmp); g_sp_bmp = NULL; }
        g_sp_w = dw; g_sp_h = dh;
        g_sp_bits = NULL;
        g_sp_state = soft_present_init() ? 1 : -1;
        if (g_sp_state < 0) return;
    }
    {
        static int every = -1, tick = 0;
        if (every < 0) {
            const char *e = getenv("NINE_PRESENT_EVERY");
            every = e ? atoi(e) : 1;
            if (every < 1) every = 1;
        }
        if ((tick++ % every) != 0) return;
    }
    gl_read_pixels(0, 0, g_sp_w, g_sp_h, 0x80E1 /*GL_BGRA*/, 0x1401 /*GL_UNSIGNED_BYTE*/, g_sp_bits);
    if (getenv("NINE_NOGDI")) return;
    if (sp_main_only()) { InterlockedExchange(&g_sp_pending, 1); return; }
    if (g_sp_bits) {
        SetDIBitsToDevice(g_sp_dc, 0, 0, g_sp_w, g_sp_h, 0, 0, 0, g_sp_h,
                          g_sp_bits, &g_sp_bi, DIB_RGB_COLORS);
    }
}


/* The AMD driver dies when a display-topology change is pumped through the
   window: the crash stacks run user32 -> cfgmgr32 -> opengl32 -> ntdll and a
   thread with a 16 KB stack.  A display change (the Oray virtual monitor is
   always present) is logged, and by default the message is swallowed so the
   driver is never asked to react to it.  NINE_KEEP_DISPLAYCHANGE=1 keeps the
   old pass-through behaviour for A/B testing. */
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
static WNDPROC g_wnd_origproc = NULL;   /* proc that was on the window when we subclassed */
static WNDPROC g_sdl_proc = NULL;       /* SDL's own proc, captured before the GL driver */
static int g_bypass_driver_proc = -1;

static int bypass_driver_proc(void) {
    if (g_bypass_driver_proc < 0) g_bypass_driver_proc = getenv("NINE_KEEPGLWNDPROC") ? 0 : 1;
    return g_bypass_driver_proc;
}
static int g_keep_dc = -1;

static int keep_displaychange(void) {
    if (g_keep_dc < 0) g_keep_dc = getenv("NINE_KEEP_DISPLAYCHANGE") ? 1 : 0;
    return g_keep_dc;
}

/* Messages that arrive on every frame with the mouse moving are not worth a
   log line; everything else is printed with a timestamp so the last messages
   before a crash can be seen. */
static int quiet_msg(UINT m) {
    switch (m) {
    case WM_MOUSEMOVE: case WM_NCHITTEST: case WM_SETCURSOR: case WM_PAINT:
    case WM_TIMER: case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_MOUSELEAVE:
        return 1;
    default:
        return 0;
    }
}

static int g_wnd_log = -1;
static int wnd_log_on(void) {
    if (g_wnd_log < 0) g_wnd_log = getenv("NINE_LOGMSG") ? 1 : 0;
    return g_wnd_log;
}

static LRESULT CALLBACK ninecraft_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (wnd_log_on() && !quiet_msg(m)) {
        printf("wnd: t=%lu msg=0x%04x w=%x l=%x\n", GetTickCount(), m, (unsigned)w, (unsigned)l);
        fflush(stdout);
    }
    if (m == WM_DISPLAYCHANGE || m == WM_SETTINGCHANGE || m == WM_SYSCOLORCHANGE
        || m == WM_DEVICECHANGE || m == WM_DPICHANGED) {
        printf("wnd: t=%lu msg=0x%04x w=%x l=%x%s\n", GetTickCount(), m, (unsigned)w, (unsigned)l,
               keep_displaychange() ? "" : " (swallowed)");
        fflush(stdout);
        if (!keep_displaychange()) return 0;
    }
    if (bypass_driver_proc() && g_sdl_proc) {
        return CallWindowProcW(g_sdl_proc, h, m, w, l);
    }
    return CallWindowProcW(g_wnd_origproc, h, m, w, l);
}

static void ninecraft_subclass_window(void) {
    SDL_SysWMinfo wi;
    if (getenv("NINE_NOSUBCLASS")) return;
    SDL_VERSION(&wi.version);
    if (!SDL_GetWindowWMInfo(_window, &wi)) return;
    {
        WNDPROC prev = (WNDPROC)SetWindowLongPtrW(wi.info.win.window, GWLP_WNDPROC,
                                                  (LONG_PTR)ninecraft_wndproc);
        if (!g_sdl_proc) {
            g_sdl_proc = prev;
            printf("wnd: subclassed, sdl proc=%p\n", (void *)prev);
        } else {
            printf("wnd: driver proc=%p dropped, going straight to sdl proc=%p\n",
                   (void *)prev, (void *)g_sdl_proc);
        }
        g_wnd_origproc = prev;
    }
    fflush(stdout);
}

static void present_flush(void) {
    if (!g_sp_pending) return;
    InterlockedExchange(&g_sp_pending, 0);
    if (g_sp_state <= 0 || !g_sp_bits) return;
    SetDIBitsToDevice(g_sp_dc, 0, 0, g_sp_w, g_sp_h, 0, 0, 0, g_sp_h,
                      g_sp_bits, &g_sp_bi, DIB_RGB_COLORS);
}

static double g_prof_upd, g_prof_pres, g_prof_audio, g_prof_self, g_prof_pace, g_prof_misc, g_prof_pace_target, g_prof_evt;
/* Tail of the previous frame: everything between its swap and this loop start
   that no other timer covers.  Node: a stall that lands here is invisible. */
static double g_prof_tail;
/* Tail split: after the swap the frame does net_pump, the pacer, the sync/count
   work and the event drain; whichever of these holds the thread for seconds is
   the stall. */
static double g_t_net, g_t_pace, g_t_rest;
static double g_frame_start_ms;
static double g_prof_cpu;
/* Milliseconds from the performance counter: the frame profiler needs to tell
   time spent inside update() from time spent presenting, which is what splits
   "the game is slow" into a fixable cause. */
static double prof_now(void) {
    static double f;
    LARGE_INTEGER c;
    if (!f) { QueryPerformanceFrequency(&c); f = (double)c.QuadPart; }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / f;
}

/* Bumped once per presented frame; the stall probe watches this to know when
   the frame thread has stopped advancing. */
static volatile long g_frame_seq;

/* ProfilerLite::tick(bool) formats its whole scope table with sprintf/strlen and
   pushes it through __android_log_print on a timer: measured 80-130 ms of pure
   string formatting every two seconds, on the frame thread, with the result
   thrown away by the port's own log filter anyway.  Its first byte is a lone
   push ebp (no frame setup; the PIC helper call starts at +4), so replacing
   that byte with a ret turns the whole call into a no-op while the cdecl caller
   still balances the stack.  This is what removes the periodic hitch. */
static void install_prof_kill(void) {
    unsigned char *t;
    DWORD old;
    if (!g_so_base) return;
    t = (unsigned char *)(g_so_base + 0x5cfec0u);
    if (!VirtualProtect(t, 4, PAGE_EXECUTE_READWRITE, &old)) return;
    *t = 0xC3;
    VirtualProtect(t, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), t, 1);
}

/* A function inside the library cannot be called from the host directly: its
   prologue does `call __x86.get_pc_thunk.bx; add $got_delta,%ebx`, and the
   delta is baked for the return address of its own call site.  Calling it from
   the exe therefore leaves ebx pointing at garbage and the first global access
   faults.  This builds a stub *inside* the library's text that performs the
   prologue itself (ebx set to the real GOT) and then jumps past the delta into
   the body.  It lives in the tail of the profiler function killed above. */
/* temporary: report the ESP the engine entry point sees */
void *g_app_init_ptr;
void nc_report_init_entry(int m) { printf("probe: app_init entry esp%%16=%d\n", m); fflush(stdout); }
void __attribute__((naked)) nc_app_init_entry(void) {
    __asm__ volatile(
        "push %ebp \n"
        "mov %esp, %ebp \n"
        "and $-16, %esp \n"
        "sub $8, %esp \n"
        "push 12(%ebp) \n"
        "push 8(%ebp) \n"
        "call *_g_app_init_ptr \n"
        "mov %ebp, %esp \n"
        "pop %ebp \n"
        "ret \n");
}/* Diagnostic: sample the main thread's EIP while the engine initialises.  A
   stalled version shows up as hundreds of samples on the same instruction,
   which names the loop (or the blocking GL call) without a debugger. */
static DWORD g_sample_tid;
static DWORD WINAPI nc_sample_thread(LPVOID unused) {
    extern unsigned int g_so_load_base;
    HANDLE th;
    int i;
    (void)unused;
    th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
                    FALSE, g_sample_tid);
    if (!th) { printf("sample: OpenThread failed %lu\n", (unsigned long)GetLastError()); fflush(stdout); return 0; }
    for (i = 0; i < 60; i++) {
        CONTEXT ctx;
        unsigned eip = 0;
        int ok = 0;
        Sleep(100);
        memset(&ctx, 0, sizeof ctx);
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (SuspendThread(th) != (DWORD)-1) {
            ok = GetThreadContext(th, &ctx) ? 1 : 0;
            eip = (unsigned)ctx.Eip;
            ResumeThread(th);
        }
        if (ok) {
            unsigned off = eip - g_so_load_base;
            printf("sample: eip=so+%06x (%s)\n", off, off < 0x4000000u ? "so" : "host");
            fflush(stdout);
        }
    }
    CloseHandle(th);
    return 0;
}

static void nc_start_sampler(void) {
    if (!getenv("NINE_SAMPLE")) return;
    printf("sample: thread started\n"); fflush(stdout);
    g_sample_tid = GetCurrentThreadId();
    CreateThread(NULL, 0, nc_sample_thread, NULL, 0, NULL);
}
static void *build_ebx_fixup_caller_at(void *cave, unsigned int body_off, unsigned int got_off) {
    unsigned char *c = (unsigned char *)cave;
    DWORD old;
    if (!VirtualProtect(c, 24, PAGE_EXECUTE_READWRITE, &old)) return NULL;
    c[0] = 0x55;                            /* push ebp            */
    c[1] = 0x89; c[2] = 0xe5;               /* mov  esp,ebp        */
    c[3] = 0x57;                            /* push edi            */
    c[4] = 0x56;                            /* push esi            */
    c[5] = 0x53;                            /* push ebx            */
    c[6] = 0xbb;                            /* mov  $got,%ebx      */
    *(unsigned int *)(c + 7) = (unsigned int)(g_so_base + got_off);
    c[11] = 0xe9;                           /* jmp  body           */
    *(int *)(c + 12) = (int)((g_so_base + body_off) - (uintptr_t)(c + 16));
    VirtualProtect(c, 24, old, &old);
    FlushInstructionCache(GetCurrentProcess(), c, 24);
    return c;
}

static void *build_ebx_fixup_caller(unsigned int body_off, unsigned int got_off) {
    return build_ebx_fixup_caller_at((void *)(g_so_base + 0x5cfec2u), body_off, got_off);
}

/* Every Packet subclass's handle() is a 12-byte thunk of the form
   `lea -0x1c(%esp),%esp; mov 0x28(%esp),%eax; ... ; call *N(%edx)`.  Replacing
   the second instruction with a call to a probe (which returns its argument
   untouched, so eax survives) makes it visible which packets the client
   actually dispatches. */
static void *__attribute__((force_align_arg_pointer)) pkt_play_status(void *v) {
    printf("net: dispatch PlayStatus\n"); fflush(stdout); return v;
}
static void *__attribute__((force_align_arg_pointer)) pkt_start_game(void *v) {
    printf("net: dispatch StartGame\n"); fflush(stdout); return v;
}
static void *__attribute__((force_align_arg_pointer)) pkt_login(void *v) {
    printf("net: dispatch Login\n"); fflush(stdout); return v;
}

/* Logs the first bytes of every packet the game hands to RakNet, which is the
   only place where the engine's own (unwrapped) packet ids are visible. */

static int (*g_peer_send)(void *, const char *, int, int, int);

static int __attribute__((force_align_arg_pointer))
peer_send_probe(void *self, const char *data, int len, int reliability, int channel) {
    int result;
    if (data && len > 0) {
        int i, n = len < 12 ? len : 12;
        printf("net: game send len=%d id=0x%02x hex=", len, (unsigned char)data[0]);
        for (i = 0; i < n; i++) printf("%02x", (unsigned char)data[i]);
        printf("\n");
        fflush(stdout);
    }
    result = g_peer_send(self, data, len, reliability, channel);
    return result;
}

/* Patch every relocated slot in the library's read-only data that points at
   `target_off`; returns how many were replaced. */
static int patch_data_pointer(unsigned int target_off, void *fn) {
    unsigned char *p, *start, *end;
    uintptr_t target = g_so_base + target_off;
    DWORD old;
    int hits = 0;
    if (!g_so_base) return 0;
    start = (unsigned char *)(g_so_base + 0xa07e60u);
    end = (unsigned char *)(g_so_base + 0xa7a960u);
    for (p = start; p + 4 <= end; p += 4) {
        if (*(uintptr_t *)p != target) continue;
        if (!VirtualProtect(p, 4, PAGE_EXECUTE_READWRITE, &old)) continue;
        *(void **)p = fn;
        VirtualProtect(p, 4, old, &old);
        hits++;
    }
    return hits;
}

static void install_peer_send_probe(void) {
    void *cave;
    int hits;
    if (!g_so_base || getenv("NINE_NO_SEND")) return;
    cave = build_ebx_fixup_caller_at((void *)(g_so_base + 0x5cff00u), 0x4eb77fu, 0xa798a8u);
    if (!cave) return;
    g_peer_send = (int (*)(void *, const char *, int, int, int))cave;
    hits = patch_data_pointer(0x4eb770u, (void *)peer_send_probe);
    printf("net: game send probe on %d slot(s)\n", hits);
    fflush(stdout);
}

static void hook_rel32(unsigned int site_off, void *fn);

/* RakNetInstance::tick promotes received packets into the game, so everything
   downstream depends on it running.  Probe its first decision instead of
   guessing whether the pump is alive. */
static long g_tick_calls;
void __attribute__((force_align_arg_pointer)) tick_log(void *self) {
    g_tick_calls++;
    if (g_tick_calls <= 3 || (g_tick_calls % 120) == 0) {
        const unsigned char *b = (const unsigned char *)self;
        printf("net: tick #%ld self=%p b24=%u b80=%d b92=%u b93=%u\n", g_tick_calls, self,
               b ? b[0x24] : 0, b ? *(int *)(b + 0x80) : 0, b ? b[0x92] : 0, b ? b[0x93] : 0);
        fflush(stdout);
    }
}

__attribute__((naked)) static void tick_probe(void) {
    __asm__ __volatile__(
        "pushal\n\t"
        "pushl %eax\n\t"
        "call _tick_log\n\t"
        "addl $4, %esp\n\t"
        "popal\n\t"
        "cmpb $0x0, 0x93(%eax)\n\t"
        "ret\n\t");
}

static void install_tick_probe(void) {
    if (!g_so_base || !getenv("NINE_NETDBG")) return;
    hook_rel32(0x578037u, (void *)tick_probe);
    printf("net: tick probe installed\n");
    fflush(stdout);
}

/* runEvents is the only place where packets coming out of RakNet are promoted
   into game packets, so a silent join stall is either "nothing arrives here"
   or "something arrives and is ignored".  Counting the calls separates them.

   It turned out to be the second kind, but worse: while the host screen shows
   its "locating server" progress bar the app stops calling runEvents at all,
   so the ID_CONNECTION_REQUEST_ACCEPTED the server sends just sits in RakNet's
   queue and the join never completes - which is exactly the "connected on the
   wire, stuck at 60 %" symptom.  The pump below remembers the instance and the
   callbacks object, and the frame loop calls runEvents on its behalf whenever
   it has been silent for too long. */
static long g_re_calls;
static long g_mc_upd, g_nh_re;
static long g_net_pumps;
static void *g_net_this, *g_net_cb;
static unsigned int g_net_last_ms;
static unsigned char *g_pump_thunk;

/* push cb / push this / push landing / 4 dummy saved regs / mov $got,%ebx /
   jmp runEvents+0xf, so the engine sees the exact frame its own prologue would
   have built and returns through the landing pad when it is done. */
static void build_pump_thunk(void) {
    unsigned char *c = g_pump_thunk, *p = c, *land = c + 40;
    if (!c || !g_so_base) return;
    *p++ = 0x68; *(unsigned int *)p = (unsigned int)(uintptr_t)g_net_cb; p += 4;
    *p++ = 0x68; *(unsigned int *)p = (unsigned int)(uintptr_t)g_net_this; p += 4;
    *p++ = 0x68; *(unsigned int *)p = (unsigned int)(uintptr_t)land; p += 4;
    *p++ = 0x55; *p++ = 0x57; *p++ = 0x56; *p++ = 0x53;
    *p++ = 0xBB; *(unsigned int *)p = (unsigned int)(g_so_base + 0xa798a8u); p += 4;
    *p++ = 0xE9; *(int *)p = (int)((g_so_base + 0x57a0dfu) - (uintptr_t)(p + 4));
    land[0] = 0x83; land[1] = 0xC4; land[2] = 0x08; land[3] = 0xC3;
    FlushInstructionCache(GetCurrentProcess(), c, 48);
}

void __attribute__((force_align_arg_pointer)) re_log(void *self, void *cb) {
    g_re_calls++;
    if (self && cb && (self != g_net_this || cb != g_net_cb)) {
        g_net_this = self; g_net_cb = cb;
        build_pump_thunk();
        if (getenv("NINE_NETDBG")) {
            printf("net: runEvents captured self=%p cb=%p cb0=%08x\n", self, cb, *(unsigned int *)cb);
            fflush(stdout);
        }
    }
    g_net_last_ms = GetTickCount();
    if (getenv("NINE_NETDBG") && (g_re_calls <= 3 || (g_re_calls % 300) == 0)) {
        printf("net: runEvents #%ld pumps=%ld\n", g_re_calls, g_net_pumps);
        fflush(stdout);
    }
}

/* Read-only snapshot of the connect state.  Minecraft::update has two mutually
   exclusive paths: with a GameSession it calls NetworkHandler::runEvents(cb),
   which parks cb in NetworkHandler+0xb8 for the duration of the call; without
   one it calls runBackgroundEvents(), which never touches +0xb8 - and
   NetworkHandler::onNewOutgoingConnection only forwards the new connection when
   +0xb8 is non-null.  So "connected on the wire but nothing happens" is
   exactly "accept delivered on the background path". */
static void net_state_log(void) {
    extern void *ninecraft_app;
    static unsigned int last_ms;
    unsigned int now = GetTickCount();
    void *mc, *gs, *nh;
    char *c0, *c1;
    if ((unsigned int)(now - last_ms) < 500) return;
    last_ms = now;
    if (!ninecraft_app) return;
    mc = *(void **)((char *)ninecraft_app + 0x60);
    if (!mc) { printf("netstate: mc=null\n"); fflush(stdout); return; }
    gs = *(void **)((char *)mc + 0x40);
    nh = *(void **)((char *)mc + 0x48);
    c0 = nh ? *(char **)((char *)nh + 0xa8) : NULL;
    c1 = nh ? *(char **)((char *)nh + 0xac) : NULL;
    printf("netstate: gs=%p nh=%p cb=%p conns=%d re=%ld pumps=%ld mcu=%ld nhr=%ld\n",
           gs, nh, nh ? *(void **)((char *)nh + 0xb8) : NULL,
           (c0 && c1 && c1 >= c0) ? (int)((c1 - c0) / 0x18) : -1,
           g_re_calls, g_net_pumps, g_mc_upd, g_nh_re);
    fflush(stdout);
}

/* Called once per presented frame: if the engine has not drained RakNet for a
   while, do it for it.  60 ms is well under the time the server waits for the
   first Login, but far above a frame, so during normal play this never fires. */
static void net_pump(void) {
    extern void *ninecraft_app;
    if (!g_net_this || !g_net_cb || !g_pump_thunk) return;
    if (getenv("NINE_NOPUMP")) return;
    /* Only ever assist the *gameplay* callback.  Pumping with the background
       callback makes RakNetInstance::runEvents hand the accept to
       NetworkHandler::onNewOutgoingConnection while +0xb8 is still 0, which
       silently drops it and strands the join on the "locating server" bar.
       With no GameSession the engine already drains RakNet every frame, so the
       safe thing is to stay out of the way and let the packet wait in queue. */
    if (ninecraft_app) {
        void *mc = *(void **)((char *)ninecraft_app + 0x60);
        if (!mc || !*(void **)((char *)mc + 0x40)) return;
    }
    if ((unsigned int)(GetTickCount() - g_net_last_ms) < 60) return;
    g_net_last_ms = GetTickCount();
    g_net_pumps++;
    if (getenv("NINE_NETDBG") && g_net_pumps <= 6) {
        unsigned int vt = *(unsigned int *)g_net_cb;
        printf("net: pump #%ld cb=%p vt=%08x this=%p t44=%02x\n", g_net_pumps, g_net_cb, vt, g_net_this,
               *(unsigned char *)((char *)g_net_this + 0x44));
        fflush(stdout);
    }
    ((void (*)(void))g_pump_thunk)();
}

/* Logs the id byte of every RakNet packet the engine actually dequeues, which
   separates "the socket never yields it" from "the engine ignores it". */
static long g_rx_pkts;

void __attribute__((force_align_arg_pointer)) rx_log(unsigned int id, unsigned int t44) {
    g_rx_pkts++;
    if (g_rx_pkts <= 20 || (g_rx_pkts % 60) == 0 || (id & 0xff) == 0x10) {
        printf("net: rx id=0x%02x n=%ld t44=%02x\n", id & 0xff, g_rx_pkts, t44 & 0xff);
        fflush(stdout);
    }
}

static void install_rx_probe(void) {
    unsigned char *c;
    if (!g_so_base || getenv("NINE_NO_RX")) return;   /* always on: pass-through, shows the accept */
    c = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return;
    c[0] = 0x60;                                        /* pusha            */
    c[1] = 0x0F; c[2] = 0xB6; c[3] = 0x47; c[4] = 0x44; /* movzbl 0x44(%edi),%eax */
    c[5] = 0x50;                                        /* push %eax  t44   */
    c[6] = 0x8B; c[7] = 0x46; c[8] = 0x28;              /* mov 0x28(%esi),%eax */
    c[9] = 0x0F; c[10] = 0xB6; c[11] = 0x00;            /* movzbl (%eax),%eax  */
    c[12] = 0x50;                                       /* push %eax  id    */
    c[13] = 0xE8;                                       /* call rx_log      */
    *(int *)(c + 14) = (int)((uintptr_t)rx_log - (uintptr_t)(c + 18));
    c[18] = 0x83; c[19] = 0xC4; c[20] = 0x08;           /* add  $8,%esp     */
    c[21] = 0x61;                                       /* popa             */
    c[22] = 0x83; c[23] = 0xC4; c[24] = 0x04;           /* add  $4,%esp     */
    c[25] = 0xC7; c[26] = 0x44; c[27] = 0x24; c[28] = 0x0C;
    c[29] = 0x00; c[30] = 0x00; c[31] = 0x00; c[32] = 0x00; /* movl $0,0xc(%esp) */
    c[33] = 0xE9;                                       /* jmp  0x57a16d    */
    *(int *)(c + 34) = (int)((g_so_base + 0x57a16du) - (uintptr_t)(c + 38));
    FlushInstructionCache(GetCurrentProcess(), c, 48);
    hook_rel32(0x57a165u, (void *)c);
    printf("net: rx probe installed\n");
    fflush(stdout);
}

/* Capture stub on RakNetInstance::runEvents entry: records this/callbacks so the
   frame loop can pump on the engine's behalf, then rebuilds the prologue the hook
   consumed and resumes after the function's own PIC setup. */
static void install_net_pump(void) {
    unsigned char *c;
    DWORD old;
    if (!g_so_base) return;
    g_pump_thunk = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    c = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return;
    c[0] = 0x83; c[1] = 0xC4; c[2] = 0x04;              /* add  $4,%esp     */
    c[3] = 0xFF; c[4] = 0x74; c[5] = 0x24; c[6] = 0x08; /* push 8(%esp) cb  */
    c[7] = 0xFF; c[8] = 0x74; c[9] = 0x24; c[10] = 0x08;/* push 8(%esp) this*/
    c[11] = 0xE8;                                       /* call re_log      */
    *(int *)(c + 12) = (int)((uintptr_t)re_log - (uintptr_t)(c + 16));
    c[16] = 0x83; c[17] = 0xC4; c[18] = 0x08;           /* add  $8,%esp     */
    c[19] = 0x55; c[20] = 0x57; c[21] = 0x56; c[22] = 0x53;
    c[23] = 0xBB;                                       /* mov  $got,%ebx   */
    *(unsigned int *)(c + 24) = (unsigned int)(g_so_base + 0xa798a8u);
    c[28] = 0xE9;                                       /* jmp  entry+0xf   */
    *(int *)(c + 29) = (int)((g_so_base + 0x57a0dfu) - (uintptr_t)(c + 33));
    FlushInstructionCache(GetCurrentProcess(), c, 48);
    hook_rel32(0x57a0d0u, (void *)c);
    printf("net: event pump armed\n");
    fflush(stdout);
}

/* Counters only: no arguments, no return value touched.  Minecraft::update is
   the only caller of NetworkHandler::runEvents, so a gap between these two
   numbers says whether the engine skips the network step or never reaches the
   frame body at all. */
static void __attribute__((force_align_arg_pointer)) count_mc_upd(void) { g_mc_upd++; }
static void __attribute__((force_align_arg_pointer)) count_nh_re(void) { g_nh_re++; }

static void *build_count_probe(void (*counter)(void), unsigned int resume_off) {
    unsigned char *c = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE,
                                                     PAGE_EXECUTE_READWRITE);
    if (!c) return NULL;
    c[0] = 0x83; c[1] = 0xC4; c[2] = 0x04;           /* add  $4,%esp     */
    c[3] = 0x60;                                     /* pusha            */
    c[4] = 0xE8;                                     /* call counter     */
    *(int *)(c + 5) = (int)((uintptr_t)counter - (uintptr_t)(c + 9));
    c[9] = 0x61;                                     /* popa             */
    c[10] = 0x55; c[11] = 0x89; c[12] = 0xE5;        /* push %ebp; mov %esp,%ebp */
    c[13] = 0x57;                                    /* push %edi        */
    c[14] = 0x56;                                    /* push %esi        */
    c[15] = 0xE9;                                    /* jmp  resume      */
    *(int *)(c + 16) = (int)((g_so_base + resume_off) - (uintptr_t)(c + 20));
    FlushInstructionCache(GetCurrentProcess(), c, 32);
    return c;
}

static void install_frame_counters(void) {
    void *a, *b;
    if (!g_so_base || getenv("NINE_NO_CNT")) return;
    a = build_count_probe(count_mc_upd, 0x5d5f85u);   /* Minecraft::update      */
    b = build_count_probe(count_nh_re, 0x57aa65u);    /* NetworkHandler::runEvents */
    if (a) hook_rel32(0x5d5f80u, a);
    if (b) hook_rel32(0x57aa60u, b);
    printf("net: frame counters armed\n");
    fflush(stdout);
}

/* NetworkHandler::onNewOutgoingConnection only forwards the accepted connection
   to the game when NetworkHandler+0xb8 (the NetEventCallback that
   NetworkHandler::runEvents parks there) is non-null; with a null callback the
   accept is recorded and silently dropped, which is a join that never sends a
   Login.  This logs that slot exactly when the accept is handled. */
static long g_onnew_calls;

void __attribute__((force_align_arg_pointer)) onnew_log(unsigned int cb) {
    g_onnew_calls++;
    if (getenv("NINE_NETDBG") && g_onnew_calls <= 8) {
        printf("net: onNewOutgoingConnection #%ld cb=%08x slotc=%s\n", g_onnew_calls, cb,
               cb ? "set" : "NULL");
        fflush(stdout);
    }
}

static void install_onnew_probe(void) {
    unsigned char *c;
    if (!g_so_base || getenv("NINE_NO_ONNEW")) return;
    c = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return;
    c[0] = 0x83; c[1] = 0xC4; c[2] = 0x04;           /* add  $4,%esp     */
    c[3] = 0x60;                                     /* pusha            */
    c[4] = 0x8B; c[5] = 0x54; c[6] = 0x24; c[7] = 0x20;   /* mov 0x20(%esp),%edx  this */
    c[8] = 0x8B; c[9] = 0x92; c[10] = 0xB8; c[11] = 0x00; c[12] = 0x00; c[13] = 0x00;
    c[14] = 0x52;                                    /* push %edx        */
    c[15] = 0xE8;                                    /* call onnew_log   */
    *(int *)(c + 16) = (int)((uintptr_t)onnew_log - (uintptr_t)(c + 20));
    c[20] = 0x83; c[21] = 0xC4; c[22] = 0x04;        /* add  $4,%esp     */
    c[23] = 0x61;                                    /* popa             */
    c[24] = 0x55; c[25] = 0x89; c[26] = 0xE5;        /* push %ebp; mov %esp,%ebp */
    c[27] = 0x57; c[28] = 0x56;                      /* push %edi; push %esi     */
    c[29] = 0xE9;                                    /* jmp 0x4f23f5     */
    *(int *)(c + 30) = (int)((g_so_base + 0x4f23f5u) - (uintptr_t)(c + 34));
    FlushInstructionCache(GetCurrentProcess(), c, 40);
    hook_rel32(0x4f23f0u, (void *)c);
    printf("net: outgoing-connection probe armed\n");
    fflush(stdout);
}

/* RakNet::ProcessNetworkPacket is where a datagram finally becomes a packet the
   peer state machine can act on.  Everything upstream (socket, SystemAddress
   lookup) is already proven to work, so a join that never reaches the game has
   to be decided here: log the id byte, the length and the source address of
   every packet RakNet is handed. */
static long g_pnp_calls;
static long g_hsc, g_grs;

void __attribute__((force_align_arg_pointer)) pnp_log(unsigned int *frame) {
    g_pnp_calls++;
    if (g_pnp_calls <= 200) {
        unsigned int len = frame[15], data = frame[14];
        unsigned int ip = frame[10], port = frame[9] >> 16;
        unsigned int id = 0xffff;
        if (data > 0x10000 && data < 0x7fffff00 && len > 0 && len < 2000)
            id = *(unsigned char *)(uintptr_t)data;
        printf("net: pnp#%ld id=%02x len=%u from=%u.%u.%u.%u:%u grs=%ld hsc=%ld\n", g_pnp_calls, id, len,
               ip & 0xff, (ip >> 8) & 0xff, (ip >> 16) & 0xff, (ip >> 24) & 0xff, port, g_grs, g_hsc);
        fflush(stdout);
    }
}

static long g_conn_calls;

void __attribute__((force_align_arg_pointer)) conn_log(unsigned int *frame) {
    g_conn_calls++;
    if (g_conn_calls <= 20) {
        const char *host = (const char *)(uintptr_t)frame[10];
        printf("net: Connect #%ld host=%s port=%u\n", g_conn_calls,
               (host && (uintptr_t)host > 0x10000) ? host : "?", frame[11] & 0xffff);
        fflush(stdout);
    }
}

/* hook_rel32 leaves a `call cave` behind, so [esp] holds site+5 on entry.  Drop
   it first, otherwise the probe would leak four bytes per call and the probed
   function would return to the wrong address.  Then snapshot the registers,
   hand the raw entry frame to logger, restore, rebuild the four pushes and the
   PIC setup the hook consumed, and resume at the body. */
static void *build_frame_probe(void (*logger)(unsigned int *), unsigned int body_off) {
    unsigned char *c;
    c = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return NULL;
    c[0] = 0x83; c[1] = 0xC4; c[2] = 0x04;           /* add  $4,%esp     */
    c[3] = 0x60;                                     /* pusha            */
    c[4] = 0x54;                                     /* push %esp        */
    c[5] = 0xE8;                                     /* call logger      */
    *(int *)(c + 6) = (int)((uintptr_t)logger - (uintptr_t)(c + 10));
    c[10] = 0x83; c[11] = 0xC4; c[12] = 0x04;        /* add  $4,%esp     */
    c[13] = 0x61;                                    /* popa             */
    c[14] = 0x55;                                    /* push %ebp        */
    c[15] = 0x57;                                    /* push %edi        */
    c[16] = 0x56;                                    /* push %esi        */
    c[17] = 0x53;                                    /* push %ebx        */
    c[18] = 0xBB;                                    /* mov  $got,%ebx   */
    *(unsigned int *)(c + 19) = (unsigned int)(g_so_base + 0xa798a8u);
    c[23] = 0xE9;                                    /* jmp  body        */
    *(int *)(c + 24) = (int)((g_so_base + body_off) - (uintptr_t)(c + 28));
    FlushInstructionCache(GetCurrentProcess(), c, 32);
    return c;
}

static void install_conn_probe(void) {
    unsigned char *c;
    if (!g_so_base || !getenv("NINE_NETDBG")) return;
    c = (unsigned char *)build_frame_probe(conn_log, 0x833cafu);
    if (!c) return;
    hook_rel32(0x833ca0u, (void *)c);
    printf("net: Connect probe at %p\n", (void *)c);
    fflush(stdout);
}

static long g_in_calls;

void __attribute__((force_align_arg_pointer)) in_log(unsigned int *frame) {
    (void)frame;
    g_in_calls++;
    if (g_in_calls <= 10) {
        printf("net: onNewIncomingConnection #%ld\n", g_in_calls);
        fflush(stdout);
    }
}

static void install_incoming_probe(void) {
    unsigned char *c;
    if (!g_so_base || !getenv("NINE_NETDBG")) return;
    c = (unsigned char *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!c) return;
    c[0] = 0x83; c[1] = 0xC4; c[2] = 0x04;           /* add  $4,%esp     */
    c[3] = 0x60;                                     /* pusha            */
    c[4] = 0x54;                                     /* push %esp        */
    c[5] = 0xE8;                                     /* call in_log      */
    *(int *)(c + 6) = (int)((uintptr_t)in_log - (uintptr_t)(c + 10));
    c[10] = 0x83; c[11] = 0xC4; c[12] = 0x04;        /* add  $4,%esp     */
    c[13] = 0x61;                                    /* popa             */
    c[14] = 0x55;                                    /* push %ebp        */
    c[15] = 0x89; c[16] = 0xE5;                      /* mov  %esp,%ebp   */
    c[17] = 0x57;                                    /* push %edi        */
    c[18] = 0x56;                                    /* push %esi        */
    c[19] = 0x53;                                    /* push %ebx        */
    c[20] = 0xBB;                                    /* mov  $got,%ebx   */
    *(unsigned int *)(c + 21) = (unsigned int)(g_so_base + 0xa798a8u);
    c[25] = 0xE9;                                    /* jmp  0x4f19a5 (push %ebx) */
    *(int *)(c + 26) = (int)((g_so_base + 0x4f19a5u) - (uintptr_t)(c + 30));
    FlushInstructionCache(GetCurrentProcess(), c, 32);
    hook_rel32(0x4f19a0u, (void *)c);
    printf("net: incoming probe at %p\n", (void *)c);
    fflush(stdout);
}

void __attribute__((force_align_arg_pointer)) hsc_log(unsigned int *frame) { (void)frame; g_hsc++; }
void __attribute__((force_align_arg_pointer)) grs_log(unsigned int *frame) { (void)frame; g_grs++; }

static void install_rx_chain_probes(void) {
    unsigned char *a, *b;
    if (!g_so_base || !getenv("NINE_NETDBG")) return;
    a = (unsigned char *)build_frame_probe(hsc_log, 0x84c1ffu);
    b = (unsigned char *)build_frame_probe(grs_log, 0x82ff3fu);
    if (a) hook_rel32(0x84c1f0u, (void *)a);
    if (b) hook_rel32(0x82ff30u, (void *)b);
    printf("net: rx chain probes installed\n");
    fflush(stdout);
}

static void install_pnp_probe(void) {
    unsigned char *c;
    if (!g_so_base || !getenv("NINE_NETDBG")) return;
    c = (unsigned char *)build_frame_probe(pnp_log, 0x83921fu);
    if (!c) return;
    hook_rel32(0x839210u, (void *)c);
    printf("net: pnp probe cave=%p\n", (void *)c);
    fflush(stdout);
}

static void install_packet_dispatch_probes(void) {    if (!g_so_base || !getenv("NINE_NETDBG")) return;
    hook_rel32(0x4e10c4u, (void *)pkt_play_status);   /* PlayStatusPacket::handle  */
    hook_rel32(0x4e13c4u, (void *)pkt_start_game);    /* StartGamePacket::handle   */
    hook_rel32(0x3901b4u, (void *)pkt_login);         /* LoginPacket::handle       */
    printf("net: packet dispatch probes installed\n");
    fflush(stdout);
}

/* RakNet::Connect is what actually opens the connection; connect() turns its
   return value into a bool and nothing else looks at it, so a silent failure
   here is invisible unless it is traced. */
static int (*g_rak_connect)(void *, const char *, unsigned short, const char *, int, void *, unsigned, unsigned, unsigned, unsigned);

static int __attribute__((force_align_arg_pointer))
rak_connect_probe(void *self, const char *host, unsigned short port, const char *bind_host, int a,
                  void *key, unsigned b, unsigned c, unsigned d, unsigned e) {
    int result = g_rak_connect(self, host, port, bind_host, a, key, b, c, d, e);
    if (getenv("NINE_NETDBG")) {
        printf("net: RakPeer::Connect(host=\"%s\", port=%u) -> %d\n", host ? host : "(null)", port, result);
        fflush(stdout);
    }
    return result;
}

static int (*g_startup_ifneeded)(void *, unsigned short, int);

static void (*g_allow_mig)(void *, int);

static int __attribute__((force_align_arg_pointer))
startup_call_probe(void *self, unsigned short port, int max_conn) {
    /* --- experiment: the client starts RakPeer as a 4-slot LAN server, so the
       remote server's accept arrives while we are in server mode and is treated
       as an incoming connection (we answer ID_NEW_INCOMING_CONNECTION) instead
       of completing our outgoing one.  Force client-only mode and see if the
       join registers. --- */
    if (getenv("NINE_MAX0")) max_conn = 0;
    int result = g_startup_ifneeded(self, port, max_conn);
    /* Port 19132 is also the LAN port of every other MCPE build on the machine
       (the 0.6.1 port, a second client, a dedicated server).  When somebody else
       already holds it the bind fails, _startupIfNeeded reports an error, the
       caller gives up and the join dies at "locating server" with no traffic at
       all.  Retry on an ephemeral port: we only ever act as a client here, so a
       random local port is just as good. */
    if (result != 0 && port != 0) {
        int retry = g_startup_ifneeded(self, 0, max_conn > 0 ? max_conn : 4);
        if (getenv("NINE_NETDBG")) {
            printf("net: startup fallback port %u -> 0 (%d) result=%d\n", port, retry, result);
            fflush(stdout);
        }
        if (retry == 0) result = 0;
    }
    /* The server sees us on a NAT'd address, so the address it echoes back in
       ID_CONNECTION_REQUEST_ACCEPTED never matches the local socket.  RakNet
       drops such an accept unless connection-response IP migration is allowed,
       which would look exactly like "connected on the wire, never connected in
       the game".  Let it through and see if the join completes. */
    if (getenv("NINE_MIG") && result == 0 && g_allow_mig) {
        void *peer = self ? *(void **)((char *)self + 0x28) : NULL;
        if (peer) {
            g_allow_mig(peer, 1);
            if (getenv("NINE_NETDBG")) { printf("net: AllowConnectionResponseIPMigration(peer=%p,1)\n", peer); fflush(stdout); }
        }
    }
    if (getenv("NINE_NETDBG")) {
        void *peer = self ? *(void **)((char *)self + 0x28) : NULL;
        unsigned int active = 0;
        unsigned int ra = (unsigned int)(uintptr_t)__builtin_return_address(0);
        unsigned int nplug = 0, plug0 = 0;
        if (peer) { nplug = *(unsigned int *)((char *)peer + 0x290); plug0 = *(unsigned int *)((char *)peer + 0x28c); }
        printf("net: _startupIfNeeded(peer=%p, port=%u, max=%d) -> %d site=0x%x plug=%u/%08x\n", peer, port,
               max_conn, result, (unsigned int)(ra - (unsigned int)g_so_base - 5u), nplug, plug0);
        fflush(stdout);
        (void)active;
    }
    return result;
}

static void hook_rel32(unsigned int site_off, void *fn) {
    unsigned char *site = (unsigned char *)(g_so_base + site_off);
    DWORD old;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE8;
    *(int *)(site + 1) = (int)((uintptr_t)fn - (uintptr_t)(site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
}

static void hook_jmp32(unsigned int site_off, void *fn) {
    unsigned char *site = (unsigned char *)(g_so_base + site_off);
    DWORD old;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)((uintptr_t)fn - (uintptr_t)(site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
}

static int __attribute__((force_align_arg_pointer)) ping_skip(void) { return 0; }

/* RakNetInstance::connect() silently gives up when _startupIfNeeded() reports a
   failure, so a join attempt dies with no socket traffic and no error.  Both
   callers of _startupIfNeeded (connect at 0x538152, pingHost at 0x5383b1) are
   routed through a probe so the StartupResult code becomes visible. */
static void install_rakpeer_startup_probe(void) {
    void *cave;
    DWORD old;
    if (!g_so_base || getenv("NINE_NO_STARTUP")) return;
    cave = build_ebx_fixup_caller(0x537931u, 0xa798a8u);
    if (!cave) return;
    g_startup_ifneeded = (int (*)(void *, unsigned short, int))cave;
    hook_rel32(0x538152u, (void *)startup_call_probe);   /* RakNetInstance::connect */
    hook_rel32(0x5383b1u, (void *)startup_call_probe);   /* RakNetInstance::pingHost */
    hook_rel32(0x53806eu, (void *)startup_call_probe);   /* RakNetInstance::host */
    /* RakPeer vtable slot 0x34 (Connect); the table sits at +0xa76108.  Needs a
       spare code cave next to the library, so it stays behind its own switch. */
    if (!getenv("NINE_RAKCONN")) goto done;
    cave = (void *)(g_so_base + 0x5cfee0u);
    build_ebx_fixup_caller_at(cave, 0x833cafu, 0xa798a8u);
    g_rak_connect = (int (*)(void *, const char *, unsigned short, const char *, int, void *, unsigned, unsigned, unsigned, unsigned))cave;
    {
        unsigned char *slot = (unsigned char *)(g_so_base + 0xa7613cu);
        if (VirtualProtect(slot, 4, PAGE_EXECUTE_READWRITE, &old)) {
            *(void **)slot = (void *)rak_connect_probe;
            VirtualProtect(slot, 4, old, &old);
        }
    }
    printf("net: startup probe hooked\n");
    fflush(stdout);
done:
    {
        void *cave2 = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        if (cave2) {                       /* mov $got,%ebx ; jmp fn -- callable from C */
            unsigned char *c = (unsigned char *)cave2;
            c[0] = 0xBB;
            *(unsigned int *)(c + 1) = (unsigned int)(g_so_base + 0xa798a8u);
            c[5] = 0xE9;
            *(int *)(c + 6) = (int)((g_so_base + 0x82c9c0u) - (uintptr_t)(c + 10));
            FlushInstructionCache(GetCurrentProcess(), c, 16);
            g_allow_mig = (void (*)(void *, int))cave2;
        }
    }
}

/* LevelRenderer::_scheduleChunkBuild has two paths: with the renderer's
   "immediate" flag set it calls _buildImmediate and the whole mesh is rebuilt on
   the spot, otherwise the chunk is queued and _tryRebuild picks it up on a later
   frame.  The flag is set by every block edit, so a placement costs a full
   section rebuild (~15 ms) and a TNT chain - dozens of block writes in one tick -
   costs dozens of them back to back: that is the freeze on ignition, and it is
   also why placing blocks quickly feels laggy.  Forcing the queue path lets all
   the writes of one tick collapse into one rebuild per chunk on the next frame,
   which is what the phone builds effectively got because their frame was long
   enough to absorb it.  The branch is `je +0x29` right after the flag test
   (`cmpb $0,0x1c0(%esi)`), so flipping 0x74 to 0xeb makes it unconditional. */
/* Every frame the visibility pass walks all visible chunks and calls
   LevelRenderer::_tryRebuild on each.  A clean chunk returns immediately, but a
   TNT chain dirties dozens of sections in one tick and every one of them is
   rebuilt inside that same walk, so the frame grows with the blast size.  The
   call site at 0x59524e passes its arguments through the caller's reserved
   slots, so replacing the call with a jump to a stub that counts down a
   per-frame budget skips the surplus without touching the stack. */
static int g_rebuild_budget = -1;
static void install_rebuild_budget(void) {
    unsigned char *stub, *site;
    DWORD old;
    int i = 0, rel;
    if (!g_so_base) return;
    if (getenv("NINE_NORBUDGET")) return;
    stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[i++] = 0xA1; *(int *)(stub + i) = (int)(intptr_t)&g_rebuild_budget; i += 4;
    stub[i++] = 0x85; stub[i++] = 0xC0;
    stub[i++] = 0x7E; stub[i++] = 0x0C;
    stub[i++] = 0xFF; stub[i++] = 0x0D; *(int *)(stub + i) = (int)(intptr_t)&g_rebuild_budget; i += 4;
    stub[i++] = 0x58;
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + 0x594830u) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;
    stub[i++] = 0x58;
    stub[i++] = 0xC3;
    site = (unsigned char *)(g_so_base + 0x59524eu);
    if (*site != 0xE8) return;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    rel = (int)(stub - (site + 5));
    site[0] = 0xE9;
    *(int *)(site + 1) = rel;
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
}

/* DBChunkStorage::waitDiscardFinished flushes its pending WriteBatch and then
   calls BackgroundWorker::sync() on every discard worker, i.e. the frame thread
   sits and waits for the chunk saving to finish.  A sampling run during world
   load put the main thread there almost every sample, and the frame that paid
   for it showed upd=280ms - that is the "lag right after the world opens" and
   the TNT freeze as well, because every changed chunk gets discarded and saved
   this way.
   The write itself stays (dropping it would lose blocks); only the wait is cut,
   because the worker already owns both the task and the chunk it is writing, so
   skipping the join cannot free anything out from under it.  The branch at
   0x7dd8f4 (je past the sync loop) becomes unconditional. */
/* The join has to stay valid while the storage object is alive, because the
   queued write task captured `this`.  So the wait is skipped only while the
   world runs, and switched back on the moment the destructor starts draining
   its workers (0x7dd990 is that drain loop, patched to raise g_dtor_flag).
   From then on every wait is a real one - a world teardown never races. */
static volatile int g_dtor_flag = 0;
static volatile int g_imm_budget = 1;
/* Light propagation is the one thing every block write drags along.  A hand
   edit needs it; a blast rewriting hundreds of blocks in one tick calls it
   hundreds of times, and each call can walk a whole section.  Capping it per
   frame is what keeps an explosion from eating the tick. */
static volatile int g_light_budget = 8;

/* Explosion particles are the single most expensive part of a blast: measured
   with the same world restored before every run, 40 charges r=6 cost 12.5 s
   with particles and 2.5 s without, i.e. four fifths of the freeze is
   Level::addParticle.  One blast asks for roughly one particle per destroyed
   block (hundreds), and forty at once ask for tens of thousands in a single
   frame - each one allocating an object and then ticking for the rest of its
   life.  Hand building never comes near the cap, so give the spawner a
   per-frame budget and let the surplus go: the picture loses a few of the
   thousands of smoke puffs, the frame keeps its budget. */
static volatile int g_particle_left = 0;
static int g_particle_max = 0;   /* 0 = no cap; NINE_PARTBUDGET=<n> turns it on */
static volatile int g_discard_tick = 0;
static int g_discard_period = 12;

static void install_discard_nowait(void) {
    unsigned char *stub, *site;
    DWORD old;
    int i, rel;
    if (!g_so_base) return;
    if (getenv("NINE_DISCARDNOWAIT") == NULL) return;

    /* Never syncing at all lets the save queue grow without bound, so the wait is
       traded for a lighter one: the frame only joins when teardown demands it. */
    stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    i = 0;
    stub[i++] = 0x80; stub[i++] = 0x3D;                     /* cmp byte [g_dtor_flag],0 */
    *(int *)(stub + i) = (int)(intptr_t)&g_dtor_flag; i += 4;
    stub[i++] = 0x00;
    stub[i++] = 0x74; stub[i++] = 0x0C;                     /* je -> return */
    stub[i++] = 0xC7; stub[i++] = 0x04; stub[i++] = 0x24;   /* movl $1,(%esp) */
    stub[i++] = 0x01; stub[i++] = 0x00; stub[i++] = 0x00; stub[i++] = 0x00;
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + 0x7dd8e8u) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + 0x7dd911u) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;

    site = (unsigned char *)(g_so_base + 0x7dd8e1u);
    if (site[0] != 0xC7 || site[1] != 0x04 || site[2] != 0x24) return;
    if (!VirtualProtect(site, 7, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    site[5] = 0x90; site[6] = 0x90;
    VirtualProtect(site, 7, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 7);

    /* stub2: destructor drain loop -> raise the flag, then redo the 5 bytes */
    stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    i = 0;
    stub[i++] = 0xC6; stub[i++] = 0x05; *(int *)(stub + i) = (int)(intptr_t)&g_dtor_flag; i += 4;
    stub[i++] = 0x01;
    stub[i++] = 0x8B; stub[i++] = 0x06;
    stub[i++] = 0x83; stub[i++] = 0xC6; stub[i++] = 0x04;
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + 0x7dd995u) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;

    site = (unsigned char *)(g_so_base + 0x7dd990u);
    if (site[0] != 0x8B || site[1] != 0x06 || site[2] != 0x83) return;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
}

static void install_chunk_queue_patch(void) {
    unsigned char *t;
    DWORD old;
    if (!g_so_base) return;
    if (getenv("NINE_NOCHUNKQ")) return;
    /* Forcing 0x59464d used to look like a win because it removed the queue
       hop, but it is the opposite: it turns every dirty chunk into a build on
       the calling (frame) thread, and with a long view distance that is the
       per-frame update cost.  Measured with it on: frame 24-25ms / upd 15-21ms;
       with it left alone: frame 16.82ms / upd 7.3ms, same world, same spot. */
    /* _tryRebuild has a second, hotter door to the same synchronous build:
       when RenderChunk::hasImmediateChange() is true it calls _buildImmediate
       directly (jne at 0x5948c5), so every block edit still rebuilt its section
       on the spot no matter what _scheduleChunkBuild did.  Editing a block sets
       that flag, which is why a fast series of placements lagged and why one TNT
       chain - dozens of setBlock calls in a single tick - froze the frame: the
       cost is per block write, not per frame.  Nop the branch so an "immediate"
       change is treated like any other dirty chunk and lands in the build queue,
       where the writes of one tick collapse into one rebuild per chunk. */
    /* A single block edit must rebuild its chunk on the spot or the block shows
       up late, but a TNT chain wants the same for every chunk it touches and
       that is the freeze.  One immediate rebuild per frame is exactly enough
       for hand building and collapses a blast into the normal queue. */
    t = (unsigned char *)(g_so_base + 0x5948c5u);
    if (t[0] == 0x90 && t[1] == 0x90) {
        if (VirtualProtect(t, 6, PAGE_EXECUTE_READWRITE, &old)) {
            t[0] = 0x0F; t[1] = 0x85; t[2] = 0xED; t[3] = 0x00; t[4] = 0x00; t[5] = 0x00;
            VirtualProtect(t, 6, old, &old);
            FlushInstructionCache(GetCurrentProcess(), t, 6);
        }
    }
    {
        unsigned char *stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        int i, rel;
        if (!stub) return;
        i = 0;
        stub[i++] = 0xA1; *(int *)(stub + i) = (int)(intptr_t)&g_imm_budget; i += 4;
        stub[i++] = 0x85; stub[i++] = 0xC0;
        stub[i++] = 0x7E; stub[i++] = 0x12;                 /* jle -> ret */
        stub[i++] = 0xFF; stub[i++] = 0x0D; *(int *)(stub + i) = (int)(intptr_t)&g_imm_budget; i += 4;
        stub[i++] = 0x55;
        stub[i++] = 0x89; stub[i++] = 0xE5;
        stub[i++] = 0x57;                                   /* push edi */
        stub[i++] = 0x8D; stub[i++] = 0x7D; stub[i++] = 0xD8; /* lea -0x28(%ebp),%edi */
        stub[i++] = 0xE9;
        rel = (int)((g_so_base + 0x594537u) - (intptr_t)(stub + i + 4));
        *(int *)(stub + i) = rel; i += 4;
        stub[i++] = 0xC3;
        t = (unsigned char *)(g_so_base + 0x594530u);
        if (t[0] != 0x55 || t[1] != 0x89 || t[2] != 0xE5) return;
        if (!VirtualProtect(t, 5, PAGE_EXECUTE_READWRITE, &old)) return;
        t[0] = 0xE9;
        *(int *)(t + 1) = (int)(stub - (t + 5));
        VirtualProtect(t, 5, old, &old);
        FlushInstructionCache(GetCurrentProcess(), t, 5);
    }
    printf("so: chunk build queue forced (0x59464d,0x5948c5)\n");
    fflush(stdout);
}

/* Level::runLightUpdates keeps a small list of pending LightUpdate regions.  A
   write that lands close to a region already in the list is folded into it
   (LightUpdate::expandIfCloseEnough); a write that does not only allocates a
   fresh region - and then this branch decides the important half: if the
   level's pending-execution counter is non-zero the region is flood filled
   right here, on the calling thread, via LightUpdate::updateFast.  If the
   counter is zero the region is merely pushed onto the list and drained by the
   level tick.

   That is the difference between 0.11.1 and 0.14.3.  Both build the same list
   (limit 5 regions, the same 0x4e21f stack cap, the same merge-by-proximity),
   but 0.11.1 reaches the queued side far more often, so a blast that rewrites
   a few hundred blocks in one tick paid for one flood fill over a merged
   region instead of one per block.  Nop the branch so a new region is never
   filled inline: block writes only ever enqueue, and the deferred regions are
   drained on the level tick.  One block placement still lights correctly, it
   just costs a queue push instead of a section walk. */
static int g_light_on = 1;
static int g_particle_on = 1;
static int g_sound_on = 1;
static int g_area_on = 1;
static unsigned int g_gate_count[8];
static const char *g_gate_name[8];
static int g_gate_slots;
static int g_heapcheck = 0;   /* set from NINE_HEAPCHECK in main() */
static void install_gate(unsigned int off, int ncopy, int *flag, const char *name);
static void install_call_timer(unsigned int site_off, unsigned int target_off, const char *name);

/* Log the first arguments of an engine function without disturbing it: save
   every register, hand the first three stack arguments to audit_show(), then
   replay the overwritten prologue exactly like install_gate does. */
static void audit_show(void *self, void *name, void *item) {
    static int shown;
    char buf[96];
    unsigned char *p = (unsigned char *)name;
    unsigned int i, size = 0;
    (void)self; (void)item;
    buf[0] = 0;
    if (shown >= 40) return;
    if (p) {
        unsigned char *d = *(unsigned char **)p;
        size = *(unsigned int *)(p + 4);
        if (d && size > 0 && size < 80) {
            for (i = 0; i < size; i++) buf[i] = (char)d[i];
            buf[size] = 0;
        }
    }
    printf("audit: call#%u name='%s' size=%u\n", ++shown, buf, size);
    fflush(stdout);
}
static void install_log_stub(unsigned int off, int ncopy, const char *name);

/* Level::playSound(pos, name, volume, pitch) is the only in-world audio entry,
   and on the FMOD listener its virtual call ends in an empty base stub, so
   blasts come out silent.  This stub keeps the original call and additionally
   hands the few events the engine drops to the software mixer. */
extern void ninecraft_play_explosion(float x, float y, float z, float volume);
static void level_sound_hook(const void *pos, const void *name, int volbits) {
    const unsigned char *p = (const unsigned char *)name;
    float vol;
    static int seen;
    if (!p) return;
    memcpy(&vol, &volbits, 4);
    {
        const unsigned char *d = *(const unsigned char **)p;
        unsigned int n = *(const unsigned int *)(p + 4);
        const float *v = (const float *)pos;
        if (!d || n == 0 || n > 64) return;
        /* The hook runs on the engine's own stack frame: never trust the
           pointer without probing it first. */
        if (IsBadReadPtr(d, n)) return;
        if (v && IsBadReadPtr(v, 12)) v = NULL;
        if (seen < 6) {
            char buf[80];
            unsigned int i;
            for (i = 0; i < n && i < 79; i++) buf[i] = (char)d[i];
            buf[i] = 0;
            printf("snd: playSound name='%s' vol=%.2f pos=%.1f,%.1f,%.1f\n", buf, vol,
                   v ? v[0] : 0.0f, v ? v[1] : 0.0f, v ? v[2] : 0.0f);
            fflush(stdout);
            seen++;
        }
        if (n >= 7 && memcmp(d + n - 7, "explode", 7) != 0) return;
        if (n >= 7 && memcmp(d + n - 7, "explode", 7) == 0 && v)
            ninecraft_play_explosion(v[0], v[1], v[2], vol > 0.0f ? vol : 1.0f);
    }
}
static void install_play_hook(unsigned int off);
static void install_particle_budget(void);

static void install_light_queue_only(void) {
    unsigned char *t;
    DWORD old;
    if (!g_so_base) return;
    /* Off by default: the stock branch is measurably cheaper (135ms per blast
       measured over the queued path's ~290ms) and the crash that once made the
       queued path look necessary was ours, not the engine's - the gate stub had
       been written over the first byte of a `call` in this very function.  The
       patch is kept behind NINE_LIGHTQUEUE for experiments. */
    if (!getenv("NINE_LIGHTQUEUE")) goto gates;
    t = (unsigned char *)(g_so_base + 0x6d19a7u);
    if (t[0] != 0x75 || t[1] != 0x77) return;
    if (!VirtualProtect(t, 2, PAGE_EXECUTE_READWRITE, &old)) return;
    t[0] = 0x90;
    t[1] = 0x90;
    VirtualProtect(t, 2, old, &old);
    FlushInstructionCache(GetCurrentProcess(), t, 2);
    printf("so: light updates always queued (0x6d19a7)\n");
    fflush(stdout);
    /* Diagnosis knob: pretend the dimension always has a ceiling, which is
       exactly what the Nether does, so the sky-light layer is never walked.
       The overworld behaves like the Nether for lighting - a blast then costs
       only the block-light pass. */
    if (getenv("NINE_NOSKYLIGHT")) {
        t = (unsigned char *)(g_so_base + 0x6d180du);
        if (t[0] == 0x74 && t[1] == 0x10 && VirtualProtect(t, 2, PAGE_EXECUTE_READWRITE, &old)) {
            t[0] = 0x90;
            t[1] = 0x90;
            VirtualProtect(t, 2, old, &old);
            FlushInstructionCache(GetCurrentProcess(), t, 2);
            printf("so: sky light updates disabled (0x6d180d)\n");
            fflush(stdout);
        }
    }
gates:
    /* Diagnosis gates.  These have to be flippable inside one session: the
       cost of a blast swings by 3x between runs because the terrain under it
       differs, so comparing two processes tells you nothing.  Each gate is a
       stub at the function entry that either returns immediately or replays
       the instructions it overwrote and jumps back in. */
    install_gate(0x6d17e0u, 9, &g_light_on, "runLightUpdates");
    { const char *pb = getenv("NINE_PARTBUDGET"); if (pb) { g_particle_max = atoi(pb); g_particle_left = g_particle_max; } }
    if (g_particle_max > 0) install_particle_budget();
    else install_gate(0x681310u, 5, &g_particle_on, "addParticle");
    /* The forwarder stays off by default: on a blast the engine's own chain is
       a no-op, but it also fires on every other Level::playSound call, and
       playing a second copy of a clip the engine already started beats against
       the first one.  Enabled only for A/B listening with NINE_SNDHOOK. */
    if (getenv("NINE_SNDHOOK")) install_play_hook(0x680970u);
    install_gate(0x675740u, 5, &g_area_on, "fireAreaChanged");
    if (getenv("NINE_AUDIT")) {
        /* Where does an in-world sound die?  Log the lookup name the engine asks
           for, so "no sound" can be told apart from "the asset key is wrong". */
        install_log_stub(0x29a550u, 9, "SoundRepository::get");
    }
    if (getenv("NINE_NOLIGHT")) g_light_on = 0;
    if (getenv("NINE_NOPARTICLE")) g_particle_on = 0;
    /* install_call_timer is kept for reference only: redirecting a `call` into a
       stub breaks every PIC function, because libminecraftpe recovers its GOT
       base from the return address of `call __x86.get_pc_thunk.bx`.  Calling the
       same function from a stub makes the callee compute a GOT base inside the
       stub page and it corrupts the heap on its first global write. */
}

static void install_play_hook(unsigned int off) {
    unsigned char *site = (unsigned char *)(g_so_base + off);
    unsigned char *stub;
    DWORD old;
    int i = 0, rel, ncopy = 5;
    if (!g_so_base) return;
    stub = (unsigned char *)VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[i++] = 0x60;                                                      /* pushal */
    /* Stack args: [esp+4]=this, +8=pos, +12=name, +16=volume, +20=pitch. */
    stub[i++] = 0x8B; stub[i++] = 0x44; stub[i++] = 0x24; stub[i++] = 0x28; /* pos  = E+8  */
    stub[i++] = 0x50;
    stub[i++] = 0x8B; stub[i++] = 0x44; stub[i++] = 0x24; stub[i++] = 0x30; /* name = E+12 */
    stub[i++] = 0x50;
    stub[i++] = 0x8B; stub[i++] = 0x44; stub[i++] = 0x24; stub[i++] = 0x38; /* vol  = E+16 */
    stub[i++] = 0x50;
    stub[i++] = 0xB8;
    *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)level_sound_hook;
    i += 4;
    stub[i++] = 0xFF; stub[i++] = 0xD0;
    stub[i++] = 0x83; stub[i++] = 0xC4; stub[i++] = 0x0C;
    stub[i++] = 0x61;                                                      /* popal */
    for (rel = 0; rel < ncopy; ++rel) stub[i++] = site[rel];
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + off + ncopy) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel;
    i += 4;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return;
    }
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("so: play hook at 0x%x\n", off);
    fflush(stdout);
}

static void install_log_stub(unsigned int off, int ncopy, const char *name) {
    unsigned char *site = (unsigned char *)(g_so_base + off);
    unsigned char *stub;
    DWORD old;
    int i = 0, rel;
    if (!g_so_base) return;
    stub = (unsigned char *)VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[i++] = 0x60;                                  /* pushal */
    stub[i++] = 0x8B; stub[i++] = 0x44; stub[i++] = 0x24; stub[i++] = 0x24;  /* mov 0x24(%esp),%eax  this */
    stub[i++] = 0x50;                                  /* push %eax */
    stub[i++] = 0x8B; stub[i++] = 0x44; stub[i++] = 0x24; stub[i++] = 0x2C;  /* mov 0x2c(%esp),%eax  arg1 */
    stub[i++] = 0x50;
    stub[i++] = 0x8B; stub[i++] = 0x44; stub[i++] = 0x24; stub[i++] = 0x34;  /* mov 0x34(%esp),%eax  arg2 */
    stub[i++] = 0x50;
    stub[i++] = 0xB8;                                  /* mov $audit_show,%eax */
    *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)audit_show;
    i += 4;
    stub[i++] = 0xFF; stub[i++] = 0xD0;                /* call *%eax */
    stub[i++] = 0x83; stub[i++] = 0xC4; stub[i++] = 0x0C;  /* add $12,%esp */
    stub[i++] = 0x61;                                  /* popal */
    for (rel = 0; rel < ncopy; ++rel) {
        if (site[rel] == 0xE8 && rel + 5 == ncopy) {
            stub[i++] = 0xBB;
            *(unsigned int *)(stub + i) = (unsigned int)(g_so_base + off + ncopy);
            i += 4;
            rel += 4;
        } else {
            stub[i++] = site[rel];
        }
    }
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + off + ncopy) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel;
    i += 4;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return;
    }
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("so: logstub %s at 0x%x (copy %d)\n", name, off, ncopy);
    fflush(stdout);
}

/* Call-site timer.  A `call rel32` is replaced by a call into a generated stub
   that times the real callee and jumps back to the next instruction.  The
   arguments stay untouched on the stack (pushal only pushes), so this works for
   any cdecl/thiscall callee whose return value is unused - which covers every
   void constructor and setup function we care to attribute. */
static double g_ct_t0;
static unsigned g_ct_ret;
static const char *g_ct_name;
/* force_align_arg_pointer: these are entered from a hand-written stub whose
   ESP is 4 mod 16, and GCC emits movaps in the prologue of anything that
   allocates more than a few bytes - without the realignment the very first
   timed call takes an access violation. */
__attribute__((force_align_arg_pointer)) static void ct_begin(void) { g_ct_t0 = prof_now(); }
__attribute__((force_align_arg_pointer)) static void ct_end(void) {
    double d = prof_now() - g_ct_t0;
    if (d > 3.0) { printf("ct: %s %.1fms\n", g_ct_name ? g_ct_name : "?", d); fflush(stdout); }
}
static void install_call_timer(unsigned int site_off, unsigned int target_off, const char *name) {
    unsigned char *site = (unsigned char *)(g_so_base + site_off);
    unsigned char *target = (unsigned char *)(g_so_base + target_off);
    unsigned char *stub;
    DWORD old;
    int i = 0, rel;
    if (!g_so_base) return;
    if (site[0] != 0xE8) { printf("ct: site %x is not a call\n", site_off); fflush(stdout); return; }
    stub = (unsigned char *)VirtualAlloc(NULL, 128, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    stub[i++] = 0x60;                                  /* pushal */
    stub[i++] = 0x9C;                                  /* pushfd */
    stub[i++] = 0xB8; *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)ct_begin; i += 4;
    stub[i++] = 0xFF; stub[i++] = 0xD0;                 /* call eax */
    stub[i++] = 0x9D;                                  /* popfd */
    stub[i++] = 0x61;                                  /* popal */
    stub[i++] = 0xE8;                                   /* call target */
    rel = (int)(target - (stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;
    stub[i++] = 0x60;
    stub[i++] = 0x9C;
    /* The callee's result has to survive the bookkeeping: some of these return
       a value the caller tests (a guard flag, a pointer), and clobbering eax
       here silently skips the work instead of timing it. */
    stub[i++] = 0xA3;                                   /* mov eax, [g_ct_ret] */
    *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)&g_ct_ret; i += 4;
    stub[i++] = 0x68;                                   /* push name */
    *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)name; i += 4;
    stub[i++] = 0x8F; stub[i++] = 0x05;                 /* pop [g_ct_name] */
    *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)&g_ct_name; i += 4;
    stub[i++] = 0xB8; *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)ct_end; i += 4;
    stub[i++] = 0xFF; stub[i++] = 0xD0;                 /* call eax */
    stub[i++] = 0x9D;
    stub[i++] = 0x61;
    stub[i++] = 0xA1;                                   /* mov eax, [g_ct_ret] */
    *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)&g_ct_ret; i += 4;
    stub[i++] = 0xE9;                                   /* jmp back */
    rel = (int)((site + 5) - (stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    rel = (int)(stub - (site + 5));
    site[0] = 0xE8;
    *(int *)(site + 1) = rel;
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("ct: timer on %s (site %x -> %x)\n", name, site_off, target_off);
    fflush(stdout);
}

static void install_gate(unsigned int off, int ncopy, int *flag, const char *name) {
    unsigned char *site = (unsigned char *)(g_so_base + off);
    unsigned char *stub;
    DWORD old;
    int i = 0, rel;
    if (!g_so_base) return;
    stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    /* cmp byte ptr [flag], 0 */
    stub[i++] = 0x80;
    stub[i++] = 0x3D;
    *(int *)(stub + i) = (int)(intptr_t)flag;
    i += 4;
    stub[i++] = 0x00;
    stub[i++] = 0x75;              /* jne past the ret */
    stub[i++] = 0x01;
    stub[i++] = 0xC3;              /* off: return without doing anything */
    /* Count how often the gate actually passes, so "the sound is silent"
       can be told apart from "the engine never called it at all". */
    {
        int slot;
        if (g_gate_slots < 8) slot = g_gate_slots++;
        else slot = -1;
        if (slot >= 0) {
            stub[i++] = 0xA1;                      /* mov imm32, %eax */
            *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)&g_gate_count[slot];
            i += 4;
            stub[i++] = 0x40;                      /* inc %eax */
            stub[i++] = 0xA3;                      /* mov %eax, imm32 */
            *(unsigned int *)(stub + i) = (unsigned int)(uintptr_t)&g_gate_count[slot];
            i += 4;
            g_gate_name[slot] = name;
        }
    }
    /* Copy the replaced prologue.  A trailing `call` is the PIC thunk
       (`call __x86.get_pc_thunk.bx`): it takes its value from the return
       address, so it cannot be replayed or relocated - the stub would compute
       a GOT base inside the stub and every following global access would read
       garbage (this used to crash Level::runLightUpdates at +0x3f, with the
       crash address taken from a dead stack slot).  Write the register the
       thunk would have produced instead: the address of the instruction right
       after the copied block. */
    for (rel = 0; rel < ncopy; ++rel) {
        if (site[rel] == 0xE8 && rel + 5 == ncopy) {
            stub[i++] = 0xBB;   /* mov $imm32, %ebx */
            *(unsigned int *)(stub + i) = (unsigned int)(g_so_base + off + ncopy);
            i += 4;
            rel += 4;
        } else {
            stub[i++] = site[rel];
        }
    }
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + off + ncopy) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel;
    i += 4;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return;
    }
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("so: gate %s at 0x%x (copy %d)\n", name, off, ncopy);
    fflush(stdout);
}

/* Every block write funnels into BlockSource::updateLightIfOtherThan, which is
   the gate in front of runLightUpdates.  One placement wants it; an explosion
   that rewrites hundreds of blocks in a single tick calls it hundreds of times
   and each call can walk a whole section, which is the TNT freeze - and the
   stray long frames during ordinary play come from the same pile-up.  Give it
   a per-frame budget: normal building always fits, a blast spills over into
   the next frames instead of stalling this one. */
static void install_light_budget(void) {
    unsigned char *stub, *site;
    DWORD old;
    int i, rel;
    if (!g_so_base) return;
    stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    i = 0;
    stub[i++] = 0xA1; *(int *)(stub + i) = (int)(intptr_t)&g_light_budget; i += 4;
    stub[i++] = 0x85; stub[i++] = 0xC0;
    stub[i++] = 0x7E; stub[i++] = 0x10;                     /* jle -> ret */
    stub[i++] = 0xFF; stub[i++] = 0x0D; *(int *)(stub + i) = (int)(intptr_t)&g_light_budget; i += 4;
    stub[i++] = 0x55;
    stub[i++] = 0x89; stub[i++] = 0xE5;
    stub[i++] = 0x57;
    stub[i++] = 0x56;
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + 0x67e1c5u) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;
    stub[i++] = 0xC3;
    site = (unsigned char *)(g_so_base + 0x67e1c0u);
    if (site[0] != 0x55 || site[1] != 0x89 || site[2] != 0xE5) return;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return;
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("so: light update budget installed\n");
    fflush(stdout);
}

/* Same idea as the light budget above, but for particle spawning: the stub at
   Level::addParticle spends at most g_particle_left spawns per frame and drops
   the rest, then replays the five prologue bytes it replaced. */
static void install_particle_budget(void) {
    unsigned char *stub, *site;
    DWORD old;
    int i, rel, ret_at, j1, j2;
    if (!g_so_base) return;
    if (getenv("NINE_NOPARTICLE")) { g_particle_left = 0; g_particle_max = 0; }
    stub = (unsigned char *)VirtualAlloc(NULL, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!stub) return;
    i = 0;
    stub[i++] = 0xA1; *(int *)(stub + i) = (int)(intptr_t)&g_particle_left; i += 4;
    stub[i++] = 0x85; stub[i++] = 0xC0;
    j1 = i; stub[i++] = 0x7E; stub[i++] = 0x00;          /* jle -> ret */
    stub[i++] = 0xFF; stub[i++] = 0x0D; *(int *)(stub + i) = (int)(intptr_t)&g_particle_left; i += 4;
    stub[i++] = 0x55;                                    /* push ebp */
    stub[i++] = 0x31; stub[i++] = 0xED;                  /* xor ebp,ebp */
    stub[i++] = 0x57;                                    /* push edi */
    stub[i++] = 0x56;                                    /* push esi */
    stub[i++] = 0xE9;
    rel = (int)((g_so_base + 0x681315u) - (intptr_t)(stub + i + 4));
    *(int *)(stub + i) = rel; i += 4;
    ret_at = i;
    stub[i++] = 0xC3;                                    /* ret */
    stub[j1 + 1] = (unsigned char)(ret_at - (j1 + 2));
    (void)j2;
    site = (unsigned char *)(g_so_base + 0x681310u);
    if (site[0] != 0x55 || site[1] != 0x31 || site[2] != 0xED) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return;
    }
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        VirtualFree(stub, 0, MEM_RELEASE);
        return;
    }
    site[0] = 0xE9;
    *(int *)(site + 1) = (int)(stub - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("so: particle budget %d/frame installed\n", g_particle_max);
    fflush(stdout);
}

/* Stack sampler.

   Every wall-clock hour spent guessing which engine function owns the update
   time, while a sampler answers it in one run: suspend the frame thread, read
   its instruction pointer and walk the return addresses on its stack, keep only
   the ones that land inside libminecraftpe, and write them out.  Resolving those
   offsets against the export table afterwards gives a ranked list of the
   functions that were actually on the stack during the slow frames, which is
   the only way to tell an engine hot spot from a porting-layer one.
   NINE_SAMPLE=<seconds> writes ninecraft_sample.txt and exits the sampler. */
static DWORD g_main_tid = 0;
static volatile int g_sampler_stop;
static DWORD WINAPI sampler_thread(LPVOID param) {
    FILE *fp;
    HANDLE th = NULL;
    int seconds = (int)(intptr_t)param;
    int t;
    /* Loading the game to the world takes minutes, and a sample of the loading
       screen says nothing about the frame budget.  NINE_SAMPLE_DELAY holds the
       sampler back until the caller knows the world is up. */
    {
        const char *d = getenv("NINE_SAMPLE_DELAY");
        int delay = d ? atoi(d) : 0;
        while (delay-- > 0 && !g_sampler_stop) Sleep(1000);
    }
    fp = fopen("ninecraft_sample.txt", "w");
    if (!fp) return 0;
    fprintf(fp, "base %08x\n", (unsigned int)(uintptr_t)g_so_base);
    fflush(fp);
    for (t = 0; t < seconds * 200 && !g_sampler_stop; ++t) {
        CONTEXT ctx;
        unsigned int sp, pc, i;
        if (!th && g_main_tid)
            th = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                            FALSE, g_main_tid);
        if (th && SuspendThread(th) != (DWORD)-1) {
            memset(&ctx, 0, sizeof(ctx));
            ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            if (GetThreadContext(th, &ctx)) {
                sp = (unsigned int)ctx.Esp;
                pc = (unsigned int)ctx.Eip;
                fprintf(fp, "%08x", pc);
                /* 512 bytes covers the frame plus its caller, which is where a
                   leaf-time hot spot shows up; more than that is mostly stale
                   slots from deeper calls and adds noise. */
                for (i = 0; i < 128; ++i) {
                    unsigned int v;
                    MEMORY_BASIC_INFORMATION mbi;
                    unsigned char *at = (unsigned char *)(uintptr_t)(sp + i * 4);
                    if (!VirtualQuery(at, &mbi, sizeof(mbi))) break;
                    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
                        break;
                    if ((uintptr_t)at + 4 > (uintptr_t)mbi.BaseAddress + mbi.RegionSize) break;
                    v = *(unsigned int *)at;
                    if (g_so_base && v >= (unsigned int)g_so_base &&
                        v < (unsigned int)g_so_base + 0x1000000u)
                        fprintf(fp, " %08x", v);
                }
                fputc('\n', fp);
            }
            ResumeThread(th);
        }
        Sleep(5);
    }
    if (th) CloseHandle(th);
    fflush(fp);
    fclose(fp);
    return 0;
}
static void start_sampler(void) {
    const char *e = getenv("NINE_SAMPLE");
    if (!e) return;
    CreateThread(NULL, 0, sampler_thread, (LPVOID)(intptr_t)atoi(e), 0, NULL);
}

/* Long-frame attribution (NINE_EIPS).  A hitch is one 300 ms call inside the
   engine; sampling at a fixed rate would mostly land in idle frames, so the
   sampler only fires once the current frame is already 40 ms old.  That turns
   every long frame into a small EIP histogram of exactly the code that stalled. */
static volatile double g_eip_frame_t0;
static volatile unsigned g_eip_count;
static unsigned g_eip_samples[2048];
static unsigned g_eip_sp[2048];
static volatile int g_eip_want;
/* Same window, every other thread.  The main thread's samples land in a wait
   syscall which names nothing; whichever thread it waits on is the answer. */
#define OTH_SLOTS 256
static unsigned g_oth_addr[OTH_SLOTS], g_oth_cnt[OTH_SLOTS];
static volatile int g_oth_n;

static void oth_sample_once(void) {
    HANDLE snap;
    THREADENTRY32 te;
    DWORD pid = GetCurrentProcessId();
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) do {
        HANDLE th;
        CONTEXT ctx;
        int i;
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == g_main_tid) continue;
        th = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) != (DWORD)-1) {
            memset(&ctx, 0, sizeof(ctx));
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(th, &ctx)) {
                unsigned eip = (unsigned)ctx.Eip;
                for (i = 0; i < g_oth_n; ++i) if (g_oth_addr[i] == eip) break;
                if (i < g_oth_n) g_oth_cnt[i]++;
                else if (g_oth_n < OTH_SLOTS) { g_oth_addr[g_oth_n] = eip; g_oth_cnt[g_oth_n] = 1; g_oth_n = i + 1; }
            }
            ResumeThread(th);
        }
        CloseHandle(th);
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
}

static double eip_now_ms(void) {
    static double freq;
    LARGE_INTEGER c;
    if (!freq) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); freq = (double)q.QuadPart; }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / freq;
}

static void tstack_dump(void);

static DWORD WINAPI eip_thread(LPVOID param) {
    HANDLE th = NULL;
    (void)param;
    for (;;) {
        unsigned n;
        CONTEXT ctx;
        if (!g_eip_want) { Sleep(20); continue; }
        Sleep(1);
        if (!th && g_main_tid)
            th = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                            FALSE, g_main_tid);
        if (!th) continue;
        if (eip_now_ms() - g_eip_frame_t0 < 40.0) continue;
        /* A stall of seconds is only interesting while it is happening: once
           update() returns, every thread is idle again and its stack says
           nothing.  Dump all threads mid-stall, once per window. */
        {
            static double last_t0;
            static int dumped;
            if (g_eip_frame_t0 != last_t0) { last_t0 = g_eip_frame_t0; dumped = 0; }
            if (!dumped && eip_now_ms() - g_eip_frame_t0 > 800.0) {
                dumped = 1;
                printf("eips: mid-stall dump\n");
                tstack_dump();
            }
        }
        n = g_eip_count;
        /* Keep watching the other threads even after the main histogram is
           full: on a 13 s stall the 2048 slots fill within two seconds, and the
           question by then is no longer "where is the main thread" but "who is
           it waiting for". */
        if (n >= 2048) {
            static double last_oth;
            double now = eip_now_ms();
            if (now - last_oth > 15.0) { last_oth = now; oth_sample_once(); }
            continue;
        }
        if (SuspendThread(th) == (DWORD)-1) continue;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (GetThreadContext(th, &ctx)) {
            g_eip_samples[n] = (unsigned)ctx.Eip;
            g_eip_sp[n] = (unsigned)ctx.Esp;
            g_eip_count = n + 1;
        }
        ResumeThread(th);
        oth_sample_once();
    }
    return 0;
}

static const wchar_t *eip_module_of(unsigned addr, unsigned *off) {
    static wchar_t buf[300];
    MEMORY_BASIC_INFORMATION mbi;
    typedef DWORD (WINAPI *gmfn_t)(HANDLE, LPVOID, LPWSTR, DWORD);
    static gmfn_t gmfn;
    DWORD n;
    if (!gmfn) {
        HMODULE p = LoadLibraryA("psapi.dll");
        if (p) gmfn = (gmfn_t)GetProcAddress(p, "GetMappedFileNameW");
    }
    if (!gmfn) return NULL;
    if (!VirtualQuery((void *)(uintptr_t)addr, &mbi, sizeof(mbi))) return NULL;
    n = gmfn(GetCurrentProcess(), mbi.AllocationBase, buf, 290);
    if (!n) return NULL;
    buf[n] = 0;
    *off = addr - (unsigned)(uintptr_t)mbi.AllocationBase;
    return buf;
}

/* Dump every thread's EIP plus the frame-pointer chain behind it.  Used when
   the game sits on a loading screen with no obvious syscall to blame: the
   main thread is usually parked on a worker, and the worker's stack says what
   it is waiting for. */
static void tstack_dump(void) {
    HANDLE snap;
    THREADENTRY32 te;
    DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    te.dwSize = sizeof(te);
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) { printf("tstack: snapshot failed\n"); fflush(stdout); return; }
    if (Thread32First(snap, &te)) do {
        CONTEXT ctx;
        HANDLE th;
        unsigned ebp;
        int f;
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        th = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
                        FALSE, te.th32ThreadID);
        if (!th) continue;
        if (SuspendThread(th) == (DWORD)-1) { CloseHandle(th); continue; }
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_FULL;
        if (GetThreadContext(th, &ctx)) {
            unsigned off = 0;
            const wchar_t *m = eip_module_of((unsigned)ctx.Eip, &off);
            const wchar_t *slash = m;
            if (m) { const wchar_t *p; for (p = m; *p; ++p) if (*p == L'\\' || *p == L'/') slash = p + 1; }
            printf("tstack tid=%lu eip=%ls+%x esp=%08x ebp=%08x\n", (unsigned long)te.th32ThreadID,
                   m ? slash : L"?", off, (unsigned)ctx.Esp, (unsigned)ctx.Ebp);
            ebp = (unsigned)ctx.Ebp;
            for (f = 0; f < 12 && ebp > 0x10000; ++f) {
                unsigned frame[2];
                unsigned ro = 0;
                const wchar_t *rm;
                const wchar_t *rs;
                if (!ReadProcessMemory(GetCurrentProcess(), (void *)(uintptr_t)ebp, frame, sizeof(frame), NULL))
                    break;
                rm = eip_module_of(frame[1], &ro);
                rs = rm;
                if (rm) { const wchar_t *p; for (p = rm; *p; ++p) if (*p == L'\\' || *p == L'/') rs = p + 1; }
                printf("   #%d %ls+%x\n", f + 1, rm ? rs : L"?", ro);
                if (frame[0] <= ebp) break;
                ebp = frame[0];
            }
        }
        ResumeThread(th);
        CloseHandle(th);
    } while (Thread32Next(snap, &te));
    CloseHandle(snap);
    fflush(stdout);
}

static void eip_dump(const char *tag) {
    unsigned n = g_eip_count, i, j, topn = 0;
    unsigned addr[256], cnt[256];
    if (!n) return;
    for (i = 0; i < n; ++i) {
        for (j = 0; j < topn; ++j)
            if (addr[j] == g_eip_samples[i]) break;
        if (j < topn) cnt[j]++;
        else if (topn < 256) { addr[topn] = g_eip_samples[i]; cnt[topn] = 1; topn++; }
    }
    for (j = 0; j < 8 && j < topn; ++j) {
        unsigned best = j, ta, tc;
        for (i = j + 1; i < topn; ++i) if (cnt[i] > cnt[best]) best = i;
        ta = addr[best]; tc = cnt[best]; addr[best] = addr[j]; cnt[best] = cnt[j];
        addr[j] = ta; cnt[j] = tc;
    }
    printf("eips: %s n=%u", tag, n);
    for (j = 0; j < 8 && j < topn; ++j) {
        unsigned off = 0;
        const wchar_t *mod = eip_module_of(addr[j], &off);
        const wchar_t *slash = mod;
        if (mod) { const wchar_t *p; for (p = mod; *p; ++p) if (*p == L'\\' || *p == L'/') slash = p + 1; }
        printf(" [%ls+%x:%u]", mod ? slash : L"?", off, cnt[j]);
    }
    printf("\n");
    /* The top EIP is inside a wait syscall, which names no caller; the return
       addresses still sitting on that thread's stack do. */
    if (g_dbg_so_base) {
        unsigned best = 0, k, shown = 0;
        for (i = 0; i < n; ++i) if (g_eip_samples[i] == addr[0]) { best = i; break; }
        printf("eips: stack");
        for (k = 0; k < 900 && shown < 16; ++k) {
            unsigned v;
            unsigned char *at = (unsigned char *)(uintptr_t)(g_eip_sp[best] + k * 4);
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery(at, &mbi, sizeof(mbi))) break;
            if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) break;
            if ((uintptr_t)at + 4 > (uintptr_t)mbi.BaseAddress + mbi.RegionSize) break;
            v = *(unsigned *)at;
            /* The whole image, not just the first 6 MB: the UI and gameplay code
               that stalls lives above 0x620000, so the old bound filtered out
               exactly the frames worth seeing. */
            if (v >= (unsigned)(uintptr_t)g_dbg_so_base && v < (unsigned)(uintptr_t)g_dbg_so_base + 0xa80000u) {
                printf(" %x", v - (unsigned)(uintptr_t)g_dbg_so_base);
                ++shown;
            }
        }
        printf("\n");
    }
    if (g_oth_n) {
        unsigned k, m;
        printf("eips: others n=%d", g_oth_n);
        for (k = 0; k < 6; ++k) {
            unsigned best = k, ta, tc;
            if (k >= (unsigned)g_oth_n) break;
            for (m = k + 1; m < (unsigned)g_oth_n; ++m) if (g_oth_cnt[m] > g_oth_cnt[best]) best = m;
            ta = g_oth_addr[best]; tc = g_oth_cnt[best];
            g_oth_addr[best] = g_oth_addr[k]; g_oth_cnt[best] = g_oth_cnt[k];
            g_oth_addr[k] = ta; g_oth_cnt[k] = tc;
            {
                unsigned off = 0;
                const wchar_t *mod = eip_module_of(g_oth_addr[k], &off);
                const wchar_t *slash = mod;
                if (mod) { const wchar_t *p; for (p = mod; *p; ++p) if (*p == L'\\' || *p == L'/') slash = p + 1; }
                printf(" [%ls+%x:%u]", mod ? slash : L"?", off, g_oth_cnt[k]);
            }
        }
        printf("\n");
        g_oth_n = 0;
    }
    fflush(stdout);
    g_eip_count = 0;
}

/* All-thread EIP histogram (NINE_ALLEIP).  The main thread spends a screen
   build inside a wait, so its own samples name nothing; the work that holds the
   lock is on another thread.  Sampling every other thread during a window shows
   exactly which code runs then.  Only active while a window is open. */
#define ALLEIP_SLOTS 512
static unsigned g_alleip_addr[ALLEIP_SLOTS], g_alleip_cnt[ALLEIP_SLOTS];
static volatile int g_alleip_on, g_alleip_n;

static DWORD WINAPI alleip_thread(LPVOID p) {
    (void)p;
    while (1) {
        HANDLE snap;
        THREADENTRY32 te;
        if (!g_alleip_on) { Sleep(2); continue; }
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap == INVALID_HANDLE_VALUE) { Sleep(5); continue; }
        te.dwSize = sizeof(te);
        if (Thread32First(snap, &te)) do {
            HANDLE th;
            CONTEXT ctx;
            int i;
            if (te.th32OwnerProcessID != GetCurrentProcessId()) continue;
            if (te.th32ThreadID == g_main_tid) continue;
            th = OpenThread(THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (SuspendThread(th) != (DWORD)-1) {
                memset(&ctx, 0, sizeof(ctx));
                ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(th, &ctx)) {
                    unsigned eip = (unsigned)ctx.Eip;
                    for (i = 0; i < g_alleip_n; ++i)
                        if (g_alleip_addr[i] == eip) break;
                    if (i < g_alleip_n) g_alleip_cnt[i]++;
                    else if (g_alleip_n < ALLEIP_SLOTS) {
                        g_alleip_addr[g_alleip_n] = eip;
                        g_alleip_cnt[g_alleip_n] = 1;
                        g_alleip_n = i + 1;
                    }
                }
                ResumeThread(th);
            }
            CloseHandle(th);
        } while (Thread32Next(snap, &te));
        CloseHandle(snap);
        Sleep(3);
    }
    return 0;
}

static void alleip_dump(const char *tag) {
    int n = g_alleip_n, i, j;
    unsigned tot = 0;
    void *sorted[16];
    if (!n) { printf("alleip: %s none\n", tag); fflush(stdout); return; }
    for (i = 0; i < n; ++i) tot += g_alleip_cnt[i];
    /* selection sort the top 12 */
    printf("alleip: %s n=%u", tag, tot);
    for (j = 0; j < 12; ++j) {
        int best = -1;
        for (i = 0; i < n; ++i) if (g_alleip_cnt[i] && (best < 0 || g_alleip_cnt[i] > g_alleip_cnt[best])) best = i;
        if (best < 0) break;
        {
            unsigned off = 0;
            const wchar_t *mod = eip_module_of(g_alleip_addr[best], &off);
            const wchar_t *slash = mod;
            if (mod) { const wchar_t *q; for (q = mod; *q; ++q) if (*q == L'\\' || *q == L'/') slash = q + 1; }
            printf(" [%ls+%x:%u]", mod ? slash : L"?", off, g_alleip_cnt[best]);
        }
        g_alleip_cnt[best] = 0;
    }
    printf("\n");
    g_alleip_n = 0;
    fflush(stdout);
}

/* These run every frame; resolving them through getenv each time makes the CRT
   walk and lock the environment block thousands of times a second. */
static int env_flag(int *slot, const char *name) {
    if (*slot < 0) *slot = getenv(name) != NULL;
    return *slot;
}

static void present_frame(void) {
    g_imm_budget = 1;
    g_light_budget = 8;
    g_particle_left = g_particle_max;
    static int noswap = -1, finish = -1;
    /* Off by default: capping the rebuilds made things worse in practice
       (22ms average against 17.9ms), because a deferred chunk stays dirty and
       comes back next frame, so the walk pays the check twice.  Kept behind
       NINE_RBUDGET for experiments; the real TNT cost is the synchronous light
       propagation, not the mesh rebuild. */
    { static int rb = -2; if (rb == -2) { const char *e = getenv("NINE_RBUDGET"); rb = e ? atoi(e) : -1; } g_rebuild_budget = rb; }
    ++g_frame_seq;
    if (env_flag(&noswap, "NINE_NOSWAP")) return;
    if (soft_present_ready()) { soft_present(); return; }
    /* glFinish() before every swap drains the whole GPU pipeline on the CPU
       thread: the next frame cannot start until the driver has retired the
       last draw.  SwapWindow already synchronises at buffer flip, so the
       explicit finish only costs a full pipeline stall per frame. */
    if (env_flag(&finish, "NINE_FINISH")) gl_finish();
    if (getenv("NINE_PROF")) {
        static unsigned long n, slow; static double sum, sumswap, sumupd, sumpace, sum2, tprev, tfirst, tps, tpf, tmax;
        LARGE_INTEGER c;
        if (!tpf) { QueryPerformanceFrequency(&c); tpf = (double)c.QuadPart; }
        QueryPerformanceCounter(&c);
        double t0 = (double)c.QuadPart * 1000.0 / tpf;
        SDL_GL_SwapWindow(_window);
        QueryPerformanceCounter(&c);
        double t1 = (double)c.QuadPart * 1000.0 / tpf;
        g_eip_frame_t0 = t1;
        /* Process CPU time per frame: a stall that costs ~dt of CPU is serial
           work on this thread; a stall with little CPU is a wait (IO, lock or a
           worker thread we are blocked on).  That distinction decides where to
           look next, and it is two kernel calls per frame. */
        {
            static ULONGLONG cpu_prev;
            FILETIME ct, et, kt, ut;
            if (GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
                ULONGLONG now = ((ULONGLONG)kt.dwHighDateTime << 32 | kt.dwLowDateTime) +
                                ((ULONGLONG)ut.dwHighDateTime << 32 | ut.dwLowDateTime);
                g_prof_cpu = cpu_prev ? (double)(now - cpu_prev) / 10000.0 : 0.0;
                cpu_prev = now;
            }
        }
        if (!tfirst) { tfirst = tprev = t0; return; }
        {
            double dt = t1 - tprev;
            sum += dt; sum2 += dt * dt;
            if (dt > tmax) tmax = dt;
            /* A frame more than 1.4x the mean is a visible hitch; counting them
               is how "smooth" becomes measurable instead of a feeling. */
            if (n > 8 && dt > 1.4 * (sum / (double)n)) ++slow;
            /* A long frame on its own tells nothing about the cause; the gap
               between long frames does.  A fixed period points at a timer (save,
               autosave, GC), a random one at chunk work. */
            if (dt > 50.0)
                printf("prof: hitch dt=%.1fms cpu=%.1fms at t=%.1fs upd=%.1f pres=%.1f "
                       "audio=%.1f evt=%.1f pace=%.1f(t=%.0f) misc=%.1f gap=%.1f selft=%.1f evtp=%.1f tail=%.1f net=%.1f pc=%.1f rst=%.1f\n", dt,
                       g_prof_cpu,
                       (t0 - tfirst) / 1000.0, g_prof_upd, g_prof_pres, g_prof_audio,
                       g_prof_self, g_prof_pace, g_prof_pace_target, g_prof_misc,
                       dt - (g_prof_upd + g_prof_pres + g_prof_audio + g_prof_self +
                             g_prof_pace + g_prof_misc),
                       g_prof_self, g_prof_evt, g_prof_tail, g_t_net, g_t_pace, g_t_rest);
            if (dt > 50.0) eip_dump("hitch");
            /* A frame that just misses the vblank reads as a stutter but never
               trips the 50 ms hitch line, so the cause stays invisible: log every
               frame that overran 1.35x the running mean with its breakdown. */
            else if (n > 30 && dt > 1.35 * (sum / (double)n))
                printf("prof: over dt=%.1fms ref=%.1f upd=%.1f pres=%.1f audio=%.1f "
                       "evt=%.1f pace=%.1f misc=%.1f\n", dt, sum / (double)n,
                       g_prof_upd, g_prof_pres, g_prof_audio, g_prof_self, g_prof_pace,
                       g_prof_misc);
        }
        sumswap += t1 - t0; tprev = t1;
        sumupd += g_prof_upd; sumpace += g_prof_pace;
        if (++n >= 120) {
            double mean = sum / (double)n;
            double var = sum2 / (double)n - mean * mean;
            extern double gles_query_ms;
        extern unsigned long gles_query_n;
        extern unsigned long gles_stat[12];
        extern unsigned long gles_dup[4];
        extern unsigned long gles_draw_indices;
        printf("prof: frame=%.2fms sd=%.2fms max=%.2fms hitch=%lu swap=%.2fms other=%.2fms "
               "upd=%.2f pace=%.2f query=%.2fms/%lu draw=%lu/%lu idx=%lu\n",
                   mean, var > 0.0 ? sqrt(var) : 0.0, tmax, slow, sumswap / (double)n,
                   (sum - sumswap) / (double)n, sumupd / (double)n, sumpace / (double)n,
                   gles_query_ms, gles_query_n,
                   gles_stat[0], gles_stat[10], gles_draw_indices);
printf("prof: dup tex=%lu act=%lu prog=%lu val=%lu mvp=%lu attr=%lu\n",
               gles_dup[0], gles_dup[1], gles_dup[2], gles_dup[3], gles_dup[4], gles_dup[5]);
            gles_query_ms = 0.0;
            gles_query_n = 0;
            gles_stat[0] = 0; gles_stat[10] = 0; gles_draw_indices = 0;
            gles_dup[0] = gles_dup[1] = gles_dup[2] = gles_dup[3] = gles_dup[4] = gles_dup[5] = 0;
            fflush(stdout);
            n = 0; slow = 0; sum = sumswap = sumupd = sumpace = sum2 = tmax = 0.0;
        }
        return;
    }
    SDL_GL_SwapWindow(_window);
    g_eip_frame_t0 = eip_now_ms();
}
#endif

int g_ui_w = 0, g_ui_h = 0;
#include <stdarg.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifndef _WIN32
#include <sys/mman.h>
#else
#include <direct.h>
#define mkdir(x, y) _mkdir(x)
#endif
#include <sys/types.h>
#include <sys/stat.h>
#include <SDL.h>
#include <ninecraft/patch/detours.h>
#include <ninecraft/gfx/gles_compat.h>
#include <ninecraft/gfx/egl_compat.h>
#include <ninecraft/version_ids.h>
#include <ninecraft/adapter.h>
#include <ninecraft/input/minecraft_keys.h>
#include <ninecraft/android/android_string.h>
#include <ninecraft/android/android_alloc.h>
#include <ninecraft/symbols.h>
#include <ninecraft/AppPlatform_linux.h>
#include <ninecraft/minecraft.h>
#include "nc_aligned_call.h"
#include <ninecraft/platform_modern.h>
#include <ninecraft/probe_patch.h>
#include <ninecraft/input/keyboard.h>
#include <ninecraft/input/mouse_device.h>
#include <ninecraft/input/multitouch.h>
#include <ninecraft/mods/inject.h>
#include <ninecraft/mods/mod_loader.h>
#include <ninecraft/app_platform.h>
#include <math.h>
#include <wchar.h>
#include <wctype.h>
#include <ninecraft/audio/sles.h>
#include <ninecraft/audio/audio_engine.h>
#include <zlib.h>
#include <ancmp/android_stat.h>

#include <ancmp/hooks.h>
#include <ancmp/android_dlfcn.h>
#include <ancmp/linker.h>
#include <ancmp/abi_fix.h>

#include <ninecraft/options.h>
#include <ninecraft/mods/chat_mod.h>
#include <ninecraft/ninecraft_http.h>
#include <ninecraft/ninecraft_store.h>
#include <ninecraft/android/android_keycodes.h>
#include <ninecraft/game_parameters.h>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
/* Texture loading normalises a few odd PNGs through stb before the engine sees
   them (see nc_png_sanitize in AppPlatform_linux.c), so the writer has to live
   in exactly one translation unit as well. */
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

void *handle = NULL;
struct SDL_Window *_window = NULL;
bool ctrl_pressed = false;
bool is_fullscreen = false;
static void set_fullscreen_borderless(int on);

int version_id = 0;

/* 数据驱动的版本适配对象：由 detect_version() 填充，供 adapter 表查询偏移 */
adapter_version_t g_adapter_version;

void *ninecraft_app;
AppPlatform_linux platform;

static unsigned char *controller_states;
static float *controller_x_stick;
static float *controller_y_stick;

bool mouse_pointer_hidden = false;

void ninecraft_crt_setup_hooks(void);
void ninecraft_crash_handler_install(void);
void ninecraft_exit_setup_hooks(void);
void ninecraft_cxx_setup_hooks(void);
void ninecraft_trace_hooks(void *handle);
void ninecraft_log_setup_hooks(void);

void *load_library(const char *name) {
#if defined(__i386__) || defined(_M_IX86)
    char *arch = "x86";
#else
#if defined(__arm__) || defined(_M_ARM) 
    char *arch = "armeabi-v7a";
#else
    char *arch = "";
#endif
#endif
    char *fullpath = (char *)malloc(1024);
    fullpath[0] = '\0';
    strcat(fullpath, game_parameters.game_path);
    strcat(fullpath, "/lib/");
    strcat(fullpath, arch);
    strcat(fullpath, "/");
    strcat(fullpath, name);

    /* Every DT_NEEDED entry of libminecraftpe.so is a bare file name; point the
       linker at this very folder so dependencies never get picked up from the
       working directory. */
    {
        extern void android_linker_set_library_dir(const char *);
        char libdir[1024];
        libdir[0] = '\0';
        strcat(libdir, game_parameters.game_path);
        strcat(libdir, "/lib/");
        strcat(libdir, arch);
        android_linker_set_library_dir(libdir);
    }
    void *handle = android_dlopen(fullpath, ANDROID_RTLD_LAZY);
    printf("dlopen: returned %p for %s\n", handle, fullpath);
    fflush(stdout);
    if (handle == NULL) {
        printf("failed to load library %s: %s\n", fullpath, android_dlerror());
        return NULL;
    }
    printf("lib: %s: : %p\n", fullpath, handle);
    {
        /* Keep the full path: it is needed to read the library's own dynamic
           symbol table from disk (the GLAD table is bound from there). */
        extern const char *g_so_load_path;
        g_so_load_path = fullpath;
        return handle;
    }
    free(fullpath);
    return handle;
}

void stub_symbols(const char **symbols, void *stub_func) {
    int i = 0;
    while (true) {
        const char *sym = symbols[i];
        if (sym == NULL) {
            break;
        }
        add_custom_hook((char *)sym, stub_func);
        ++i;
    }
}

void __android_log_print(int prio, const char *tag, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    printf("[%s] ", tag);
    vprintf(fmt, args);
    printf("\n");
    va_end(args);
}

void android_stub() {
    puts("warn: android call");
}

void egl_stub() {
    // puts("warn: egl call");
}

static void ninecraft_swap_window_callback(void) {
    if (_window) {
        SDL_GL_SwapWindow(_window);
    }
}

static int ninecraft_window_size_callback(int *width, int *height) {
    if (!_window) {
        *width = 0;
        *height = 0;
        return -1;
    }
    SDL_GL_GetDrawableSize(_window, width, height);
    return 0;
}

int mouseToGameKeyCode(int keyCode) {
    if (keyCode == SDL_BUTTON_LEFT) {
        return MCKEY_DESTROY;
    } else if (keyCode == SDL_BUTTON_RIGHT) {
        return MCKEY_USE;
    }
    return 0;
}

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
/* Watchdog: if the render loop stops advancing, dump the main thread's EIP and
   a raw stack window to wd.txt so a hang can be attributed to a module. */
static volatile unsigned int g_hb = 0;
static DWORD WINAPI nw_wd_thread(LPVOID unused) {
    unsigned int last = 0;
    (void)unused;
    while (1) {
        Sleep(3000);
        if (g_hb == last) {
            HANDLE t = OpenThread(THREAD_ALL_ACCESS, FALSE, g_main_tid);
            FILE *f = fopen("wd.txt", "a");
            if (t && f) {
                CONTEXT c;
                unsigned int sp[24];
                int i;
                SuspendThread(t);
                memset(&c, 0, sizeof c);
                c.ContextFlags = CONTEXT_FULL;
                if (GetThreadContext(t, &c)) {
                    fprintf(f, "wd: framehb=%u eip=%08x esp=%08x ebp=%08x exe=%08x so=%08x\n",
                            g_hb, (unsigned int)c.Eip, (unsigned int)c.Esp,
                            (unsigned int)c.Ebp, (unsigned int)(uintptr_t)GetModuleHandleA(NULL),
                            (unsigned int)g_so_base);
                    for (i = 0; i < 24; i++) sp[i] = ((unsigned int *)(uintptr_t)c.Esp)[i];
                    fprintf(f, "wd: stack:");
                    for (i = 0; i < 24; i++) fprintf(f, " %08x", sp[i]);
                    fprintf(f, "\n");
                }
                ResumeThread(t);
                fclose(f);
            } else if (f) {
                fclose(f);
            }
            if (t) CloseHandle(t);
            Sleep(4000);
        } else {
            last = g_hb;
        }
    }
    return 0;
}
#endif

/* 0.13+ dropped the Mouse class entirely; touch input arrives through
   Multitouch::feed(char action, char buttonState, short x, short y, int pointerIndex).
   Verified from the Android MotionEvent switch table in libminecraftpe.so:
     ACTION_DOWN  (0) -> feed(1, 1, x, y, id)
     ACTION_UP    (1) -> feed(1, 0, x, y, id)
     ACTION_MOVE  (2) -> feed(0, 0, x, y, id)
   Touch fallback feeds action=1/state=1 for press, action=1/state=0 for release. */
static void touch_feed_0_13(int action, int x, int y) {
    static void *fn;
    int sx = x, sy = y;
    int state = 0;
    if (!fn) fn = android_dlsym(handle, "_ZN10Multitouch4feedEccssi");
    if (!fn) return;
    if (action == 2) {
        action = 0;
    } else {
        state = (action == 0) ? 1 : 0;
        action = 1;
    }
    if (g_ui_w > 0 && g_ui_h > 0 && (_window)) {
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(_window, &dw, &dh);
        if (dw > 0 && dh > 0 && (dw != g_ui_w || dh != g_ui_h)) {
            sx = x * g_ui_w / dw;
            sy = y * g_ui_h / dh;
        }
    }
    {
        static int flipy = -1;
        if (flipy < 0) {
            const char *e = getenv("NINE_FLIPY");
            flipy = e ? atoi(e) : 0;
        }
        if (flipy) sy = g_ui_h - 1 - sy;
    }
    /* Feed on the real thread stack.  Multitouch::feed runs a full UI update
       synchronously, and a tap on the world list starts loading the level from
       inside it - far deeper than the small scratch stack this used to run on,
       which is what turned "enter world" into a stack overrun. */
    ((void (*)(signed char, signed char, short, short, int))fn)
        ((signed char)action, (signed char)state, (short)sx, (short)sy, 0);
}

/* Desktop mode needs real mouse events: with the reported input mode set to
   Mouse the screen layer stops looking at touch input entirely, which is why
   the menu became unclickable.  0.14 still keeps the Mouse singleton the older
   versions used, feeding it is what a host keyboard/mouse build does. */
extern int ninecraft_input_mode(void);
static void mouse_feed_desktop(int button, int state, int x, int y, int dx, int dy) {
    static void *inst, *fn;
    if (!inst) {
        inst = android_dlsym(handle, "_ZN5Mouse9_instanceE");
        fn = android_dlsym(handle, "_ZN5Mouse4feedEccssss");
    }
    if (!inst || !fn) return;
    /* Mouse::feed in this build is shared: button presses (state != 0) belong to
       the touch UI and are fed elsewhere, but the relative-motion form is the
       only way to turn the view, and it is needed in touch mode too - the
       player may keep the on-screen D-pad and still want mouse look. */
    if (ninecraft_input_mode() != 1 && !ninecraft_is_in_game()) return;
    ((void (*)(void *, signed char, signed char, short, short, short, short))fn)
        (inst, (signed char)button, (signed char)state, (short)x, (short)y,
         (short)dx, (short)dy);
}

/* Reentrancy guard for the input feed.  Multitouch::feed runs the whole screen
   update synchronously, which can call back into the host (our callbacks, tick,
   UI layout) while the engine is in the middle of mutating its own pointer
   lists.  Feeding from inside that is both a reentrancy hazard and, if the
   callback feeds again, an unbounded recursion that eats the thread stack. */
/* ---- in-level input, the state 0.11 called "mouse captured" ---- */
extern int ninecraft_is_showing_menu(void);

static int g_touch_seed = -1;
static volatile int g_in_input_feed = 0;

static int world_captured(void) {
    return ninecraft_is_in_game() && !ninecraft_is_showing_menu();
}

/* The engine's own on-screen widgets: the D-pad plus its jump / sneak keys.
   Feeding their coordinates is what a finger does, so the engine's existing
   mapping (hold to jump, sneak toggle, hotbar hit test) does the work instead
   of guessing at button ids.  They stay hit-testable even when the layout is
   hidden for keyboard play - only the draw call is skipped. */
/* Touch widgets are laid out in proportion to the UI surface, so their hit
   points are given in parts per thousand and scaled on use. */
static int ui_x(int pm) { return g_ui_w > 0 ? g_ui_w * pm / 1000 : 0; }
static int ui_y(int pm) { return g_ui_h > 0 ? g_ui_h * pm / 1000 : 0; }
#define NC_JUMP_X  ui_x(900)
#define NC_JUMP_Y  ui_y(96)
#define NC_SNEAK_X ui_x(900)
#define NC_SNEAK_Y ui_y(265)

static int g_rclick_frames = 0, g_rclick_x = 0, g_rclick_y = 0;

static void touch_press_ui(int x, int y) {
    if (g_in_input_feed) return;
    g_in_input_feed = 1;
    touch_feed_0_13(2, x, y);
    touch_feed_0_13(0, x, y);
    g_in_input_feed = 0;
}

static void touch_release_ui(int x, int y) {
    if (g_in_input_feed) return;
    g_in_input_feed = 1;
    touch_feed_0_13(1, x, y);
    g_in_input_feed = 0;
}

static int g_drag_left = 0, g_drag_dx = 0, g_drag_dy = 0, g_drag_x = 0, g_drag_y = 0;
static int g_drag_press = 0;
static int g_rel_pending = 0;
static int g_rel_x, g_rel_y, g_rel_sx, g_rel_sy;
static int g_press_in_game = 0;
static int g_move_pending = 0;
static int g_move_x = 0, g_move_y = 0;

static void menu_pointer_feed_0_13(int x, int y, int pressed);
static void menu_pointer_feed_move_0_13(int x, int y);
static void feed_mouse_any(int button, int action, int x, int y);
static void feed_mouse_move(int x, int y);

/* One coalesced move; called once per frame from the main loop. */
/* Pointer events are queued and replayed one per frame instead of being fed
   from inside the SDL callback.  A screen that was created on this very frame
   has not been through layout yet and drops a press that arrives together with
   the first motion, which is why the *first* click after start-up (or right
   after a screen change) was swallowed.  Each queued item first gets a frame of
   its own to prime the pointer position, then the press/release lands on the
   next frame. */
/* Wheel-in-menu drag: one small step per frame, then a release.  A single big
   jump is read by the list as a tap and scrolls nothing. */
static int g_hover_x = -1, g_hover_y = -1;
/* A press we handed to a screen, remembered so it can be released even when the
   matching SDL release never arrives: the screen can change, or the release can
   be dropped by the game-state check in feed_mouse_any.  A pointer left "down"
   in the engine makes the *next* screen click by itself, which is exactly the
   "open another menu and it keeps clicking" report. */
static int g_menu_press_active, g_menu_press_x, g_menu_press_y;
static int g_world_press_button;
static int g_script_active;   /* the scripted driver owns the pointer while it runs */
static int nc_action(const char *name, int arg);
/* Mouse look is coalesced the same way: a 1000 Hz mouse delivers a dozen
   motions per frame and every one of them ran the player's turn code. */
static float g_view_dx = 0.0f, g_view_dy = 0.0f;
static void feed_mouse_move(int x, int y);
void feed_hover_set(int x, int y) { g_hover_x = x; g_hover_y = y; }
void feed_pending_input(void) {
    if (g_in_input_feed) return;
    /* Stale-press watchdog.  If the physical button is already up (or the world
       was released while a menu press was held), the screen would otherwise keep
       seeing a pressed pointer and activate whatever sits under it on every
       screen change.  One release clears it. */
    if (g_menu_press_active && !g_script_active &&
        !(SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_LEFT))) {
        g_menu_press_active = 0;
        g_rel_pending = 0;
        g_drag_press = 0;
        g_drag_left = 0;
        g_in_input_feed = 1;
        menu_pointer_feed_0_13(g_menu_press_x, g_menu_press_y, 0);
        touch_feed_0_13(1, g_menu_press_x, g_menu_press_y);
        g_in_input_feed = 0;
    }
    if (g_world_press_button && !world_captured()) {
        if (g_world_press_button == SDL_BUTTON_LEFT) nc_action("digup", 0);
        else nc_action("useup", 0);
        g_world_press_button = 0;
    }
    /* Moves are coalesced to one per frame: Multitouch::feed runs a whole
       screen update synchronously, and a mouse reports dozens of moves per
       frame - feeding each one is what made dragging and hovering crawl. */
    if (g_hover_x >= 0) {
        int hx = g_hover_x, hy = g_hover_y;
        g_hover_x = g_hover_y = -1;
        feed_mouse_move(hx, hy);
    }
    if (g_rclick_frames > 0 && --g_rclick_frames == 0)
        touch_release_ui(g_rclick_x, g_rclick_y);
    if (g_drag_press) {
        /* A frame on its own for the press: a screen that has just been pushed
           has not run its layout yet and drops a press that arrives together
           with the first motion. */
        g_drag_press = 0;
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, g_drag_x, g_drag_y);
        return;
    }
    if (g_drag_left > 0) {
        int sx, sy;
        g_drag_x += g_drag_dx;
        g_drag_y += g_drag_dy;
        sx = g_drag_x; sy = g_drag_y;
        if (g_ui_w > 0 && g_ui_h > 0 && _window) {
            int dw = 0, dh = 0;
            SDL_GL_GetDrawableSize(_window, &dw, &dh);
            if (dw > 0 && dh > 0 && (dw != g_ui_w || dh != g_ui_h)) {
                sx = g_drag_x * g_ui_w / dw;
                sy = g_drag_y * g_ui_h / dh;
            }
        }
        menu_pointer_feed_move_0_13(g_drag_x, g_drag_y);
        /* A drag on this build is a press that is still held: the multitouch
           list is told the button is down at the new position, not that a
           button-less pointer wandered there. */
        touch_feed_0_13(0, g_drag_x, g_drag_y);
        /* The json screens take their pointer from the Mouse singleton when the
           reported input mode is Mouse (which is what desktop play asks for),
           not from the multitouch list - without this the drag only moved the
           hover pointer and the list never followed it. */
        mouse_feed_desktop(0, 0, sx, sy, g_drag_dx, g_drag_dy);
        if (--g_drag_left == 0) {
            g_rel_x = g_drag_x; g_rel_y = g_drag_y;
            g_rel_sx = g_drag_x; g_rel_sy = g_drag_y;
            g_rel_pending = 1;
        }
        return;
    }
    if (!g_rel_pending) return;
    g_in_input_feed = 1;
    touch_feed_0_13(1, g_rel_x, g_rel_y);
    menu_pointer_feed_0_13(g_rel_sx, g_rel_sy, 0);
    g_in_input_feed = 0;
    g_rel_pending = 0;
}

/* Version independent feeder, shared by the SDL callback and the scripted
   driver (see below).  0.6 - 0.12 take the legacy Mouse/Multitouch pair,
   0.13+ take Multitouch::feed only. */
static void feed_mouse_move(int x, int y) {
    static void *mfeed, *mtfeed;
    static int resolved;
    if (!resolved) {
        resolved = 1;
        mfeed = android_dlsym(handle, "_ZN5Mouse4feedEccss");
        mtfeed = android_dlsym(handle, "_ZN10Multitouch4feedEccssc");
    }
    if (version_id >= version_id_0_13_0) {
        /* Straight through, like the touch build does: a move is just a move. */
        menu_pointer_feed_move_0_13(x, y);
        touch_feed_0_13(2, x, y);
        return;
    }
    if (mfeed) ((void (*)(char, char, short, short))mfeed)(0, 0, (short)x, (short)y);
    if (mtfeed) ((void (*)(char, char, short, short, char))mtfeed)(0, 0, (short)x, (short)y, 0);
    if (getenv("NINE_FEDBG")) { printf("feedmove: %d,%d\n", x, y); fflush(stdout); }
}

/* 0.13+ lost the Mouse/MouseDevice classes; screen widgets that predate the
   touch UI (ScrollingPane and everything built on it: the world list, the
   options list, ...) still read the MenuPointer singleton instead of
   Multitouch, so the host has to keep that object in sync or those lists
   highlight and accept nothing. */
static void menu_pointer_feed_0_13(int x, int y, int pressed) {
    static void *ptr_x, *ptr_y, *ptr_pressed;
    static int resolved;
    if (!resolved) {
        resolved = 1;
        ptr_x = android_dlsym(handle, "_ZN11MenuPointer2mXE");
        ptr_y = android_dlsym(handle, "_ZN11MenuPointer2mYE");
        ptr_pressed = android_dlsym(handle, "_ZN11MenuPointer8mPressedE");
    }
    if (ptr_x) *(short *)ptr_x = (short)x;
    if (ptr_y) *(short *)ptr_y = (short)y;
    if (ptr_pressed && pressed >= 0) *(unsigned char *)ptr_pressed = (unsigned char)(pressed ? 1 : 0);
}

static void menu_pointer_feed_move_0_13(int x, int y) {
    int sx = x, sy = y;
    if (g_ui_w > 0 && g_ui_h > 0 && _window) {
        int dw = 0, dh = 0;
        SDL_GL_GetDrawableSize(_window, &dw, &dh);
        if (dw > 0 && dh > 0 && (dw != g_ui_w || dh != g_ui_h)) {
            sx = x * g_ui_w / dw;
            sy = y * g_ui_h / dh;
        }
    }
    menu_pointer_feed_0_13(sx, sy, -1);
}



/* 0.14 exposes the HUD buttons as MinecraftClient methods - that is the seam
   the touch layout itself calls, and it is what 0.11's keyboard_feed(MCKEY_*)
   turned into on this build.  Calling them is the same as a finger on the
   matching on-screen button, without depending on its coordinates. */
static void key_feed_code(int code, int st);

/* Symbol lookup, exactly as the 0.11 port did it: android_dlsym on every use.
   No table, no size limit, no possibility of a lookup quietly coming back NULL
   because an earlier one filled a cache. */
static void *nc_sym(const char *sym) {
    return android_dlsym(handle, sym);
}

/* Call one of the engine's own input handlers - the very functions its HUD
   buttons and input devices end up in.  self is the receiver (usually the
   MinecraftClient singleton in ninecraft_app). */
static void nc_call(const char *sym, void *self, int arg, int has_arg) {
    void *fn;
    if (!sym || !self) return;
    fn = nc_sym(sym);
    if (!fn) return;
    if (has_arg) ((void (*)(void *, int))fn)(self, arg);
    else ((void (*)(void *))fn)(self);
}

static void nc_act(const char *sym, int arg, int has_arg) {
    nc_call(sym, ninecraft_app, arg, has_arg);
}

/* The screen the client is showing right now.  Used to tell a real screen
   change from a slow frame: only the first frame of a new screen is drawn
   before its layout pass. */
static void *nc_current_screen(void);
static void *nc_current_screen(void) {
    static void *get_screen;
    if (!get_screen) get_screen = nc_sym("_ZN15MinecraftClient9getScreenEv");
    if (!get_screen || !ninecraft_app) return NULL;
    return ((void *(*)(void *))get_screen)(ninecraft_app);
}

/* A read is only safe if the page really is mapped - the player object layout
   is not known, so the inventory is found by scanning for its vtable and every
   candidate word is checked first. */
static void *ninecraft_local_player(void);
static int nc_readable(const void *p);

/* Every menu list in 0.14 is a ScrollingPane, owned by the screen as a child
   view rather than a fixed member, and its vtable is exported - so the pane is
   found by walking the screen's pointers for an object whose vtable word is
   _ZTV13ScrollingPane.  scrollUpBy/scrollDownBy on it is the engine's own
   wheel path, and unlike a synthetic drag it does not depend on where the list
   sits on screen, which is why the world list and the creative menu never
   moved. */
static void *nc_find_vt(void *obj, int depth, void *ztv, int *budget) {
    int i;
    if (!obj || depth > 4 || !*budget || !nc_readable(obj)) return NULL;
    --*budget;
    if (*(void **)obj == ztv || *(void **)obj == (char *)ztv + 8) return obj;
    for (i = 0; i < 0x200; i += 4) {
        void *p, *r;
        if (!nc_readable((char *)obj + i + 4)) break;
        p = *(void **)((char *)obj + i);
        if (!p || p == obj) continue;
        r = nc_find_vt(p, depth + 1, ztv, budget);
        if (r) return r;
    }
    return NULL;
}

/* One wheel notch in a menu, the way 0.11 did it: the list itself moves.
   The screens' own handleScrollWheel cannot be used: every one of them first
   asks its pane whether it is willing to scroll, and that answer is only yes
   once the pane has been clicked or hovered - which is exactly the "click the
   settings box before the wheel does anything" behaviour.  The pane is driven
   directly instead.  Its handleMouseInput takes the same float the screens
   would pass on, so this is the same call one level lower, without the gate.
   Several panes can live in one screen (the options screen has one for the
   category rail and one for the settings list, the latter at +0xd4 - that is
   the offset OptionsScreen::handleScrollWheel itself reads), so +0xd4 wins
   when it is a pane and an unambiguous single match is used otherwise. */
static void *nc_pane_of(void *scr) {
    static void *zp, *zs, *zo;
    void *p, *box = NULL, *any = NULL;
    int i;
    if (!scr) return NULL;
    if (!zp) {
        zp = nc_sym("_ZTV21PackedScrollContainer");
        zs = nc_sym("_ZTV13ScrollingPane");
        zo = nc_sym("_ZTV11OptionsPane");
    }
#define NC_IS_BOX(x) ((zp && (*(void **)(x) == zp || *(void **)(x) == (char *)zp + 8)) || \
                      (zo && (*(void **)(x) == zo || *(void **)(x) == (char *)zo + 8)))
#define NC_IS_PANE(x) (NC_IS_BOX(x) || \
                       (zs && (*(void **)(x) == zs || *(void **)(x) == (char *)zs + 8)))
    p = *(void **)((char *)scr + 0xd4);
    if (p && nc_readable(p) && nc_readable((char *)p + 4) && NC_IS_PANE(p)) return p;
    for (i = 0; i < 0x400; i += 4) {
        if (!nc_readable((char *)scr + i + 4)) break;
        p = *(void **)((char *)scr + i);
        if (!p || !nc_readable(p) || !nc_readable((char *)p + 4)) continue;
        if (NC_IS_BOX(p)) { box = p; break; }
        if (!any && NC_IS_PANE(p)) any = p;
    }
#undef NC_IS_PANE
#undef NC_IS_BOX
    return box ? box : any;
}

/* A base-class method found inside its own vtable: the index is the same for
   every override, so one call reaches Options, Language, KeyboardLayout,
   Inventory and the rest without naming any of them. */
static int nc_vslot(void *ztv, void *impl) {
    int i;
    if (!ztv || !impl) return -1;
    for (i = 0; i < 96; i++)
        if (((void **)ztv)[2 + i] == impl) return i;
    return -1;
}

static int nc_vcall(const char *impl, void *scr, int arg) {
    static int slot = -2;
    static const char *cached;
    void *vt, *fn;
    if (!scr) return 0;
    if (slot == -2 || cached != impl) {
        slot = nc_vslot(nc_sym("_ZTV6Screen"), nc_sym(impl));
        cached = impl;
    }
    if (slot < 0) return 0;
    vt = *(void **)scr;
    if (!vt || !nc_readable(vt)) return 0;
    fn = ((void **)vt)[slot];
    if (!fn) return 0;
    return ((char (*)(void *, int))fn)(scr, arg) ? 1 : 0;
}

/* Same thing for a float argument: on this ABI it travels in a vector
   register, so it needs its own prototype. */
static int nc_vcall_f(const char *impl, void *scr, float arg) {
    static int slot = -2;
    static const char *cached;
    void *vt, *fn;
    if (!scr) return 0;
    if (slot == -2 || cached != impl) {
        slot = nc_vslot(nc_sym("_ZTV6Screen"), nc_sym(impl));
        cached = impl;
    }
    if (slot < 0) return 0;
    vt = *(void **)scr;
    if (!vt || !nc_readable(vt)) return 0;
    fn = ((void **)vt)[slot];
    if (!fn) return 0;
    return ((char (*)(void *, float))fn)(scr, arg) ? 1 : 0;
}

/* ---------------------------------------------------------------- drag scroll
   The screens that were rewritten onto the JSON UI framework (the language
   picker is a plain ScreenView) keep no ScrollingPane at all: their list lives
   in a component tree and only moves when a finger drags it.  A notch there is
   replayed as a short drag spread over five frames, which is what the touch
   path expects - a drag inside one frame is never seen as one. */
static int g_drag_step, g_drag_cx, g_drag_y0, g_drag_y1;

static int nc_drag_screen(void) {
    static void *zsv;
    void *scr = nc_current_screen();
    void *vt;
    if (!zsv) zsv = nc_sym("_ZTV10ScreenView");
    if (!scr || !zsv) return 0;
    vt = *(void **)scr;
    return vt == zsv || vt == (char *)zsv + 8;
}

static void nc_drag_begin(int up) {
    int w = 0, h = 0;
    if (!_window) return;
    SDL_GetWindowSize(_window, &w, &h);
    if (w <= 0 || h <= 0) return;
    g_drag_cx = w / 2;
    {
        /* A touch list follows the finger, so scrolling forward is a drag up.
           The span has to be big enough that the engine reports a scroll rather
           than a tap on the item under the start point - a 20 px notch was read
           as a tap, which only moved the highlight. */
        int span = h / 12;
        if (span < 32) span = 32;
        g_drag_y0 = h / 2 - span / 2;
        g_drag_y1 = up > 0 ? g_drag_y0 + span : g_drag_y0 - span;
    }
    g_drag_step = 1;
}

#define NC_DRAG_MOVES 6
/* Frames the finger stays put before lifting.  The list is fling driven: the
   release velocity is what carries it, so a fast flick overshot by five items
   and a stopped finger scrolled nothing at all.  20 moves over ~330 ms gives
   two or three items per notch. */
#define NC_DRAG_HOLD 0

/* A plain tap, two frames apart: press on one, release on the next.  Used by
   the back action when the JSON UI pages have no back handler of their own -
   their only way back is the button in the corner. */
static int g_click_x = -1, g_click_y = -1, g_click_step = 0;

static void nc_click_begin(int x, int y) {
    g_click_x = x;
    g_click_y = y;
    g_click_step = 1;
}

static void nc_click_tick(void) {
    if (!g_click_step) return;
    if (g_click_step == 1) {
        feed_mouse_move(g_click_x, g_click_y);
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, g_click_x, g_click_y);
        g_click_step = 2;
    } else if (g_click_step < 5) {
        /* A press released on the next frame reads as a flick; the touch layer
           wants the button held for a few frames before it counts as a tap. */
        g_click_step++;
    } else {
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_RELEASED, g_click_x, g_click_y);
        g_click_step = 0;
        g_click_x = g_click_y = -1;
    }
}

static void nc_drag_tick(void) {
    int s = g_drag_step;
    if (!s) return;
    ++g_drag_step;
    if (s == 1) {
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, g_drag_cx, g_drag_y0);
    } else if (s <= 1 + NC_DRAG_MOVES) {
        feed_mouse_move(g_drag_cx, g_drag_y0 + (g_drag_y1 - g_drag_y0) * (s - 1) / NC_DRAG_MOVES);
    } else if (s <= 1 + NC_DRAG_MOVES + NC_DRAG_HOLD) {
        feed_mouse_move(g_drag_cx, g_drag_y1);
    } else if (s == 2 + NC_DRAG_MOVES + NC_DRAG_HOLD) {
        /* Lift in the header strip, not where the finger stopped.  A release
           left on a row is a tap as far as the list is concerned, and a tap on
           a language row switches the language - which is what made the wheel
           look like it "randomly" changed it. */
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_RELEASED, g_drag_cx, 6);
    } else {
        g_drag_step = 0;
    }
}

static int nc_skin_scroll(int up);
static void *nc_scan_vtable(void *base, int span, void *ztv);

/* 0.15 and 0.16 build their settings, language and world lists out of the holo
   JSON UI, whose lists scroll on a touch drag and have no ScrollingPane or
   handleScrollWheel anywhere in the library.  The host therefore plays the
   gesture a finger would: press inside the list, walk a few steps and lift.
   Buttons cancel on a drag, so this is safe on screens that do not scroll. */
static int g_wheel_drag_pending;
/* One drag step per frame: the holo list only follows a gesture it sees move
   across several frames, the way a finger actually moves. */
static int g_drag_step, g_drag_x, g_drag_y0, g_drag_y1;

static void nc_synth_drag_scroll(int up) {
    int w = 0, h = 0;
    if (!_window) return;
    SDL_GetWindowSize(_window, &w, &h);
    if (w < 40 || h < 40) return;
    g_drag_x = w / 2;
    g_drag_y0 = h * 3 / 5;
    /* wheel up shows earlier rows, which a finger does by dragging downwards */
    g_drag_y1 = g_drag_y0 + (up > 0 ? 150 : -150);
    if (g_drag_y1 < 30) g_drag_y1 = 30;
    if (g_drag_y1 > h - 12) g_drag_y1 = h - 12;
    g_drag_step = 1;
    if (getenv("NINE_WHEELDBG")) {
        printf("synthdrag: up=%d x=%d y0=%d y1=%d\n", up, g_drag_x, g_drag_y0, g_drag_y1);
        fflush(stdout);
    }
}

/* Called once per frame from the main loop; finishes the queued drag. */
static void nc_drag_step_tick(void) {
    int y;
    if (g_drag_step <= 0) return;
    switch (g_drag_step) {
    case 1:
        feed_mouse_move(g_drag_x, g_drag_y0);
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, g_drag_x, g_drag_y0);
        break;
    case 2: case 3: case 4: case 5: case 6: case 7:
        y = g_drag_y0 + (g_drag_y1 - g_drag_y0) * (g_drag_step - 1) / 6;
        feed_mouse_move(g_drag_x, y);
        break;
    default:
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_RELEASED, g_drag_x, g_drag_y1);
        g_drag_step = 0;
        return;
    }
    g_drag_step++;
}

static int nc_menu_scroll(int up) {
    static void *zp, *zo, *zs, *zinv, *zskin;
    void *scr = nc_current_screen();
    void *pane;
    if (!scr) return 0;
    if (getenv("NINE_WHEELDBG"))
        printf("wheel: scr=%p vt=%p\n", scr, nc_readable(scr) ? *(void **)scr : NULL);
    if (nc_skin_scroll(up)) return 1;
    if (!zp) {
        zp = nc_sym("_ZTV21PackedScrollContainer");
        zo = nc_sym("_ZTV11OptionsPane");
        zs = nc_sym("_ZTV13ScrollingPane");
        zinv = nc_sym("_ZTV15InventoryScreen");
        zskin = nc_sym("_ZTV18ShowSkinPackScreen");
    }
    /* The options screen keeps its own wheel handler on every build - 0.13.2
       and 0.15.10 both export OptionsScreen::handleScrollWheel(float), and it
       resolves the active category page itself.  Calling it is what a device
       does, and it is the only path that also refreshes the rows, so it is
       tried before any pane guesswork. */
    {
        void *vt0 = nc_readable(scr) ? *(void **)scr : NULL;
        static void *zopt0;
        if (!zopt0) zopt0 = nc_sym("_ZTV13OptionsScreen");
        if (zopt0 && vt0 && (vt0 == zopt0 || vt0 == (char *)zopt0 + 8) &&
            !getenv("NINE_NOOPTWHEEL")) {
            void (*hsw0)(void *, float) = nc_sym("_ZN13OptionsScreen17handleScrollWheelEf");
            if (hsw0) {
                /* 0.13 keeps the list object behind the pane at +0xec, 0.15 keeps
                   a PackedScrollContainer in +0xdc, and 0.16 has neither: the
                   notch only works once the pane is found and the parked cursor
                   sits inside its viewport, because ScrollingPane::_handleMouseInput
                   drops the event when the pointer rect test fails. */
                void *ip = *(void **)((char *)scr + 0xec);
                float off3[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                float o0 = 0.0f, t0f = 0.0f;
                void *in2 = NULL;
                int packed = 0;
                if (ip && nc_readable(ip) && nc_readable((char *)ip + 4))
                    in2 = *(void **)((char *)ip + 0x5c);
                if (!in2 || !nc_readable(in2)) {
                    void *pc = *(void **)((char *)scr + 0xdc);
                    if (pc && nc_readable(pc)) {
                        void *c2 = *(void **)((char *)pc + 0x5c);
                        if (c2 && nc_readable(c2)) in2 = c2;
                        else { in2 = pc; packed = 1; }
                    }
                }
                if (in2 && nc_readable(in2)) {
                    void (*gco)(float *, void *) = nc_sym("_ZN13ScrollingPane16getContentOffsetEv");
                    if (gco) { gco(off3, in2); o0 = off3[1]; }
                    t0f = *(float *)((char *)in2 + 0x2cc);
                    /* +0x220 is the pane's RectangleArea (x0,y0,x1,y1 floats at
                       +0x34), and the wheel is only accepted while the pointer is
                       inside it - which it never was, the cursor sat mid-screen. */
                    {
                        float *r = (float *)((char *)in2 + 0x220 + 0x34);
                        if (nc_readable(r)) {
                            float cx2 = (r[0] + r[2]) * 0.5f;
                            float cy2 = (r[1] + r[3]) * 0.5f;
                            if (r[2] > r[0] && r[3] > r[1] && cx2 > 0.0f && cy2 > 0.0f &&
                                cx2 < 4000.0f && cy2 < 4000.0f)
                                feed_mouse_move((int)cx2, (int)cy2);
                        }
                    }
                }
                hsw0(scr, up > 0 ? 1.0f : -1.0f);
                if (!packed && in2 && nc_readable(in2)) {
                    /* The pane ignores a notch until its "accepts pointer input"
                       flag (+0x31 bit 4) is set, and 0.13/0.15 never set it for
                       the options list because the layout pass only marks it on
                       screens that have been touched.  Stepping the scroll
                       fraction directly is the same thing the notch would do
                       once that flag is up. */
                    ((unsigned char *)in2)[0x31] |= 0x10;
                    {
                        void (*sst2)(void *, float) = nc_sym("_ZN13ScrollingPane10setScrollTEf");
                        float t1 = *(float *)((char *)in2 + 0x2cc) +
                                   (up > 0 ? -0.25f : 0.25f);
                        if (t1 < 0.0f) t1 = 0.0f;
                        if (t1 > 1.0f) t1 = 1.0f;
                        if (sst2) sst2(in2, t1);
                    }
                }
                if (getenv("NINE_WHEELDBG")) {
                    printf("optwheel: up=%d pane=%p in=%p packed=%d off %.2f -> %.2f t %.3f\n",
                           up, ip, in2, packed, (double)o0, (double)off3[1], (double)t0f);
                    fflush(stdout);
                }
                return 1;
            }
            /* 0.15/0.16 keep the class but build the page out of holo JSON, so
               the only wheel path left there is the drag a finger would make.
               Queued, because the drag has to be played from the frame loop. */
            g_wheel_drag_pending = up > 0 ? 1 : -1;
            return 1;
        }
    }
    /* The inventory keeps its grids outside the screen's +0xd4 slot and picks
       the live one from its own tab index, so neither the pane scan nor +0xd4
       ever finds them (that is why the creative item list ignored the wheel).
       Its own handleScrollWheel already resolves the current tab's pane - the
       same dispatch the engine does on a device - so it is called directly.
       The skin pack page is the same story with a fixed slot (+0xa8). */
    {
        void *vt = nc_readable(scr) ? *(void **)scr : NULL;
        int is_inv = zinv && (vt == zinv || vt == (char *)zinv + 8);
        int is_skin = zskin && (vt == zskin || vt == (char *)zskin + 8);
        if (is_inv || is_skin) {
            void (*hsw)(void *, float) = nc_sym(is_inv
                ? "_ZN15InventoryScreen17handleScrollWheelEf"
                : "_ZN18ShowSkinPackScreen17handleScrollWheelEf");
            if (hsw) {
                void *p;
                if (is_inv) {
                    int tab = *(int *)((char *)scr + 0x268);
                    p = *(void **)((char *)scr + 0x14c + tab * 8);
                } else {
                    p = *(void **)((char *)scr + 0xa8);
                }
                float t0 = (p && nc_readable(p)) ? *(float *)((char *)p + 0x2cc) : -1.0f;
                /* Same preconditions the option/world list needs: the pane has
                   to have measured its content and to be accepting pointer
                   input, and the parked cursor has to be inside its viewport,
                   otherwise the notch is dropped before setScrollT. */
                if (p && nc_readable(p)) {
                    void (*adj)(void *) = nc_sym("_ZN13ScrollingPane17adjustContentSizeEv");
                    int w = 0, h = 0;
                    if (adj) adj(p);
                    ((unsigned char *)p)[0x31] |= 0x10;
                    if (_window) {
                        SDL_GetWindowSize(_window, &w, &h);
                        if (w > 0 && h > 0) feed_mouse_move(w / 2, h / 2);
                    }
                }
                hsw(scr, up > 0 ? 1.0f : -1.0f);
                if (getenv("NINE_WHEELDBG")) {
                    float t1 = (p && nc_readable(p)) ? *(float *)((char *)p + 0x2cc) : -1.0f;
                    printf("%s: up=%d pane=%p t=%.3f -> %.3f\n",
                           is_inv ? "invwheel" : "skinwheel",
                           up, p, (double)t0, (double)t1);
                    fflush(stdout);
                }
                return 1;
            }
        }
    }
    /* The screen's own override is deliberately NOT called: every one of them
       reads its own member offsets (a different list field per screen class),
       so dispatching into them from here faults on the screens whose layout
       differs.  The list object is driven directly instead. */
    pane = *(void **)((char *)scr + 0xd4);
    /* The skins page is an OptionsScreen laid out without the plain options
       pane: +0xd4 stays null and the skin grid sits at +0xa8 (+0x8c is the
       scroll container around the category list, which is what made a notch
       there open the language page). */
    if (!pane) {
        void *vt2 = nc_readable(scr) ? *(void **)scr : NULL;
        void *zopt = nc_sym("_ZTV13OptionsScreen");
        void *zsp = nc_sym("_ZTV17SkinsPaneStandard");
        if (zopt && (vt2 == zopt || vt2 == (char *)zopt + 8)) {
            void *g = nc_scan_vtable(scr, 0x400, zsp);
            if (g) pane = g;
        }
    }
    /* The JSON UI screens leave a float (1.0f) in that slot rather than a list
       object.  A pointer is only trusted once its vtable is one of the three
       pane classes; anything else means this screen keeps its list elsewhere. */
    if (pane) {
        void *vt = nc_readable(pane) ? *(void **)pane : NULL;
        void *zv = nc_sym("_ZTV17SkinsPaneStandard");
        if (!((zp && (vt == zp || vt == (char *)zp + 8)) ||
              (zo && (vt == zo || vt == (char *)zo + 8)) ||
              (zs && (vt == zs || vt == (char *)zs + 8)) ||
              (zv && (vt == zv || vt == (char *)zv + 8)))) pane = NULL;
    }
    if (!pane) pane = nc_pane_of(scr);
    if (pane) {
        void *vt = nc_readable(pane) ? *(void **)pane : NULL;
        void *zv = nc_sym("_ZTV17SkinsPaneStandard");
        if (!((zp && (vt == zp || vt == (char *)zp + 8)) ||
              (zo && (vt == zo || vt == (char *)zo + 8)) ||
              (zs && (vt == zs || vt == (char *)zs + 8)) ||
              (zv && (vt == zv || vt == (char *)zv + 8)))) pane = NULL;
    }
    if (getenv("NINE_WHEELDBG")) {
        printf("wheel: up=%d scr=%p pane=%p panevt=%p\n", up, scr, pane,
               pane ? *(void **)pane : NULL);
        fflush(stdout);
    }
    if (!pane) {
        /* Screens that keep no pointer in their own fields (the language list
           is one) still own a real list object - it is just reached through a
           group or a layout helper instead of a member.  Finding it lets those
           screens scroll by exactly the same notch step as every other page,
           instead of falling back to a synthetic drag that feels different. */
        static const char *listcls[] = {
            "_ZTV17SkinsPaneStandard", "_ZTV13ScrollingPane", "_ZTV11OptionsPane"
        };
        int li;
        for (li = 0; li < 3 && !pane; li++) {
            void *zt = nc_sym(listcls[li]);
            if (zt) pane = nc_scan_vtable(scr, 0x600, zt);
        }
        if (pane && getenv("NINE_WHEELDBG")) {
            printf("wheel: adopted %s\n", listcls[li - 1]);
            fflush(stdout);
        }
    }
    if (!pane) {
        /* 0.13 - 0.15 keep the list inside the screen's own JSON layout: neither
           the +0xd4 slot nor the class-name scan finds it (their pane classes
           are subclasses, so the vtable never compares equal), and they ship no
           ScreenView to send scroll events through.  Locate it by behaviour
           instead: walk the screen's members for a pointer whose vtable contains
           ScrollingPane::scrollDownBy, then step that pane directly. */
        void *down = nc_sym("_ZN13ScrollingPane12scrollDownByEf");
        void *upby = nc_sym("_ZN13ScrollingPane10scrollUpByEf");
        if (down) {
            int off;
            for (off = 0; off < 0x600 && !pane; off += 4) {
                void *cand = *(void **)((char *)scr + off);
                void **vt;
                int slot;
                if (!cand || !nc_readable(cand)) continue;
                vt = *(void ***)cand;
                if (!vt || !nc_readable(vt)) continue;
                for (slot = 0; slot < 48; slot++) {
                    if (vt[slot] == down) { pane = cand; break; }
                }
            }
            if (pane) {
                void (*adj)(void *) = nc_sym("_ZN13ScrollingPane17adjustContentSizeEv");
                int w = 0, h = 0;
                if (adj) adj(pane);
                if (_window) {
                    SDL_GetWindowSize(_window, &w, &h);
                    if (w > 0 && h > 0) feed_mouse_move(w - 6, h / 2);
                }
                if (up > 0 && upby) ((void (*)(void *, float))upby)(pane, 1.0f);
                else ((void (*)(void *, float))down)(pane, 1.0f);
                if (getenv("NINE_WHEELDBG")) {
                    printf("wheel: scrollBy up=%d pane=%p (off %x)\n", up, pane, off - 4);
                    fflush(stdout);
                }
                return 1;
            }
        }
    }
    if (!pane) {
        /* JSON UI pages (the language picker is one) scroll through
           ScreenView's own scroll-event sender - the very call the engine makes
           when a finger swipes or a notch arrives.  Driving that directly moves
           the content on the same frame, instead of replaying a synthetic drag
           that only lands after the finger is lifted. */
        void (*send)(void *, float, float) =
            nc_sym("_ZN10ScreenView17_sendScrollEventsEff");
        if (nc_drag_screen() && send) {
            send(scr, 0.0f, up > 0 ? 5.0f : -5.0f);
            if (getenv("NINE_WHEELDBG")) {
                printf("wheel: scrollEvents up=%d\n", up);
                fflush(stdout);
            }
            return 1;
        }
        if (nc_drag_screen()) {
            nc_drag_begin(up);
            return 1;
        }
        /* Engine-native touch builds (0.13 - 0.16) scroll their JSON lists by
           following a finger, and the wheel is the only thing missing: replaying
           the notch as a short touch drag is exactly what a phone does, and it is
           the one path that works on every one of those pages (their screen
           classes are subclasses, so the ScreenView test above misses them). */
        if (g_touch_seed) {
            nc_drag_begin(up);
            return 1;
        }
        return 0;
    }
    /* The scroll position lives on the pane itself - OptionsPane is a
       PackedScrollContainer, and every ScrollingPane has the same two calls -
       so stepping it directly is the one path that works for all of them.
       (Its +0x5c member is not the inner pane on this build; it holds a
       controller button renderer, which is why forwarding through it never
       moved the language or the world list.) */
    /* The exact path OptionsScreen::handleScrollWheel takes on a device: park
       the pointer over the list and let the container hand the notch to its
       inner ScrollingPane.  That inner call is the only one that both moves the
       content and re-places the items (it goes through setScrollT and the
       refresh pass), which is why writing the offset field or calling
       setContentOffset on its own never made the page move.  The pointer has to
       be inside the list rectangle: the pane ignores a notch that arrives with
       the cursor somewhere else. */
    {
        int w = 0, h = 0;
        void (*pf)(void *, float);
        int r1 = 0, r2 = 0;
        if (!_window) return 0;
        SDL_GetWindowSize(_window, &w, &h);
        if (w <= 0 || h <= 0) return 0;
        /* Park the pointer on the scroll bar rather than over the rows: the
           notch still reaches the list, but no row sits under the cursor, so
           nothing can be taken as a hit and selected. */
        feed_mouse_move(w - 6, h / 2);
        pf = nc_sym("_ZN21PackedScrollContainer16handleMouseInputEf");
        if (!pf) return 0;
        {
            /* setScrollT clamps against the content height the pane last
               measured, and that only happens inside adjustContentSize, so the
               measurement is refreshed first.  The notch then goes to the inner
               ScrollingPane directly - the container's forwarder only passes it
               on when that member is the pane it expects, and some lists (the
               world list) hang something else there. */
            void *inner = *(void **)((char *)pane + 0x5c);
            /* The skin grid is the ScrollingPane itself, not a container that
               owns one. */
            if (zs && *(void **)pane == zs) inner = pane;
            int is_pane = inner && zs &&
                          (*(void **)inner == zs || *(void **)inner == (char *)zs + 8);
            {
                void *zv = nc_sym("_ZTV17SkinsPaneStandard");
                if (!is_pane && inner && zv &&
                    (*(void **)inner == zv || *(void **)inner == (char *)zv + 8))
                    is_pane = 1;
                if (!is_pane && zv &&
                    (*(void **)pane == zv || *(void **)pane == (char *)zv + 8)) {
                    inner = pane;
                    is_pane = 1;
                }
            }
            if (is_pane) {
                void (*adj)(void *) = nc_sym("_ZN13ScrollingPane17adjustContentSizeEv");
                void (*iph)(void *, float) = nc_sym("_ZN13ScrollingPane16handleMouseInputEf");
                if (adj) adj(inner);
                /* Bit 4 of +0x31 is "accepts pointer input"; the mobile screens
                   set it while laying out for touch, and a pane that has not
                   taken a pointer event yet ignores the notch once and clears it
                   again, so the flag is re-asserted and a no-op notch is retried
                   once - the same notch must not land twice. */
                ((unsigned char *)inner)[0x31] |= 0x10;
                if (iph) {
                    float t0 = *(float *)((char *)inner + 0x2cc);
                    r1 = ((char (*)(void *, float))iph)(inner, up > 0 ? 1.0f : -1.0f);
                    if (!r1 && *(float *)((char *)inner + 0x2cc) == t0) {
                        ((unsigned char *)inner)[0x31] |= 0x10;
                        r1 = ((char (*)(void *, float))iph)(inner, up > 0 ? 1.0f : -1.0f);
                    }
                    /* A pane whose viewport rectangle does not cover the parked
                       pointer drops the notch before it ever reaches setScrollT.
                       The notch then goes straight to setScrollT, which is the
                       whole of what a hit would have done anyway. */
                    if (!r1 && *(float *)((char *)inner + 0x2cc) == t0) {
                        void (*sst)(void *, float) = nc_sym("_ZN13ScrollingPane10setScrollTEf");
                        if (sst) {
                            float nt = t0 + (up > 0 ? -0.1f : 0.1f);
                            if (nt < 0.0f) nt = 0.0f;
                            if (nt > 1.0f) nt = 1.0f;
                            sst(inner, nt);
                            if (*(float *)((char *)inner + 0x2cc) != t0) r1 = 1;
                        }
                    }
                }
            } else {
                r1 = ((char (*)(void *, float))pf)(pane, up > 0 ? 1.0f : -1.0f);
            }
        }
        {
            void *inner = *(void **)((char *)pane + 0x5c);
            if (inner && getenv("NINE_WHEELDBG"))
                printf("inner: t=%f n=%d ih=%d vp=%d more=%d\n",
                       (double)*(float *)((char *)inner + 0x2cc),
                       *(int *)((char *)inner + 0x84),
                       *(int *)((char *)inner + 0x38),
                       *(int *)((char *)inner + 0x64),
                       ((char (*)(void *))nc_sym("_ZNK13ScrollingPane26thereAreMoreItemsToDisplayEv"))(inner));
        }
        if (getenv("NINE_WHEELDBG")) {
            void *vt = *(void **)pane;
            void *in5c = *(void **)((char *)pane + 0x5c);
            static const char *cands[] = {
                "_ZTV11OptionsPane", "_ZTV21PackedScrollContainer", "_ZTV13ScrollingPane",
                "_ZTV24ControllerButtonRenderer", "_ZTV9UIControl", "_ZTV12OptionsGroup",
                "_ZTV14NinePatchLayer", "_ZTV18TouchAreaControl"
            };
            const char *nm = "?", *nm5 = "?";
            unsigned c;
            for (c = 0; c < sizeof cands / sizeof cands[0]; c++) {
                void *z = nc_sym(cands[c]);
                if (!z) continue;
                if (vt == z || vt == (char *)z + 8) nm = cands[c];
                if (in5c && (*(void **)in5c == z || *(void **)in5c == (char *)z + 8)) nm5 = cands[c];
            }
            printf("pane: class=%s vt=%p in5c=%p class5=%s p31=%02x r1=%d r2=%d mouse=%d,%d\n",
                   nm, vt, in5c, nm5, ((unsigned char *)pane)[0x31], r1, r2, w / 2, h / 2);
            fflush(stdout);
        }
        if (getenv("NINE_WHEELTEST")) {
            void *in = *(void **)((char *)pane + 0x5c);
            void (*sst)(void *, float) = nc_sym("_ZN13ScrollingPane10setScrollTEf");
            float t0 = in ? *(float *)((char *)in + 0x2cc) : -1.0f;
            void *downf = nc_sym("_ZN13ScrollingPane12scrollDownByEf");
            int off;
            for (off = 0; off < 0x600; off += 4) {
                void *cand = *(void **)((char *)scr + off);
                void **vt;
                int slot, hit = 0;
                if (!cand || !nc_readable(cand) || !nc_readable((char *)cand + 4)) continue;
                vt = *(void ***)cand;
                if (!vt || !nc_readable(vt)) continue;
                for (slot = 0; slot < 64; slot++) if (downf && vt[slot] == downf) { hit = 1; break; }
                if (!hit) continue;
                printf("cand: off=%x obj=%p vt=%p t=%.3f n=%d res=%d vp=%d\n", off, cand, vt,
                       (double)*(float *)((char *)cand + 0x2cc),
                       *(int *)((char *)cand + 0x84), *(int *)((char *)cand + 0x38),
                       *(int *)((char *)cand + 0x64));
            }
            fflush(stdout);
            if (in && sst) {
                sst(in, 0.9f);
                printf("wtest: pane=%p in=%p t %.3f -> %.3f (r1=%d)\n",
                       pane, in, (double)t0,
                       (double)*(float *)((char *)in + 0x2cc), r1);
                fflush(stdout);
            }
            if (in) {
                int o2;
                printf("wtest: fields n=%d vp=%d res=%d clip=%d\n",
                       *(int *)((char *)in + 0x84), *(int *)((char *)in + 0x38),
                       *(int *)((char *)in + 0x64), *(int *)((char *)in + 0xa8));
                for (o2 = 0; o2 < 0x320; o2 += 4) {
                    float f = *(float *)((char *)in + o2);
                    if (f > 0.0f && f <= 1.0f && nc_readable((char *)in + o2))
                        printf("wtest: inner+%x f=%.4f\n", o2, (double)f);
                }
                fflush(stdout);
            }
        }
        return (r1 || r2) ? 1 : 0;
    }
}

/* The language picker writes nothing back on its own - 0.14 keeps the choice
   in the entry screen only - so the current localization is mirrored into
   options.txt here, and the startup path above reads it back. */
static int nc_readable(const void *p);
static void set_option_line(const char *key, const char *value);

static void nc_sync_language(int force) {
    static void *(*p_cur)(void);
    static int inited, seen;
    static char last[32];
    void *loc;
    const char *code;
    if (!inited) {
        inited = 1;
        p_cur = nc_sym("_ZN4I18n18getCurrentLanguageEv");
    }
    if (version_id >= version_id_0_16_0 && !getenv("NINE_LANGSYNC")) return;
    if (!p_cur) return;
    if (version_id >= version_id_0_16_0) {
        /* 0.16 spells this as `Localization* getCurrentLanguage()` with a hidden
           return slot and `ret $4`: calling it as a plain pointer-returning
           function left the sret argument as whatever sat on the stack and the
           body wrote the language object through it (fatal write, and every
           later localization call then ran on a wrecked frame). */
        void (*p_sret)(void **) = (void (*)(void **))p_cur;
        loc = NULL;
        p_sret(&loc);
    } else {
        loc = p_cur();
    }
    if (!loc || !nc_readable(loc)) return;
    code = *(const char **)((char *)loc + 8);
    if (version_id >= version_id_0_16_0) {
        /* gnustl's COW `_Rep` is {length, capacity, refcount, data[]}, so the
           characters start at +12; 0.14's single-word string only exposed the
           `_Rep` at +8.  Pick whichever word actually looks like text. */
        const char *alt = *(const char **)((char *)loc + 12);
        if (alt && nc_readable(alt) && alt[0] && !(code && nc_readable(code) && code[0])) {
            code = alt;
        }
    }
    if (!code || !nc_readable(code)) return;
    if (!seen) {
        seen = 1;
        strncpy(last, code, sizeof(last) - 1);
        last[sizeof(last) - 1] = 0;
        if (!force) return;
    } else if (strncmp(last, code, sizeof(last) - 1) != 0 || force) {
        strncpy(last, code, sizeof(last) - 1);
        last[sizeof(last) - 1] = 0;
        set_option_line("game_language", last);
    }
}

static int nc_readable(const void *p) {
#ifdef _WIN32
    /* VirtualQuery is a syscall, and the screen scans below ask about hundreds
       of addresses per call - that alone kept a core busy.  One query per
       allocation region answers every later question about that region, since
       protection is a property of the region, not of the page. */
    static uintptr_t lo = 0, hi = 0;
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t a;
    if (!p) return 0;
    a = (uintptr_t)p;
    if (a >= lo && a < hi) return 1;
    if (!VirtualQuery(p, &mbi, sizeof mbi)) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    lo = (uintptr_t)mbi.BaseAddress;
    hi = lo + mbi.RegionSize;
    return 1;
#else
    return p != NULL;
#endif
}

/* The skin picker is a fixed grid with no ScrollingPane at all - the pane it
   owns (SkinsPaneStandard) only knows how to step its selection in a
   direction, which is what the controller d-pad drives on a device.  The wheel
   is routed through the same call so it at least walks the grid. */
static void *nc_scan_vtable(void *base, int span, void *ztv) {
    int off;
    if (!ztv || !base) return NULL;
    for (off = 0; off < span; off += (int)sizeof(void *)) {
        char *slot = (char *)base + off;
        void *cand;
        if (!nc_readable(slot)) break;
        cand = *(void **)slot;
        if (!cand || !nc_readable(cand)) continue;
        if (*(void **)cand == ztv || *(void **)cand == (char *)ztv + 8) return cand;
    }
    return NULL;
}

static int nc_skin_scroll(int up) {
    static void *zs, *zsp;
    void *scr = nc_current_screen();
    void *vt, *pane;
    void (*sel)(void *, int);
    if (!scr || !nc_readable(scr)) return 0;
    if (!zs) {
        zs = nc_sym("_ZTV20SelectSkinTypeScreen");
        zsp = nc_sym("_ZTV17SkinsPaneStandard");
    }
    vt = *(void **)scr;
    if (getenv("NINE_WHEELDBG")) {
        printf("skin: vt=%p want=%p\n", vt, zs);
        fflush(stdout);
    }
    if (!zs || !(vt == zs || vt == (char *)zs + 8)) return 0;
    pane = nc_scan_vtable(scr, 0x400, zsp);
    if (getenv("NINE_WHEELDBG")) {
        printf("skin: scr=%p vt=%p pane=%p\n", scr, vt, pane);
        fflush(stdout);
    }
    if (!pane) return 0;
    sel = nc_sym("_ZN17SkinsPaneStandard22_selectSkinInDirectionE14StickDirection");
    if (!sel) return 0;
    sel(pane, up > 0 ? 0 : 1);
    return 1;
}

static void *nc_scan_inventory(void *base, int span) {
    static void *ztv;
    int off;
    if (!ztv) ztv = nc_sym("_ZTV9Inventory");
    if (!ztv || !base) return NULL;
    for (off = 0; off < span; off += (int)sizeof(void *)) {
        char *slot = (char *)base + off;
        void *cand;
        if (!nc_readable(slot)) break;
        cand = *(void **)slot;
        if (!cand || !nc_readable(cand)) continue;
        if (*(void **)cand == ztv) return cand;
    }
    return NULL;
}

/* The player's Inventory found by its vtable - Inventory::selectSlot is the
   function the engine's own hotbar uses, so this steps slots exactly like the
   wheel and the number row do in 0.11.  It is reached either straight from the
   player, or through the menu / container model that own it. */
/* Sneak state lives in two places in 0.14: the flags the entity reports (what
   the camera and the model read) and MoveInputHandler's own sneak bit at +0x4e,
   which is what the movement tick consults.  Writing only the flags gets wiped
   by the very next tick, so both are written - and the frame loop re-sends while
   SHIFT is held, exactly like a device that keeps reporting the key down. */
static void *nc_move_input(void) {
    static void *vt;
    char *ih;
    int off;
    if (!vt) vt = nc_sym("_ZTV16MoveInputHandler");
    if (!vt || !ninecraft_app) return NULL;
    ih = *(char **)((char *)ninecraft_app + 0x124);
    if (!ih || !nc_readable(ih)) return NULL;
    for (off = 0; off < 0x400; off += (int)sizeof(void *)) {
        char *p, *v;
        if (!nc_readable(ih + off + 8)) break;
        p = *(char **)(ih + off);
        if (!p || !nc_readable(p + 0x4e)) continue;
        v = *(char **)p;
        if (v == (char *)vt || v == (char *)vt + 8) return p;
    }
    return NULL;
}

/* Sneak.  MoveInputHandler copies +0x4e into the sneak output on every tick
   (see tick() @0x3fd3b0: movzx [esi+0x4e] -> [esi+0x3c]), so writing the input
   bit once is enough.  Calling LocalPlayer::setSneaking every frame is what
   broke walking: it re-runs the whole pose/collision update while the player is
   moving, and the movement got dropped.  It now runs only on the transition,
   like the engine's own button does. */
static void nc_sneak(int on) {
    void *mi = nc_move_input();
    /* Only the input bit: MoveInputHandler copies +0x4e into the sneak output
       on every tick, exactly like a held button.  LocalPlayer::setSneaking is
       not called - on 0.14 it runs a pose/collision pass that leaves the
       movement handler dead, which is the "press SHIFT once and every other
       key stops working until you press it again" report. */
    if (mi) *(char *)((char *)mi + 0x4e) = on ? 1 : 0;
}

/* Drop one item.  This is the pre-0.11 implementation copied over verbatim:
   clone the selected slot, set the clone's count to one, take one off the slot,
   release the slot when it runs out, and hand the clone to LocalPlayer::drop.
   Inventory::doDrop looked like the natural call but it re-adds the stack on
   0.14, which showed up as Q duplicating items. */
static void *nc_player_inventory(void);
static int nc_drop_one(void) {
    void *inv = nc_player_inventory();
    void *lp = ninecraft_local_player();
    void *get_item = nc_sym("_ZNK9Inventory15getSelectedItemEv");
    void *isnull = nc_sym("_ZNK12ItemInstance6isNullEv");
    void *clone = nc_sym("_ZN12ItemInstance5cloneEPKS_");
    void *drop = nc_sym("_ZN11LocalPlayer4dropEPK12ItemInstanceb");
    void *item, *copy;
    if (!inv || !lp || !get_item || !clone || !drop) return 0;
    item = ((void *(*)(void *))get_item)(inv);
    if (!item) return 0;
    if (isnull && ((char (*)(void *))isnull)(item)) return 0;
    copy = ((void *(*)(void *, void *))clone)(item, NULL);
    if (!copy) return 0;
    *(signed char *)copy = 1;
    *(signed char *)item -= 1;
    if (*(signed char *)item < 1) {
        /* 0.14 renamed FillingContainer::release to _release; the slot index is
           found the same way - by identity with the pointer from the slot. */
        int (*count)(void *) = (int (*)(void *))nc_sym("_ZNK16FillingContainer19getLinkedSlotsCountEv");
        void *(*linked)(void *, int) = (void *(*)(void *, int))nc_sym("_ZNK16FillingContainer9getLinkedEi");
        void (*release)(void *, int) = (void (*)(void *, int))nc_sym("_ZN16FillingContainer8_releaseEi");
        if (count && linked && release) {
            int i, n = count(inv);
            for (i = 0; i < n; i++) {
                if (linked(inv, i) == item) { release(inv, i); break; }
            }
        }
    }
    ((void (*)(void *, void *, int))drop)(lp, copy, 0);
    return 1;
}

/* The class name in the symbol table is the reliable handle: this build does
   not export the vtable objects, so comparing against _ZTV10ChatScreen always
   came up empty.  ChatScreen is the class whose text entry is
   ChatScreen::handleTextChar, which sits in the shared handleTextChar slot. */
static int nc_chat_active(void) {
    static void *fn;
    void *scr = nc_current_screen();
    void **vt;
    if (!scr) return 0;
    if (!fn) fn = nc_sym("_ZN10ChatScreen14handleTextCharERKSsb");
    vt = *(void ***)scr;
    return fn && vt && vt[0x64 / 4] == fn;
}

/* Sprint lives in the same block: +0x4f is the sprint input, +0x3d its output
   (movzx [esi+0x4f] -> [esi+0x3d] at the top of tick).  No Mob::setSprinting
   call is needed - the input bit alone is what the engine's run key sets. */
static void nc_sprint(int on) {
    void *mi = nc_move_input();
    if (mi) *(char *)((char *)mi + 0x4f) = on ? 1 : 0;
}

/* The player's Inventory found by its vtable - Inventory::selectSlot is the
   function the engine's own hotbar uses, so this steps slots exactly like the
   wheel and the number row do in 0.11.  It is reached either straight from the
   player, or through the menu / container model that own it. */
static void *nc_player_inventory(void) {
    char *holder;
    if (!ninecraft_app || !nc_readable((char *)ninecraft_app + 0x120)) return NULL;
    holder = *(char **)((char *)ninecraft_app + 0x120);
    if (!holder || !nc_readable(holder + 0xd94)) return NULL;
    {
        void *inv = *(void **)(holder + 0xd94);
        return (inv && nc_readable(inv)) ? inv : NULL;
    }
}

#ifdef _WIN32
/* The HUD's screen controller - the object that owns the hotbar highlight.  In
   0.14 the live screen holds it as a shared_ptr at +0x4c, which is exactly where
   the engine's own slot-selection event handler takes it from.  Read-only
   lookup, and the vtable word is checked before anything is called on it. */
static void *nc_hud_controller(void) {
    static void *get_screen, *vt;
    void *scr, *ctl;
    int off;
    if (!get_screen) {
        get_screen = nc_sym("_ZN15MinecraftClient9getScreenEv");
        vt = nc_sym("_ZTV19HudScreenController");
    }
    if (!get_screen || !vt || !ninecraft_app) return NULL;
    scr = ((void *(*)(void *))get_screen)(ninecraft_app);
    if (!scr) return NULL;
    ctl = nc_readable((char *)scr + 0x50) ? *(void **)((char *)scr + 0x4c) : NULL;
    if (ctl && nc_readable(ctl) &&
        (*(void **)ctl == vt || *(void **)ctl == (char *)vt + 8)) return ctl;
    /* The member offset is not the same on every screen this build installs, so
       fall back to finding the controller by its vtable - read-only. */
    for (off = 0; off < 0x400; off += 4) {
        void *p;
        if (!nc_readable((char *)scr + off + 4)) break;
        p = *(void **)((char *)scr + off);
        if (!p || !nc_readable(p)) continue;
        if (*(void **)p == vt || *(void **)p == (char *)vt + 8) return p;
    }
    return NULL;
}
#endif

static int g_hud_refresh_frames;
static void nc_hud_refresh(void) {
    static void *rf, *bc;
    void *ctl = nc_hud_controller();
    void *mgr;
    if (!ctl) return;
    /* Both halves go to the container manager at +0x114: _refreshHotbar rebuilds
       the bar, broadcastContainerChanges is what pushes the new selection into
       the JSON UI bindings.  The second one is the piece that was missing - the
       index changed but the bound highlight kept its old value. */
    if (!nc_readable((char *)ctl + 0x118)) return;
    mgr = *(void **)((char *)ctl + 0x114);
    if (!mgr) return;
    if (!rf) rf = nc_sym("_ZN19HudScreenController14_refreshHotbarEv");
    if (!bc) bc = nc_sym("_ZN19HudScreenController26_broadcastContainerChangesEv");
    if (rf) ((void (*)(void *))rf)(ctl);
    if (bc) ((void (*)(void *))bc)(ctl);
    /* The highlight is a JSON UI binding, and the HUD only re-binds it when
       ContainerManagerController says something changed.  Picking an empty
       slot changes no item, so nothing set that flag and the box kept its old
       position - the index moved, the frame did not.  +0x38 is the dirty byte
       HudScreenController::tick reads through getAndResetContainerDirty()
       (it ORs bit 1 into its own result, i.e. "rebind"): set it and the very
       next tick rebuilds the bar with the current selection. */
    *(volatile unsigned char *)((char *)mgr + 0x38) = 1;
}

/* Selecting a slot has two halves in 0.14: the inventory truth, and the HUD
   highlight.  HudScreenController::_handleSlotSelection ends in _selectSlot
   itself (it validates the slot first, then writes the inventory), and
   _refreshHotbar rebuilds the bar, so going through them keeps truth and
   pixels in step. */
static int nc_select_slot(int i) {
    static void *fn, *sel;
    if (!sel) sel = nc_sym("_ZN19HudScreenController11_selectSlotEi");
    if (!fn) fn = nc_sym("_ZN9Inventory10selectSlotEi");
#ifdef _WIN32
    {
        void *ctl = nc_hud_controller();
        if (getenv("NINE_HUDDBG")) {
            void *mgr = nc_readable((char *)ctl + 0x118) ? *(void **)((char *)ctl + 0x114) : NULL;
            printf("hud: slot=%d ctl=%p sel=%p mgr=%p\n", i, ctl, sel, mgr);
            fflush(stdout);
        }
        /* _selectSlot is the whole of the engine's own selection step - it clears
           the input-delay field and writes the inventory index - and unlike
           _handleSlotSelection it has no valid-slot gate in front of it, which is
           exactly the difference between a filled slot (where the highlight
           followed) and an EMPTY one (where it never did). */
        if (ctl && sel) {
            ((void (*)(void *, int))sel)(ctl, i);
            nc_hud_refresh();
            g_hud_refresh_frames = 2;
            return 1;
        }
    }
#endif
    if (!fn || !nc_player_inventory()) return 0;
    ((void (*)(void *, int))fn)(nc_player_inventory(), i);
    return 1;
}

static int nc_selected_slot(void) {
    void *inv = nc_player_inventory();
    void *fn = nc_sym("_ZNK9Inventory15getSelectedSlotEv");
    if (!inv || !fn) return -1;
    return ((int (*)(void *))fn)(inv);
}
/* Hotbar slot through the HUD's own hit test: GuiData::getSlotPos gives the
   on-screen centre of a slot, updatePointerLocation + handleClick is exactly
   what a finger (or the 0.11 wheel) ends up doing there.  This is the one path
   that works on every layout, because the position comes from the HUD itself
   instead of a hard-coded rectangle. */
static int nc_hotbar_slot(int i) {
    /* The logical slot positions from getSlotPos are in the layout's own space,
       not in window pixels, so the synthetic click lands nowhere useful (it
       reports the slot it wanted, not the one it hit).  The inventory index is
       therefore written directly - the same call the HUD ends in, and the one
       that also covers empty slots, which the validated click path refuses. */
    if (i < 0 || i > 8) return 0;
    {
        int before = nc_selected_slot();
        int r = nc_select_slot(i);
        if (getenv("NINE_HUDDBG")) {
            printf("hotbar: %d -> %d (was %d)\n", i, nc_selected_slot(), before);
            fflush(stdout);
        }
        return r;
    }
}

static void *ninecraft_local_player(void);

/* The game actions, called through the engine's own handlers - the same entry
   points its on-screen buttons and physical input devices use.  This is where
   0.11's keyboard_feed(MCKEY_*) ends up on a build without a Keyboard object. */
static int nc_action(const char *name, int arg) {
    void *lp = ninecraft_local_player();
    if (!name) return 0;
    if (!strcmp(name, "dig")) { nc_act("_ZN15MinecraftClient32handleDestoryOrAttackButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "digup")) { nc_act("_ZN15MinecraftClient31handleAttackActionButtonReleaseEv", 0, 0); return 1; }
    if (!strcmp(name, "use")) { nc_act("_ZN15MinecraftClient32handleBuildOrInteractButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "useup")) { nc_act("_ZN15MinecraftClient30handleBuildActionButtonReleaseEv", 0, 0); return 1; }
    if (!strcmp(name, "interact")) { nc_act("_ZN15MinecraftClient25handleInteractButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "inv")) {
        double _t = prof_now();
        FILETIME c0, e0, k0, u0, c1, e1, k1, u1;
        double cpu0 = 0.0, cpu1 = 0.0;
        extern void android_alloc_stats(unsigned long *, unsigned long *, unsigned long *);
        extern void android_alloc_reset(void);
        unsigned long n0 = 0, b0 = 0, d0 = 0, n1 = 0, b1 = 0, d1 = 0;
        android_alloc_reset();
        if (GetThreadTimes(GetCurrentThread(), &c0, &e0, &k0, &u0))
            cpu0 = (double)(((ULONGLONG)k0.dwHighDateTime << 32 | k0.dwLowDateTime) +
                            ((ULONGLONG)u0.dwHighDateTime << 32 | u0.dwLowDateTime)) / 10000.0;
        nc_act("_ZN15MinecraftClient26handleInventoryButtonPressEv", 0, 0);
        android_alloc_stats(&n1, &b1, &d1);
        if (cpu0 > 0.0 && GetThreadTimes(GetCurrentThread(), &c1, &e1, &k1, &u1))
            cpu1 = (double)(((ULONGLONG)k1.dwHighDateTime << 32 | k1.dwLowDateTime) +
                            ((ULONGLONG)u1.dwHighDateTime << 32 | u1.dwLowDateTime)) / 10000.0;
        { double _d = prof_now() - _t;
          if (_d > 10.0) {
              printf("nc: inv push %.1fms threadcpu=%.1fms new=%lu/%lukB del=%lu\n",
                     _d, cpu1 - cpu0, n1, b1 >> 10, d1);
              fflush(stdout);
          }
        }
        return 1;
    }
    if (!strcmp(name, "craft")) {
        double _t = prof_now();
        nc_act("_ZN15MinecraftClient25handleCraftingButtonPressEv", 0, 0);
        { double _d = prof_now() - _t; if (_d > 10.0) printf("nc: craft push %.1fms\n", _d), fflush(stdout); }
        return 1;
    }
    if (!strcmp(name, "drop")) { nc_drop_one(); return 1; }
    if (!strcmp(name, "pause")) { nc_act("_ZN15MinecraftClient22handlePauseButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "hotbar")) return nc_hotbar_slot(arg);
    if (!strcmp(name, "slot")) {
        /* The engine's tap entry does not move the highlight on this build (the
           inventory index changes, the box does not), so the selection is made
           through _selectSlot, which does. */
        if (nc_select_slot(arg)) return 1;
        nc_act("_ZN15MinecraftClient27handleSlotSelectButtonPressEi", arg + 1, 1);
        return 1;
    }
    if (!strcmp(name, "move")) { nc_act("_ZN15MinecraftClient30handleInventoryMoveButtonPressEi", arg, 1); return 1; }
    if (!strcmp(name, "jump")) {
        /* The real jump key.  MoveInputHandler keeps its button state as plain
           bytes and its own tick turns them into the jumping output, so setting
           +0x4d is exactly "the jump button is down" - the engine then decides
           whether the player is on the ground, applies its own lift and clears
           the state on landing.  That is why it cannot double-jump in mid-air
           and why a held SPACE bounces the moment the feet touch again. */
        void *mi = nc_move_input();
        if (mi) *(char *)((char *)mi + 0x4d) = 1;
        if (!mi) {
            nc_call("_ZN3Mob10setJumpingEb", lp, 1, 1);
        }
        return 1;
    }
    if (!strcmp(name, "jumpoff")) {
        void *mi = nc_move_input();
        if (mi) *(char *)((char *)mi + 0x4d) = 0;
        nc_call("_ZN3Mob10setJumpingEb", lp, 0, 1);
        return 1;
    }
    if (!strcmp(name, "sneak")) { nc_sneak(1); return 1; }
    if (!strcmp(name, "stand")) { nc_sneak(0); return 1; }
    if (!strcmp(name, "sprint")) { nc_call("_ZN11LocalPlayer11setSprintingEb", lp, 1, 1); return 1; }
    if (!strcmp(name, "unsprint")) { nc_call("_ZN11LocalPlayer11setSprintingEb", lp, 0, 1); return 1; }
    if (!strcmp(name, "dropall")) { nc_act("_ZN15MinecraftClient24handleDropAllButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "back")) {
        /* The screen's own handler first, then close the top screen the way its
           own back button does. */
        void *scr = nc_current_screen();
        if (scr && nc_vcall("_ZN6Screen15handleBackEventEb", scr, 0)) return 1;
        void *get_chooser = nc_sym("_ZNK15MinecraftClient16getScreenChooserEv");
        void *chooser = (get_chooser && ninecraft_app)
                      ? ((void *(*)(void *))get_chooser)(ninecraft_app) : NULL;
        if (chooser) { nc_call("_ZN13ScreenChooser9popScreenEv", chooser, 0, 0); return 1; }
        nc_act("_ZN15MinecraftClient10handleBackEv", 0, 0);
        return 1;
    }
    if (!strcmp(name, "fly")) { nc_act("_ZN15MinecraftClient31handleToggleFlyFlastButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "thirdperson2")) { nc_act("_ZN15MinecraftClient38handleToggleThirdPersonViewButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "lang")) {        void *get_chooser = nc_sym("_ZNK15MinecraftClient16getScreenChooserEv");
        void *chooser = (get_chooser && ninecraft_app)
                      ? ((void *(*)(void *))get_chooser)(ninecraft_app) : NULL;
        if (!chooser) return 0;
        nc_call("_ZN13ScreenChooser18pushLanguageScreenEv", chooser, 0, 0);
        return 1;
    }
    if (!strcmp(name, "skin")) {
        void *get_chooser = nc_sym("_ZNK15MinecraftClient16getScreenChooserEv");
        void *chooser = (get_chooser && ninecraft_app)
                      ? ((void *(*)(void *))get_chooser)(ninecraft_app) : NULL;
        if (!chooser) return 0;
        nc_call("_ZN13ScreenChooser15pushSkinsScreenEv", chooser, 0, 0);
        return 1;
    }
    if (!strcmp(name, "rddown")) { nc_act("_ZN15MinecraftClient32handleDecreaseRenderDistanceButtonPressEv", 0, 0); return 1; }
    if (!strcmp(name, "inv2")) {
        void *get_chooser = nc_sym("_ZNK15MinecraftClient16getScreenChooserEv");
        void *chooser = (get_chooser && ninecraft_app)
                      ? ((void *(*)(void *))get_chooser)(ninecraft_app) : NULL;
        if (!chooser) return 0;
        nc_call("_ZN13ScreenChooser19pushInventoryScreenE12CraftingType", chooser, 0, 1);
        return 1;
    }
    if (!strcmp(name, "thirdperson")) { nc_act("_ZN15MinecraftClient38handleToggleThirdPersonViewButtonPressEv", 0, 0); return 1; }
    return 0;
}

static void feed_mouse_any(int button, int action, int x, int y) {    int mc_button = (button == SDL_BUTTON_LEFT ? 1 : (button == SDL_BUTTON_RIGHT ? 2 : 0));
    if (!mc_button) {
        return;
    }
    if (version_id >= version_id_0_13_0) {
        /* Same-frame delivery, the shape that works on this build: prime the
           pointer, deliver the button, keep the legacy MenuPointer in step, and
           let the engine's Mouse object follow the cursor.  g_in_input_feed
           stops the feed from re-entering itself when SDL pumps events from
           inside the engine update. */
        static int raw_px = 0, raw_py = 0;
        int sx = x, sy = y;
        if (g_in_input_feed) return;
        g_move_pending = 0;
        if (g_ui_w > 0 && g_ui_h > 0 && _window) {
            int dw = 0, dh = 0;
            SDL_GL_GetDrawableSize(_window, &dw, &dh);
            if (dw > 0 && dh > 0 && (dw != g_ui_w || dh != g_ui_h)) {
                sx = x * g_ui_w / dw;
                sy = y * g_ui_h / dh;
            }
        }
        if (getenv("NINE_TAPDBG")) {
            printf("tap: act=%d at %d,%d sx=%d,%d ui=%dx%d\n", action, x, y, sx, sy, g_ui_w, g_ui_h);
            fflush(stdout);
        }
        if (action == SDL_PRESSED) {
            /* The HUD pause button in the top-right corner is the one touch
               element 0.13 / 0.15 / 0.16 fault on when the event arrives from a
               mouse: the engine walks its touch control list with a pointer this
               synthetic tap leaves stale and reads through null.  Opening the
               pause screen through the same call the button makes keeps the
               corner working and is stable. */
            if (g_ui_w > 0 && g_ui_h > 0 && sx >= g_ui_w - 34 && sy <= 30) {
                int ing = ninecraft_is_in_game();
                if (getenv("NINE_TAPDBG"))
                    printf("tap: corner sx=%d sy=%d ui=%dx%d in_game=%d\n", sx, sy, g_ui_w, g_ui_h, ing), fflush(stdout);
                if (ing) { nc_action("pause", 0); return; }
            }
            /* In a level the two mouse buttons are the two game actions 0.11
               bound them to: left digs (held, at the crosshair), right uses
               (a tap).  A menu keeps the screen-click path below. */
            if (world_captured() && !g_touch_seed) {
                /* Exactly what 0.11 bound the two buttons to in a level: left is
                   destroy/attack, right is build/interact.  Both go through the
                   same MinecraftClient handlers the engine's own HUD buttons
                   call, and the release pairs with the matching release call so
                   a hold really is a hold. */
                if (button == SDL_BUTTON_LEFT) {
                    g_rclick_frames = 0;
                    nc_action("dig", 0);
                } else {
                    nc_action("use", 0);
                    g_rclick_frames = 3;   /* a tap, not a hold */
                }
                g_world_press_button = button;
                return;
            }
            /* Prime the pointer and press on the same frame.  The release goes
               out one frame later (see feed_pending_input): the engine commits
               the pointer list once per update, so a down and an up fed inside
               the same frame collapse into "never pressed" and the tap is lost. */
            raw_px = x; raw_py = y;
            g_rel_pending = 0;
            g_press_in_game = ninecraft_is_in_game();
            if (g_touch_seed) {
                /* Engine-native touch build: the coordinates travel inside the
                   DOWN event, so no priming move is needed.  That priming move
                   was the bug behind "clicking turns the camera to the right":
                   Multitouch treats the first move as a drag from wherever the
                   pointer last was (0,0 on the first tap), and the engine turned
                   the view by that whole delta.  Send DOWN alone. */
                g_in_input_feed = 1;
                touch_feed_0_13(0, x, y);
                menu_pointer_feed_0_13(sx, sy, 1);
                g_in_input_feed = 0;
                g_menu_press_active = 1;
                g_menu_press_x = raw_px;
                g_menu_press_y = raw_py;
                return;
            }
            g_in_input_feed = 1;
            touch_feed_0_13(2, x, y);
            touch_feed_0_13(0, x, y);
            menu_pointer_feed_0_13(sx, sy, 1);
            mouse_feed_desktop(0, 0, sx, sy, 0, 0);
            g_in_input_feed = 0;
            g_menu_press_active = 1;
            g_menu_press_x = raw_px;
            g_menu_press_y = raw_py;
        } else {
            if (g_touch_seed) {
                /* Touch build: the whole gesture is DOWN + UP with the same
                   coordinates, so it is delivered right here instead of going
                   through the pending-move path that exists to pair a desktop
                   press with its release. */
                g_in_input_feed = 1;
                menu_pointer_feed_0_13(x, y, 0);
                touch_feed_0_13(1, x, y);
                g_in_input_feed = 0;
                g_menu_press_active = 0;
                g_rel_pending = 0;
                return;
            }
            if (world_captured() && !g_touch_seed) {
                if (button == SDL_BUTTON_LEFT) nc_action("digup", 0);
                else nc_action("useup", 0);
                g_world_press_button = 0;
                return;
            }
            /* A press that began in a menu and only gets its release after the
               level has loaded belongs to the menu, not to the world: replaying
               it there is what pops the in-game pause screen on entry.  The
               screen that owns the press is gone though, so the pointer has to
               be cleared rather than simply dropped - a stale "held" pointer
               makes the next screen activate by itself. */
            if (g_press_in_game != ninecraft_is_in_game()) {
                menu_pointer_feed_0_13(raw_px, raw_py, 0);
                touch_feed_0_13(1, raw_px, raw_py);
                g_menu_press_active = 0;
                return;
            }
            g_rel_x = raw_px; g_rel_y = raw_py;
            g_rel_sx = sx; g_rel_sy = sy;
            g_rel_pending = 1;
            g_menu_press_active = 0;
        }
        return;
    }
    {
        static int fedbg = -1;
        if (fedbg < 0) fedbg = getenv("NINE_FEDBG") ? 1 : 0;
        if (fedbg) {
            printf("feed: hidden=%d mc=%d act=%d at %d,%d Mouse=%p Mfeed=%p MdevFeed=%p MtFeed=%p\n",
                   (int)mouse_pointer_hidden, mc_button, action, x, y,
                   android_dlsym(handle, "_ZN5Mouse9_instanceE"),
                   android_dlsym(handle, "_ZN5Mouse4feedEccss"),
                   android_dlsym(handle, "_ZN11MouseDevice4feedEccssss"),
                   android_dlsym(handle, "_ZN10Multitouch4feedEccssc"));
            fflush(stdout);
        }
    }
    if (version_id >= version_id_0_12_1) {
        static void *mouse_inst;
        if (!mouse_inst) mouse_inst = android_dlsym(handle, "_ZN5Mouse9_instanceE");
        mouse_device_feed_0_12(mouse_inst, (char)mc_button, (char)(action == SDL_PRESSED ? 1 : 0), (short)x, (short)y, 0, 0);
    } else if (!mouse_pointer_hidden) {
        if (version_id == version_id_0_1_0) {
            ((void (*)(int, int, int, int))android_dlsym(handle, "_ZN5Mouse4feedEiiii"))((int)mc_button, (int)(action == SDL_PRESSED ? 1 : 0), (int)x, (int)y);
        } else if (version_id >= version_id_0_6_0) {
            /* Prefer the library's own Mouse::feed / Multitouch::feed.  Writing
               the Mouse / Multitouch members ourselves assumes the 0.6 struct
               layout, which 0.11 has already outgrown; calling the real setters
               keeps the engine's own bookkeeping intact. */
            void *mfeed = android_dlsym(handle, "_ZN5Mouse4feedEccss");
            void *mtfeed = android_dlsym(handle, "_ZN10Multitouch4feedEccssc");
            char st = (char)(action == SDL_PRESSED ? 1 : 0);
            if (mfeed && mtfeed) {
                ((void (*)(char, char, short, short))mfeed)((char)mc_button, st, (short)x, (short)y);
                ((void (*)(char, char, short, short, char))mtfeed)((char)mc_button, st, (short)x, (short)y, 0);
                if (getenv("NINE_FEDBG")) {
                    printf("feedlib: btn=%d st=%d at %d,%d\n", mc_button, st, x, y);
                    fflush(stdout);
                }
            } else {
                mouse_device_feed_0_6(android_dlsym(handle, "_ZN5Mouse9_instanceE"), (char)mc_button, st, (short)x, (short)y, 0, 0);
                multitouch_feed_0_6((char)mc_button, st, (short)x, (short)y, 0);
            }
        } else if (version_id <= version_id_0_5_0_j && version_id >= version_id_0_2_1) {
            mouse_device_feed_0_2_1(android_dlsym(handle, "_ZN5Mouse9_instanceE"), (char)mc_button, (char)(action == SDL_PRESSED ? 1 : 0), (short)x, (short)y);
            multitouch_feed_0_2_1((char)mc_button, (char)(action == SDL_PRESSED ? 1 : 0), (short)x, (short)y, 0);
        } else if (version_id <= version_id_0_2_0_j && version_id >= version_id_0_1_0_touch) {
            mouse_device_feed_0_1(android_dlsym(handle, "_ZN5Mouse9_instanceE"), (char)mc_button, (char)(action == SDL_PRESSED ? 1 : 0), (short)x, (short)y);
            multitouch_feed_0_1((char)mc_button, (char)(action == SDL_PRESSED ? 1 : 0), (short)x, (short)y, 0);
        }
    } else {
        int game_keycode = mouseToGameKeyCode(button);

        if (action == SDL_PRESSED) {
            keyboard_feed(game_keycode, 1);
        } else if (action == SDL_RELEASED) {
            keyboard_feed(game_keycode, 0);
        }
    }
}

static int g_pulse_x = -1, g_pulse_y = -1, g_pulse_frames = 0, g_pulse_release = 0;
static void click_pulse_begin(int x, int y) {
    g_pulse_x = x; g_pulse_y = y; g_pulse_frames = 8; g_pulse_release = 0;
}
/* Re-assert a press for a few frames, then release: the legacy touch model
   clears its "pressed this update" flags every frame, so a single press posted
   between two frames can be dropped before the screen ever polls it. */
static void click_pulse_tick(void) {
    if (g_pulse_x < 0) return;
    if (!g_pulse_release) {
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, g_pulse_x, g_pulse_y);
        if (--g_pulse_frames <= 0) g_pulse_release = 1;
    } else {
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_RELEASED, g_pulse_x, g_pulse_y);
        g_pulse_x = -1;
    }
}

static void mouse_click_callback(struct SDL_Window *window, int button, int action, int x, int y) {
    (void)window;
    feed_mouse_any(button, action, x, y);
}

/* Scripted input driver, used for automated verification on a machine where
   synthetic window messages cannot reach SDL (no mouse focus).  Reads
   ninecraft_script.txt, one command per line:
       click X Y
       down X Y
       up X Y
       move X Y
       wait MS          (default 500 ms between commands) */
static int diag_off(void) {
    static int v = -1;
    if (v < 0) v = getenv("NINE_VERBOSE") ? 0 : 1;
    return v;
}

static int write_bmp(const char *path, int w, int h) {
    unsigned char *px = (unsigned char *)malloc((size_t)w * h * 4);
    FILE *f;
    if (!px) return 0;
    glReadPixels(0, 0, w, h, 0x1908, 0x1401, px);
    f = fopen(path, "wb");
    if (!f) { free(px); return 0; }
    {
        unsigned char hdr[54];
        unsigned int datasize = (unsigned int)w * h * 3;
        int y, x;
        memset(hdr, 0, 54);
        hdr[0] = 'B'; hdr[1] = 'M';
        *(unsigned int *)(hdr + 2) = 54 + datasize;
        *(unsigned int *)(hdr + 10) = 54;
        *(unsigned int *)(hdr + 14) = 40;
        *(int *)(hdr + 18) = w;
        *(int *)(hdr + 22) = h;
        *(short *)(hdr + 26) = 1;
        *(short *)(hdr + 28) = 24;
        *(unsigned int *)(hdr + 34) = datasize;
        fwrite(hdr, 1, 54, f);
        for (y = h - 1; y >= 0; y--) {
            for (x = 0; x < w; x++) {
                unsigned char p3[3];
                unsigned int o = (unsigned int)((y * w + x) * 4);
                p3[0] = px[o + 2]; p3[1] = px[o + 1]; p3[2] = px[o];
                fwrite(p3, 1, 3, f);
            }
        }
    }
    fclose(f);
    free(px);
    return 1;
}

void ninecraft_feed_view(float dx, float dy);
static void mouse_scroll_callback(struct SDL_Window *window, float xoffset, float yoffset, int direction);
void ninecraft_selftest_dir(float dx, float dz);
void ninecraft_selftest_jump(void);
void ninecraft_selftest_sneak(int on);
static void key_feed_code(int code, int st);
static void key_feed_modern(int sdlkey, int scancode, int down);
/* The key that opens a text box is also a character: SDL delivers TEXTINPUT
   for it in the same burst, so the chat box would open with a stray "t" (or
   "/") already typed.  Counting characters was fragile - Windows can deliver
   more than one TEXTINPUT for a single press (IME, key repeat) - so the
   suppression is a short window in time instead: everything the keyboard
   reports right after the opener is dropped. */
static unsigned int g_text_suppress_until = 0;
/* Frames to wait before typing the "/" that SDLK_SLASH promises: the chat
   screen builds its text box on its first layout pass. */
static int g_pending_chat_slash = 0;
/* Arrow keys pan the view (there is no pad on the desktop); CTRL sprints. */
static int g_look_key_x = 0, g_look_key_y = 0;
static void *ninecraft_local_player(void);

static void char_callback(struct SDL_Window *window, char *codepoint);
static void selftest_poll(void) {
    static int inited = 0, idx = 0, ncmd = 0;
    static char cmd[512][64];
    static unsigned int next_at = 0;
    static unsigned int rel_at = 0;
    static int rel_x = 0, rel_y = 0;
    unsigned int now;
    if (!inited) {
        FILE *f;
        char line[128];
        inited = 1;
        f = fopen("ninecraft_script.txt", "r");
        if (!f) return;
        while (fgets(line, sizeof line, f) && ncmd < 512) {
            char *p = line;
            size_t len = strlen(line);
            while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
            if (!len || line[0] == '#') continue;
            while (*p == ' ' || *p == '\t') ++p;
            if (!*p) continue;
            strncpy(cmd[ncmd], p, sizeof cmd[0] - 1);
            cmd[ncmd][sizeof cmd[0] - 1] = 0;
            ++ncmd;
        }
        fclose(f);
        next_at = SDL_GetTicks() + 4000;
        g_script_active = ncmd > 0;
        printf("selftest: %d commands loaded\n", ncmd);
        fflush(stdout);
    }
    now = SDL_GetTicks();
    if (rel_at && now >= rel_at) {
        feed_mouse_any(SDL_BUTTON_LEFT, SDL_RELEASED, rel_x, rel_y);
        rel_at = 0;
    }
    if (idx >= ncmd || now < next_at) return;
    {
        int x = 0, y = 0;
        char *c = cmd[idx];
        /* One press now, release a frame later: the same shape a real click
           produces, without the multi-frame re-press the "click" pulse uses. */
        if (!strncmp(c, "tap", 3)) {
            sscanf(c + 3, "%d %d", &x, &y);
            printf("selftest: tap %d,%d\n", x, y);
            fflush(stdout);
            feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, x, y);
            rel_x = x; rel_y = y; rel_at = now + 120;
            next_at = now + 200;
            idx++;
            return;
        }
        if (!strncmp(c, "look", 4)) {
            sscanf(c + 4, "%d %d", &x, &y);
            ninecraft_feed_view((float)x, (float)y);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "dir", 3)) {
            sscanf(c + 3, "%d %d", &x, &y);
            ninecraft_selftest_dir((float)x, (float)y);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "wait", 4)) {
            next_at = now + (unsigned int)atoi(c + 4);
            idx++;
            return;
        }
        if (!strncmp(c, "wheel", 5)) {
            int dir = atoi(c + 5);
            mouse_scroll_callback(_window, 0.0f, (float)dir, SDL_MOUSEWHEEL_NORMAL);
            next_at = now + 250;
            idx++;
            return;
        }
        if (!strncmp(c, "gdf", 3)) {
            void *get_gui = nc_sym("_ZN15MinecraftClient10getGuiDataEv");
            void *gd = get_gui ? ((void *(*)(void *))get_gui)(ninecraft_app) : NULL;
            if (gd) {
                int i;
                for (i = 0; i < 0x100; i += 4) {
                    float f = *(float *)((char *)gd + i);
                    int v = *(int *)((char *)gd + i);
                    if (f > 0.5f && f < 20.0f) printf("gd+%02x f=%.4f\n", i, f);
                    else if (v > 0 && v < 4000) printf("gd+%02x i=%d\n", i, v);
                }
            } else printf("gdf: no gui\n");
            fflush(stdout);
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "tstack", 6)) {
            tstack_dump();
            next_at = now + 300;
            idx++;
            return;
        }
        if (!strncmp(c, "gstat", 5)) {
            extern unsigned long gles_stat[12];
        extern unsigned long gles_dup[4];
            int i;
            for (i = 0; i < 12; i++) printf("gs%d=%lu ", i, gles_stat[i]);
            printf("\n");
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Fire a real explosion from the script so the TNT stall can be
           measured without placing and igniting anything by hand:
           boat N R -> N blasts of radius R centred a few blocks ahead.  Goes
           through Level::explode, i.e. exactly the path a lit TNT entity
           takes, and the prof lines right after it carry the frame cost. */
        if (!strncmp(c, "boom", 4) && c[4] != '2') {
            int n = 1, i, r = 6, dy = 2;
            void *lp = ninecraft_local_player();
            sscanf(c + 4, "%d %d %d", &n, &r, &dy);
            if (!lp) { next_at = now + 2000; return; }
            else {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void *(*getlevel)(void *) = nc_sym("_ZN11BlockSource8getLevelEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*explode)(void *, void *, void *, float *, float, int) =
                    nc_sym("_ZN5Level7explodeER11BlockSourceP6EntityRK4Vec3fb");
                void *region = getregion ? getregion(lp) : NULL;
                void *level = (region && getlevel) ? getlevel(region) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                printf("boom: region=%p level=%p fn=%p n=%d r=%d\n", region, level, (void *)explode, n, r);
                if (region && level && getpos && explode) {
                    unsigned t0 = SDL_GetTicks(), t1;
                    unsigned long long c0 = 0, c1 = 0, k0 = 0, k1 = 0;
                    FILETIME ft[4];
                    if (GetProcessTimes(GetCurrentProcess(), &ft[0], &ft[1], &ft[2], &ft[3])) {
                        c0 = ((unsigned long long)ft[2].dwHighDateTime << 32) | ft[2].dwLowDateTime;
                        k0 = ((unsigned long long)ft[3].dwHighDateTime << 32) | ft[3].dwLowDateTime;
                    }
                    getpos(v, lp);
                    v[1] += (float)dy;
                    for (i = 0; i < n; i++) explode(level, region, lp, v, (float)r, 0);
                    t1 = SDL_GetTicks();
                    if (GetProcessTimes(GetCurrentProcess(), &ft[0], &ft[1], &ft[2], &ft[3])) {
                        c1 = ((unsigned long long)ft[2].dwHighDateTime << 32) | ft[2].dwLowDateTime;
                        k1 = ((unsigned long long)ft[3].dwHighDateTime << 32) | ft[3].dwLowDateTime;
                    }
                    printf("boom: %d blasts r=%d in %u ms (cpu=%u ms kernel=%u ms)\n", n, r, t1 - t0,
                           (unsigned)((c1 - c0) / 10000ull), (unsigned)((k1 - k0) / 10000ull));
                }
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Cost of one block write, isolated from the explosion algorithm:
           wbench N -> N stone/air round trips 40 blocks above the head, where
           the result is invisible.  FullBlock is a two byte {id, data} passed
           by address, matching the engine's own call sites. */
        if (!strncmp(c, "wbench", 6)) {
            int n = atoi(c + 6), i, ok = 0;
            void *lp = ninecraft_local_player();
            if (lp) {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*bpos)(void *, float, float, float) = nc_sym("_ZN8BlockPosC1Efff");
                void (*setblock)(void *, void *, int, int) =
                    nc_sym("_ZN11BlockSource15setBlockAndDataERK8BlockPos9FullBlocki");
                void *region = getregion ? getregion(lp) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                printf("wbench: region=%p ctor=%p set=%p n=%d\n", region, (void *)bpos, (void *)setblock, n);
                if (region && getpos && bpos && setblock) {
                    unsigned t0, t1;
                    char pos[16];
                    unsigned char fb[4];
                    int bx, by, bz;
                    getpos(v, lp);
                    bx = (int)v[0];
                    by = (int)v[1] + 40;
                    bz = (int)v[2];
                    (void)fb;
                    t0 = SDL_GetTicks();
                    for (i = 0; i < n; i++) {
                        bpos(pos, (float)(bx + (i & 15)), (float)(by + ((i >> 8) & 7)), (float)(bz + ((i >> 4) & 15)));
                        setblock(region, pos, 2, 1);
                        setblock(region, pos, 1, 1);
                        ok += 2;
                    }
                    t1 = SDL_GetTicks();
                    printf("wbench: %d writes in %u ms (%.3f ms/write)\n", ok, t1 - t0, ok ? (double)(t1 - t0) / ok : 0.0);
                }
            } else printf("wbench: no player\n");
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Raw read cost: gbench N D -> N getBlock calls in a box D blocks wide
           around the head.  Isolates the chunk lookup from everything else. */
        if (!strncmp(c, "gbench", 6)) {
            int n = atoi(c + 6), d = 8, i;
            void *lp = ninecraft_local_player();
            if (lp) {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*bpos)(void *, float, float, float) = nc_sym("_ZN8BlockPosC1Efff");
                void *(*getblock)(void *, void *) = nc_sym("_ZN11BlockSource8getBlockERK8BlockPos");
                void *region = getregion ? getregion(lp) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                char pos[16];
                unsigned t0, t1;
                int bx, by, bz, hit = 0;
                getpos(v, lp);
                bx = (int)v[0]; by = (int)v[1]; bz = (int)v[2];
                t0 = SDL_GetTicks();
                for (i = 0; i < n; i++) {
                    bpos(pos, (float)(bx + (i % d)), (float)(by - 4 + ((i / d) % d)), (float)(bz + ((i / (d * d)) % d)));
                    if (getblock && getblock(region, pos)) ++hit;
                }
                t1 = SDL_GetTicks();
                printf("gbench: %d reads in %u ms (%.3f ms/read) hit=%d\n", n, t1 - t0, n ? (double)(t1 - t0) / n : 0.0, hit);
            } else printf("gbench: no player\n");
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Same blast, but with the two halves timed apart, so the ray
           casting and the apply/particles phase can be told apart in one call
           (run-to-run noise swamps that comparison otherwise). */
        if (!strncmp(c, "boom2", 5)) {
            int n = 1, i, r = 6, dy = 2;
            void *lp = ninecraft_local_player();
            sscanf(c + 5, "%d %d %d", &n, &r, &dy);
            if (lp) {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*ctor)(void *, void *, void *, float *, float) =
                    nc_sym("_ZN9ExplosionC1ER11BlockSourceP6EntityRK4Vec3f");
                void (*explode)(void *) = nc_sym("_ZN9Explosion7explodeEv");
                void (*fin)(void *) = nc_sym("_ZN9Explosion17finalizeExplosionEv");
                void *region = getregion ? getregion(lp) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                printf("boom2: region=%p ctor=%p explode=%p fin=%p n=%d r=%d\n",
                       region, (void *)ctor, (void *)explode, (void *)fin, n, r);
                if (region && getpos && ctor && explode && fin) {
                    for (i = 0; i < n; i++) {
                        unsigned t0, t1, t2;
                        void *ex = calloc(1, 0x2000);
                        if (!ex) break;
                        getpos(v, lp);
                        v[1] += (float)dy;
                        t0 = SDL_GetTicks();
                        ctor(ex, region, lp, v, (float)r);
                        t1 = SDL_GetTicks();
                        explode(ex);
                        t2 = SDL_GetTicks();
                        printf("boom2: ctor=%u explode=%u ms\n", t1 - t0, t2 - t1);
                        fflush(stdout);
                    }
                }
            } else { next_at = now + 2000; return; }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Same blast, but every phase timed separately, including the apply
           step.  "boom" wraps Level::explode, which is ctor+explode+finalize,
           so this isolates whichever third is actually eating the time. */
        if (!strncmp(c, "boom3", 5)) {
            int n = 1, i, r = 6, dy = 2;
            void *lp = ninecraft_local_player();
            sscanf(c + 5, "%d %d %d", &n, &r, &dy);
            if (lp) {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*ctor)(void *, void *, void *, float *, float) =
                    nc_sym("_ZN9ExplosionC1ER11BlockSourceP6EntityRK4Vec3f");
                void (*explode)(void *) = nc_sym("_ZN9Explosion7explodeEv");
                void (*fin)(void *) = nc_sym("_ZN9Explosion17finalizeExplosionEv");
                void *region = getregion ? getregion(lp) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                if (region && getpos && ctor && explode && fin) {
                    for (i = 0; i < n; i++) {
                        unsigned t0, t1, t2, t3;
                        void *ex = calloc(1, 0x2000);
                        if (!ex) break;
                        getpos(v, lp);
                        v[1] += (float)dy;
                        t0 = SDL_GetTicks();
                        ctor(ex, region, lp, v, (float)r);
                        t1 = SDL_GetTicks();
                        explode(ex);
                        t2 = SDL_GetTicks();
                        fin(ex);
                        t3 = SDL_GetTicks();
                        printf("boom3: ctor=%u explode=%u fin=%u ms\n",
                               t1 - t0, t2 - t1, t3 - t2);
                        fflush(stdout);
                    }
                }
            } else { next_at = now + 2000; return; }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Flip a diagnosis gate from the script: "tog light 0" / "tog part 1". */
        if (!strncmp(c, "tog ", 4)) {
            char what[16] = { 0 };
            int v = 1;
            sscanf(c + 4, "%15s %d", what, &v);
            if (!strncmp(what, "light", 5)) g_light_on = v;
            else if (!strncmp(what, "part", 4)) g_particle_on = v;
            else if (!strncmp(what, "snd", 3)) g_sound_on = v;
            else if (!strncmp(what, "area", 4)) g_area_on = v;
            printf("tog: %s=%d\n", what, v);
            {
                int gi;
                for (gi = 0; gi < g_gate_slots; gi++)
                    printf("gate: %s passed=%u\n", g_gate_name[gi] ? g_gate_name[gi] : "?",
                           g_gate_count[gi]);
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Validate the whole process heap on demand.  The engine scribbles past the
           end of some block, and with the low-fragmentation heap on that lands on
           live data - it crashes later, in Level::runLightUpdates, with a wild
           `this`.  This is the tripwire that says whether the damage exists right
           now, so a script can bisect which action does it. */
        if (!strncmp(c, "hcheck", 6)) {
            printf("hcheck: %s\n", HeapValidate(GetProcessHeap(), 0, NULL) ? "ok" : "BAD");
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Same writes as rbench, but the heap is validated after every single
           one, so the first corrupting write is named instead of only the
           eventual crash site. */
        if (!strncmp(c, "rbench2", 7)) {
            int n = atoi(c + 7), i, bad = -1;
            float bx = 0, by = 0, bz = 0;
            int bid = -1;
            void *lp = ninecraft_local_player();
            if (!lp) { next_at = now + 2000; return; }
            {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*bpos)(void *, float, float, float) = nc_sym("_ZN8BlockPosC1Efff");
                void *(*getblock)(void *, void *) = nc_sym("_ZN11BlockSource8getBlockERK8BlockPos");
                void (*setblock)(void *, void *, int, int) =
                    nc_sym("_ZN11BlockSource15setBlockAndDataERK8BlockPos9FullBlocki");
                void *region = getregion ? getregion(lp) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                char pos[16];
                getpos(v, lp);
                if (region && getpos && bpos && getblock && setblock) {
                    for (i = 0; i < n && bad < 0; i++) {
                        unsigned char keep;
                        bx = v[0] + (float)(i % 8) - 4.0f;
                        by = v[1] - 2.0f;
                        bz = v[2] + (float)((i / 8) % 8) - 4.0f;
                        bpos(pos, bx, by, bz);
                        keep = *(unsigned char *)getblock(region, pos);
                        bid = keep;
                        setblock(region, pos, keep == 1 ? 2 : 1, 1);
                        setblock(region, pos, (int)keep, 1);
                        if (!HeapValidate(GetProcessHeap(), 0, NULL)) bad = i;
                    }
                    if (bad >= 0)
                        printf("rbench2: HEAPBAD at i=%d pos=%.1f,%.1f,%.1f id=%d\n",
                               bad, bx, by, bz, bid);
                    else
                        printf("rbench2: %d writes, heap ok\n", n);
                }
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        /* Removal cost, the shape an explosion actually has: read the
           block, set it to air, put it straight back.  Same N writes as a
           blast, at the same height, so the light and neighbour work is real
           while the world ends up unchanged. */
        if (!strncmp(c, "rbench", 6)) {
            int n = atoi(c + 6), i, ok = 0;
            void *lp = ninecraft_local_player();
            if (!lp) { next_at = now + 2000; return; }
            {
                void *(*getregion)(void *) = nc_sym("_ZNK6Entity9getRegionEv");
                void (*getpos)(float *, void *) = nc_sym("_ZNK6Entity6getPosEv");
                void (*bpos)(void *, float, float, float) = nc_sym("_ZN8BlockPosC1Efff");
                void *(*getblock)(void *, void *) = nc_sym("_ZN11BlockSource8getBlockERK8BlockPos");
                void (*setblock)(void *, void *, int, int) =
                    nc_sym("_ZN11BlockSource15setBlockAndDataERK8BlockPos9FullBlocki");
                void *region = getregion ? getregion(lp) : NULL;
                float v[3] = { 0.0f, 0.0f, 0.0f };
                char pos[16];
                unsigned t0, t1;
                getpos(v, lp);
                if (region && getpos && bpos && getblock && setblock) {
                    t0 = SDL_GetTicks();
                    for (i = 0; i < n; i++) {
                        unsigned char keep;
                        bpos(pos, v[0] + (float)(i % 8) - 4.0f, v[1] - 2.0f, v[2] + (float)((i / 8) % 8) - 4.0f);
                        keep = *(unsigned char *)getblock(region, pos);   /* Block::id is the first byte */
                        setblock(region, pos, keep == 1 ? 2 : 1, 1);
                        setblock(region, pos, (int)keep, 1);
                        ok += 2;
                    }
                    t1 = SDL_GetTicks();
                    printf("rbench: %d writes in %u ms (%.3f ms/write)\n", ok, t1 - t0, ok ? (double)(t1 - t0) / ok : 0.0);
                }
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "text ", 5)) {
            /* Types one already-composed UTF-8 string into whatever screen is
               up: the whole chain below SDL_TEXTINPUT, without an input method. */
            char_callback(_window, c + 5);
            printf("selftest: text %s\n", c + 5);
            fflush(stdout);
            next_at = now + 200;
            idx++;
            return;
        }
        if (!strncmp(c, "imediag", 7)) {
#ifdef _WIN32
            SDL_SysWMinfo wi;
            HIMC ic = 0;
            SDL_VERSION(&wi.version);
            if (SDL_GetWindowWMInfo(_window, &wi))
                ic = ImmGetContext(wi.info.win.window);
            printf("ime: textinput=%d ctx=%p open=%d\n", SDL_IsTextInputActive(), ic,
                   ic ? (int)ImmGetOpenStatus(ic) : 0);
            if (ic) ImmReleaseContext(wi.info.win.window, ic);
#endif
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "sk ", 3)) {
            int k = 0, d = 1;
            sscanf(c + 3, "%d %d", &k, &d);
            key_feed_modern(k, 0, d);
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "gdp", 3)) {
            /* Where the HUD thinks its hotbar slots are, and what it hits there. */
            static void *get_gui, *get_pos, *get_id, *get_cur;
            void *gd;
            int i;
            if (!get_gui) {
                get_gui = nc_sym("_ZN15MinecraftClient10getGuiDataEv");
                get_pos = nc_sym("_ZN7GuiData10getSlotPosEiRiS0_");
                get_id = nc_sym("_ZNK7GuiData11getSlotIdAtEii");
                get_cur = nc_sym("_ZNK9Inventory15getSelectedSlotEv");
            }
            gd = (get_gui && ninecraft_app) ? ((void *(*)(void *))get_gui)(ninecraft_app) : 0;
            printf("gdp: gui=%p pos=%p id=%p cur=%p\n", gd, get_pos, get_id, get_cur);
            if (gd && get_pos) {
                for (i = 0; i < 9; ++i) {
                    int x = -1, y = -1, id = -999;
                    ((void (*)(void *, int, int *, int *))get_pos)(gd, i, &x, &y);
                    if (get_id) id = ((int (*)(void *, int, int))get_id)(gd, x, y);
                    printf("gdp: slot %d -> %d,%d id=%d\n", i, x, y, id);
                }
            }
            if (get_cur) {
                void *inv = nc_player_inventory();
                printf("gdp: inv=%p cur=%d\n", inv, inv ? ((int (*)(void *))get_cur)(inv) : -1);
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "wcheck", 6)) {
            /* The wheel has to step the hotbar without clicking anything, so the
               whole chain is checked here: which Inventory was found, what it
               says is selected now, and what it says after a selectSlot. */
            static void *get_cur, *get_n;
            int before = -1, after = -1;
            void *inv;
            if (!get_cur) {
                get_cur = nc_sym("_ZNK9Inventory15getSelectedSlotEv");
                get_n = nc_sym("_ZNK9Inventory16getSelectionSizeEv");
            }
            inv = nc_player_inventory();
            if (inv && get_cur) before = ((int (*)(void *))get_cur)(inv);
            if (inv && get_n) printf("wcheck: inv=%p size=%d before=%d\n", inv, ((int (*)(void *))get_n)(inv), before);
            else printf("wcheck: inv=%p before=%d\n", inv, before);
#ifdef _WIN32
            printf("wcheck: hudscan=%p\n", (void *)0);
#endif
            nc_select_slot(3);
            if (inv && get_cur) after = ((int (*)(void *))get_cur)(inv);
            printf("wcheck: after selectSlot(3) = %d\n", after);
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "hotbarat ", 9)) {
            /* Probe the HUD hit test with an explicit point, so the one correct
               coordinate space can be found instead of guessed. */
            static void *get_gui, *set_ptr, *click;
            int hx = 0, hy = 0;
            void *gd;
            sscanf(c + 9, "%d %d", &hx, &hy);
            if (!get_gui) {
                get_gui = nc_sym("_ZN15MinecraftClient10getGuiDataEv");
                set_ptr = nc_sym("_ZN7GuiData21updatePointerLocationEss");
                click = nc_sym("_ZN7GuiData11handleClickEv");
            }
            gd = (get_gui && ninecraft_app) ? ((void *(*)(void *))get_gui)(ninecraft_app) : 0;
            printf("hotbarat: %d,%d gui=%p\n", hx, hy, gd);
            if (gd && set_ptr && click) {
                ((void (*)(void *, short, short))set_ptr)(gd, (short)hx, (short)hy);
                ((void (*)(void *))click)(gd);
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "pnd", 3)) {
            /* Dump every member of the live screen that points at an object,
               with that object's vtable word, so the class of each one can be
               named from the symbol table instead of guessed from a fixed
               offset.  Pure reads. */
            void *scr = nc_current_screen();
            int off;
            printf("pnd: scr=%p vt=%p\n", scr, scr ? *(void **)scr : NULL);
            if (scr) {
                for (off = 0; off < 0x400; off += 4) {
                    void *p, *v;
                    if (!nc_readable((char *)scr + off + 4)) break;
                    p = *(void **)((char *)scr + off);
                    if (!p || !nc_readable(p)) continue;
                    v = *(void **)p;
                    if (!v || !nc_readable(v)) continue;
                    printf("pnd: +0x%x = %p vt=%p\n", off, p, v);
                }
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "hs", 2)) {
            /* Locate the HUD's screen controller: the object whose vtable word
               matches HudScreenController, looked for only in the live screen
               object and the client.  Pure reads - nothing is called here, so a
               miss cannot take the process down. */
            static void *get_screen;
            void *vt = nc_sym("_ZTV19HudScreenController");
            void *scr;
            int off;
            if (!get_screen) get_screen = nc_sym("_ZN15MinecraftClient9getScreenEv");
            scr = (get_screen && ninecraft_app) ? ((void *(*)(void *))get_screen)(ninecraft_app) : 0;
            printf("hs: screen=%p vt=%p client=%p\n", scr, vt, ninecraft_app);
            if (scr && nc_readable(scr)) {
                printf("hs: screen vtable=%p\n", *(void **)scr);
                for (off = 0; off < 0x800; off += 4) {
                    char *p;
                    char *v;
                    if (!nc_readable((char *)scr + off + 8)) break;
                    p = *(char **)((char *)scr + off);
                    if (!p || p == scr || !nc_readable(p)) continue;
                    v = *(char **)p;
                    if (vt && (v == (char *)vt || v == (char *)vt + 8))
                        printf("hs: FOUND screen+0x%x -> ctl=%p model=%p\n", off, p,
                               *(void **)(p + 0xdc) ? *(void **)(p + 0xdc) : (void *)0);
                }
            }
            {
                char *base = (char *)ninecraft_app;
                for (off = 0; off < 0x2000 && base && nc_readable(base + off + 8); off += 4) {
                    char *p = *(char **)(base + off);
                    char *v;
                    if (!p || !nc_readable(p)) continue;
                    v = *(char **)p;
                    if (vt && (v == (char *)vt || v == (char *)vt + 8))
                        printf("hs: FOUND client+0x%x -> ctl=%p\n", off, p);
                }
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "act ", 4)) {
            char nm[32] = {0};
            int av = 0;
            sscanf(c + 4, "%31s %d", nm, &av);
            printf("selftest: act %s %d -> %d\n", nm, av, nc_action(nm, av));
            fflush(stdout);
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "key", 3)) {
            int code = 0, st = 1;
            sscanf(c + 3, "%d %d", &code, &st);
            /* key_feed_code only reaches the old InputEventQueue, which this
               build does not read; the SDL-key path is the live one, so a test
               key has to go through it or it does nothing at all. */
            if (code == SDLK_ESCAPE) {
                /* ESC lives in the SDL event loop too; route a scripted press
                   through the same action so menus can be backed out in tests. */
                if (st) {
                    static void *zstart;
                    void *s_scr = nc_current_screen();
                    void *s_vt = (s_scr && nc_readable(s_scr)) ? *(void **)s_scr : NULL;
                    if (!zstart) zstart = nc_sym("_ZTV25StartMenuScreenController");
                    if (!(zstart && (s_vt == zstart || s_vt == (char *)zstart + 8))) {
                        /* In a level ESC opens the pause screen; "back" alone does
                           nothing there, which is why scripted menus never opened. */
                        extern int ninecraft_is_in_game(void);
                        extern int ninecraft_is_showing_menu(void);
                        if (ninecraft_is_in_game() && !ninecraft_is_showing_menu())
                            nc_action("pause", 0);
                        else
                            nc_action("back", 0);
                    }
                    printf("selftest: esc back\n");
                    fflush(stdout);
                }
            } else if (code == SDLK_F11) {
                /* F11 is handled in the SDL event loop, which a scripted key
                   never reaches; toggle here so fullscreen can be tested.
                   Only the press toggles, exactly like the event loop. */
                if (st) {
                    int nw = 0, nh = 0;
                    is_fullscreen = !is_fullscreen;
                    set_fullscreen_borderless(is_fullscreen);
                    SDL_GetWindowSize(_window, &nw, &nh);
                    printf("fullscreen: window now %dx%d\n", nw, nh);
                    fflush(stdout);
                }
            } else
            key_feed_modern(code, 0, st);
            printf("selftest: key %d %d\n", code, st);
            fflush(stdout);
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "yaw", 3)) {
            void *lp = ninecraft_local_player();
            if (lp) {
                float yw = *(float *)((char *)lp + 0x38);
                float pt = *(float *)((char *)lp + 0x3c);
                float px = *(float *)((char *)lp + 8);
                float py = *(float *)((char *)lp + 0xc);
                float pz = *(float *)((char *)lp + 0x10);
                void *isn = nc_sym("_ZNK3Mob10isSneakingEv");
                int sneaking = (isn && lp) ? ((int (*)(void *))isn)(lp) : -1;
                printf("yaw: %.2f pitch: %.2f pos: %.2f %.2f %.2f sneak=%d\n", yw, pt, px, py, pz, sneaking);
            } else printf("yaw: no player\n");
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "jump", 4)) {
            ninecraft_selftest_jump();
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "touch", 5)) {
            toggle_touch_option();
            next_at = now + 300;
            idx++;
            return;
        }
        if (!strncmp(c, "imgtest", 7)) {
            const char *path = c + 7;
            FILE *f;
            while (*path == ' ') ++path;
            f = fopen(path, "rb");
            if (!f) {
                printf("imgtest: no file [%s]\n", path);
            } else {
                long n;
                unsigned char *d;
                int w = 0, h = 0, ch = 0;
                unsigned char *px;
                fseek(f, 0, SEEK_END);
                n = ftell(f);
                fseek(f, 0, SEEK_SET);
                d = (unsigned char *)malloc((size_t)n);
                if (d && fread(d, 1, (size_t)n, f) == (size_t)n) {
                    px = stbi_load_from_memory(d, (int)n, &w, &h, &ch, 4);
                    if (!px) printf("imgtest: FAIL %s\n", stbi_failure_reason());
                    else printf("imgtest: %dx%d ch=%d px00=%d,%d,%d,%d px7_10=%d,%d,%d,%d\n",
                                w, h, ch, px[0], px[1], px[2], px[3],
                                px[(7 * w + 10) * 4], px[(7 * w + 10) * 4 + 1],
                                px[(7 * w + 10) * 4 + 2], px[(7 * w + 10) * 4 + 3]);
                }
                free(d);
                fclose(f);
            }
            fflush(stdout);
            next_at = now + 100;
            idx++;
            return;
        }
        if (!strncmp(c, "sneak", 5)) {
            ninecraft_selftest_sneak(atoi(c + 5));
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "click", 5) || !strncmp(c, "down", 4) || !strncmp(c, "up", 2) ||
            !strncmp(c, "move", 4)) {
            const char *q = c;
            while (*q && *q != ' ') ++q;
            sscanf(q, "%d %d", &x, &y);
            printf("selftest: %s %d,%d\n", c, x, y);
            fflush(stdout);
            if (!strncmp(c, "click", 5)) {
                click_pulse_begin(x, y);
                rel_x = x; rel_y = y;
                rel_at = 0;
                next_at = now + 350;
                idx++;
                return;
            } else if (!strncmp(c, "down", 4)) {
                feed_mouse_any(SDL_BUTTON_LEFT, SDL_PRESSED, x, y);
            } else if (!strncmp(c, "up", 2)) {
                feed_mouse_any(SDL_BUTTON_LEFT, SDL_RELEASED, x, y);
            } else {
                feed_mouse_move(x, y);
            }
            next_at = now + 150;
            idx++;
            return;
        }
        if (!strncmp(c, "shot", 4)) {
            char path[80];
            int dw = 0, dh = 0;
            sscanf(c + 4, "%79s", path);
            SDL_GL_GetDrawableSize(_window, &dw, &dh);
            write_bmp(path, dw, dh);
            printf("selftest: shot %s %dx%d\n", path, dw, dh);
            fflush(stdout);
            idx++;
            next_at = now + 150;
            return;
        }
        if (!strncmp(c, "wait", 4)) {
            int ms = 500;
            sscanf(c + 4, "%d", &ms);
            next_at = now + (unsigned int)ms;
            idx++;
            printf("selftest: wait %d\n", ms);
            fflush(stdout);
            return;
        }
        idx++;
    }
}

static void feed_mouse_any(int button, int action, int x, int y);
static void feed_mouse_move(int x, int y);
extern int ninecraft_is_in_game(void);

static void mouse_scroll_callback(struct SDL_Window *window, float xoffset, float yoffset, int direction) {
    char key_code = 0;
    float offset = (direction == SDL_MOUSEWHEEL_NORMAL) ? yoffset : xoffset;

    if (version_id >= version_id_0_13_0) {
        /* 0.13+ has no Mouse/MouseDevice, and feeding the 0.12 layout there
           scribbled over the heap - that was the wheel crash.  Both uses the
           wheel has are reproduced through the touch channel instead: in a
           level it steps the hotbar, in a menu it drags the list. */
        int up = offset > 0 ? 1 : -1;
        if (world_captured()) {
            /* 0.11 walked the hotbar with the wheel: one notch is one slot, and
               the step is always taken from the inventory's own current slot -
               a remembered counter drifts as soon as the number row or the
               wheel itself lands on a different slot. */
            int cur = nc_selected_slot();
            if (cur >= 0) nc_select_slot((cur + (up > 0 ? -1 : 1) + 9) % 9);
            return;
        } else {
            /* Drive the list's own ScrollingPane when there is one: that is the
               engine's wheel path and it works for every pane wherever it sits,
               so the world list and the creative menu scroll like the rest.
               A screen with no pane has nothing to scroll - the old fallback
               dragged a fake scrollbar and fed three touches per frame for six
               frames, which is the hitch every notch caused even on the title
               screen.  Nothing is sent there now. */
            nc_menu_scroll(up);
        }
        return;
    }
    if (version_id >= version_id_0_12_1) {
        mouse_device_feed_0_12(android_dlsym(handle, "_ZN5Mouse9_instanceE"), 3, (char)(offset > 0 ? 127 : -128), 0, 0, 0, 0);
        return;
    }

    if (offset > 0) {
        key_code = MCKEY_MENU_PREVIOUS;
    } else if (offset < 0) {
        key_code = MCKEY_MENU_NEXT;
    }
    keyboard_feed(key_code, 1);
    keyboard_feed(key_code, 0);
}

static void mouse_pos_callback(struct SDL_Window *window, int xpos, int ypos, int xrel, int yrel) {
    if (version_id >= version_id_0_13_0) {
        /* 0.13+ dropped the old Mouse/MouseDevice path in favour of
           Multitouch; poking the 0.12 MouseDevice layout there scribbles over
           the engine heap (the "hover the menu and it dies" crash).  The move
           itself is already fed by feed_mouse_move(). */
        mouse_feed_desktop(0, 0, xpos, ypos, xrel, yrel);
        return;
    }
    if (version_id >= version_id_0_12_1) {
        if (mouse_pointer_hidden) {
            mouse_device_feed_0_12(android_dlsym(handle, "_ZN5Mouse9_instanceE"), 0, 0, (short)xpos, (short)ypos, (short)xrel, (short)yrel);
        } else {
            mouse_device_feed_0_12(android_dlsym(handle, "_ZN5Mouse9_instanceE"), 0, 0, (short)xpos, (short)ypos, 0, 0);
        }
        return;
    }
    if (!mouse_pointer_hidden || version_id >= version_id_0_6_0) {
        if (version_id == version_id_0_1_0) {
            ((void (*)(int, int, int, int))android_dlsym(handle, "_ZN5Mouse4feedEiiii"))(0, 0, (int)xpos, (int)ypos);
        } else if (version_id >= version_id_0_6_0) {
            mouse_device_feed_0_6(android_dlsym(handle, "_ZN5Mouse9_instanceE"), 0, 0, (short)xpos, (short)ypos, (short)xrel, (short)yrel);
            multitouch_feed_0_6(0, 0, (short)xpos, (short)ypos, 0);
        } else if (version_id <= version_id_0_5_0_j && version_id >= version_id_0_2_1) {
            mouse_device_feed_0_2_1(android_dlsym(handle, "_ZN5Mouse9_instanceE"), 0, 0, (short)xpos, (short)ypos);
            multitouch_feed_0_2_1(0, 0, (short)xpos, (short)ypos, 0);
        } else if (version_id <= version_id_0_2_0_j && version_id >= version_id_0_1_0_touch) {
            mouse_device_feed_0_1(android_dlsym(handle, "_ZN5Mouse9_instanceE"), 0, 0, (short)xpos, (short)ypos);
            multitouch_feed_0_1(0, 0, (short)xpos, (short)ypos, 0);
        }
    } else {
        if (controller_states && controller_y_stick && controller_x_stick && version_id <= version_id_0_5_0_j) {
            controller_states[1] = 1;
            controller_x_stick[1] += (float)xrel * 0.003;
            controller_y_stick[1] -= (float)yrel * 0.003;
        }
    }
}

int sdl_to_android_key(int keycode) {
    if (keycode == SDLK_0) {
        return AKEYCODE_0;
    }
    if (keycode == SDLK_1) {
        return AKEYCODE_1;
    }
    if (keycode == SDLK_2) {
        return AKEYCODE_2;
    }
    if (keycode == SDLK_3) {
        return AKEYCODE_3;
    }
    if (keycode == SDLK_4) {
        return AKEYCODE_4;
    }
    if (keycode == SDLK_5) {
        return AKEYCODE_5;
    }
    if (keycode == SDLK_6) {
        return AKEYCODE_6;
    }
    if (keycode == SDLK_7) {
        return AKEYCODE_7;
    }
    if (keycode == SDLK_8) {
        return AKEYCODE_8;
    }
    if (keycode == SDLK_9) {
        return AKEYCODE_9;
    }
    if (keycode == SDLK_a) {
        return AKEYCODE_A;
    }
    if (keycode == SDLK_b) {
        return AKEYCODE_B;
    }
    if (keycode == SDLK_c) {
        return AKEYCODE_C;
    }
    if (keycode == SDLK_d) {
        return AKEYCODE_D;
    }
    if (keycode == SDLK_e) {
        return AKEYCODE_E;
    }
    if (keycode == SDLK_f) {
        return AKEYCODE_F;
    }
    if (keycode == SDLK_g) {
        return AKEYCODE_G;
    }
    if (keycode == SDLK_h) {
        return AKEYCODE_H;
    }
    if (keycode == SDLK_i) {
        return AKEYCODE_I;
    }
    if (keycode == SDLK_j) {
        return AKEYCODE_J;
    }
    if (keycode == SDLK_k) {
        return AKEYCODE_K;
    }
    if (keycode == SDLK_l) {
        return AKEYCODE_L;
    }
    if (keycode == SDLK_m) {
        return AKEYCODE_M;
    }
    if (keycode == SDLK_n) {
        return AKEYCODE_N;
    }
    if (keycode == SDLK_o) {
        return AKEYCODE_O;
    }
    if (keycode == SDLK_p) {
        return AKEYCODE_P;
    }
    if (keycode == SDLK_q) {
        return AKEYCODE_Q;
    }
    if (keycode == SDLK_r) {
        return AKEYCODE_R;
    }
    if (keycode == SDLK_s) {
        return AKEYCODE_S;
    }
    if (keycode == SDLK_t) {
        return AKEYCODE_T;
    }
    if (keycode == SDLK_u) {
        return AKEYCODE_U;
    }
    if (keycode == SDLK_v) {
        return AKEYCODE_V;
    }
    if (keycode == SDLK_w) {
        return AKEYCODE_W;
    }
    if (keycode == SDLK_x) {
        return AKEYCODE_X;
    }
    if (keycode == SDLK_y) {
        return AKEYCODE_Y;
    }
    if (keycode == SDLK_z) {
        return AKEYCODE_Z;
    }
    if (keycode == SDLK_COMMA) {
        return AKEYCODE_COMMA;
    }
    if (keycode == SDLK_PERIOD) {
        return AKEYCODE_PERIOD;
    }
    if (keycode == SDLK_LALT) {
        return AKEYCODE_ALT_LEFT;
    }
    if (keycode == SDLK_RALT) {
        return AKEYCODE_ALT_RIGHT;
    }
    if (keycode == SDLK_LSHIFT) {
        return AKEYCODE_SHIFT_LEFT;
    }
    if (keycode == SDLK_RSHIFT) {
        return AKEYCODE_SHIFT_RIGHT;
    }
    if (keycode == SDLK_TAB) {
        return AKEYCODE_TAB;
    }
    if (keycode == SDLK_SPACE) {
        return AKEYCODE_SPACE;
    }
    if (keycode == SDLK_RETURN) {
        return AKEYCODE_ENTER;
    }
    if (keycode == SDLK_BACKSPACE) {
        return AKEYCODE_DEL;
    }
    if (keycode == SDLK_DELETE) {
        return AKEYCODE_FORWARD_DEL;
    }
    if (keycode == SDLK_BACKQUOTE) {
        return AKEYCODE_GRAVE;
    }
    if (keycode == SDLK_MINUS) {
        return AKEYCODE_MINUS;
    }
    if (keycode == SDLK_EQUALS) {
        return AKEYCODE_EQUALS;
    }
    if (keycode == SDLK_LEFTBRACKET) {
        return AKEYCODE_LEFT_BRACKET;
    }
    if (keycode == SDLK_RIGHTBRACKET) {
        return AKEYCODE_RIGHT_BRACKET;
    }
    if (keycode == SDLK_BACKSLASH) {
        return AKEYCODE_BACKSLASH;
    }
    if (keycode == SDLK_SEMICOLON) {
        return AKEYCODE_SEMICOLON;
    }
    if (keycode == SDLK_QUOTE) {
        return AKEYCODE_APOSTROPHE;
    }
    if (keycode == SDLK_SLASH) {
        return AKEYCODE_SLASH;
    }
    if (keycode == SDLK_LCTRL) {
        return AKEYCODE_CTRL_LEFT;
    }
    if (keycode == SDLK_RCTRL) {
        return AKEYCODE_CTRL_RIGHT;
    }
    if (keycode == SDLK_CAPSLOCK) {
        return AKEYCODE_CAPS_LOCK;
    }
    if (keycode == SDLK_SYSREQ) {
        return AKEYCODE_SYSRQ;
    }
    if (keycode == SDLK_PAUSE) {
        return AKEYCODE_BREAK;
    }
    if (keycode == SDLK_HOME) {
        return AKEYCODE_MOVE_HOME;
    }
    if (keycode == SDLK_END) {
        return AKEYCODE_MOVE_END;
    }
    if (keycode == SDLK_INSERT) {
        return AKEYCODE_INSERT;
    }
    if (keycode == SDLK_SCROLLLOCK) {
        return AKEYCODE_SCROLL_LOCK;
    }
    if (keycode == SDLK_PAGEUP) {
        return AKEYCODE_PAGE_UP;
    }
    if (keycode == SDLK_PAGEDOWN) {
        return AKEYCODE_PAGE_DOWN;
    }
    if (keycode == SDLK_F1) {
        return AKEYCODE_F1;
    }
    if (keycode == SDLK_F2) {
        return AKEYCODE_F2;
    }
    if (keycode == SDLK_F3) {
        return AKEYCODE_F3;
    }
    if (keycode == SDLK_F4) {
        return AKEYCODE_F4;
    }
    if (keycode == SDLK_F5) {
        return AKEYCODE_F5;
    }
    if (keycode == SDLK_F6) {
        return AKEYCODE_F6;
    }
    if (keycode == SDLK_F7) {
        return AKEYCODE_F7;
    }
    if (keycode == SDLK_F8) {
        return AKEYCODE_F8;
    }
    if (keycode == SDLK_F9) {
        return AKEYCODE_F9;
    }
    if (keycode == SDLK_F10) {
        return AKEYCODE_F10;
    }
    if (keycode == SDLK_F11) {
        return AKEYCODE_F11;
    }
    if (keycode == SDLK_F12) {
        return AKEYCODE_F12;
    }
    if (keycode == SDLK_F13) {
        return AKEYCODE_F13;
    }
    if (keycode == SDLK_F14) {
        return AKEYCODE_F14;
    }
    if (keycode == SDLK_F15) {
        return AKEYCODE_F15;
    }
    if (keycode == SDLK_F16) {
        return AKEYCODE_F16;
    }
    if (keycode == SDLK_F17) {
        return AKEYCODE_F17;
    }
    if (keycode == SDLK_F18) {
        return AKEYCODE_F18;
    }
    if (keycode == SDLK_F19) {
        return AKEYCODE_F19;
    }
    if (keycode == SDLK_F20) {
        return AKEYCODE_F20;
    }
    if (keycode == SDLK_F21) {
        return AKEYCODE_F21;
    }
    if (keycode == SDLK_F22) {
        return AKEYCODE_F22;
    }
    if (keycode == SDLK_F23) {
        return AKEYCODE_F23;
    }
    if (keycode == SDLK_F24) {
        return AKEYCODE_F24;
    }
    if (keycode == SDLK_ESCAPE) {
        return AKEYCODE_ESCAPE;
    }
    if (keycode == SDLK_UP) {
        return AKEYCODE_DPAD_UP;
    }
    if (keycode == SDLK_DOWN) {
        return AKEYCODE_DPAD_DOWN;
    }
    if (keycode == SDLK_LEFT) {
        return AKEYCODE_DPAD_LEFT;
    }
    if (keycode == SDLK_RIGHT) {
        return AKEYCODE_DPAD_RIGHT;
    }
    if (keycode == SDLK_MENU) {
        return AKEYCODE_MENU;
    }
    if (keycode == SDLK_LGUI) {
        return AKEYCODE_META_LEFT;
    }
    if (keycode == SDLK_RGUI) {
        return AKEYCODE_META_RIGHT;
    }
    if (keycode == SDLK_NUMLOCKCLEAR) {
        return AKEYCODE_NUM_LOCK;
    }
    if (keycode == SDLK_KP_0) {
        return AKEYCODE_NUMPAD_0;
    }
    if (keycode == SDLK_KP_1) {
        return AKEYCODE_NUMPAD_1;
    }
    if (keycode == SDLK_KP_2) {
        return AKEYCODE_NUMPAD_2;
    }
    if (keycode == SDLK_KP_3) {
        return AKEYCODE_NUMPAD_3;
    }
    if (keycode == SDLK_KP_4) {
        return AKEYCODE_NUMPAD_4;
    }
    if (keycode == SDLK_KP_5) {
        return AKEYCODE_NUMPAD_5;
    }
    if (keycode == SDLK_KP_6) {
        return AKEYCODE_NUMPAD_6;
    }
    if (keycode == SDLK_KP_7) {
        return AKEYCODE_NUMPAD_7;
    }
    if (keycode == SDLK_KP_8) {
        return AKEYCODE_NUMPAD_8;
    }
    if (keycode == SDLK_KP_9) {
        return AKEYCODE_NUMPAD_9;
    }
    if (keycode == SDLK_KP_DIVIDE) {
        return AKEYCODE_NUMPAD_DIVIDE;
    }
    if (keycode == SDLK_KP_MULTIPLY) {
        return AKEYCODE_NUMPAD_MULTIPLY;
    }
    if (keycode == SDLK_KP_MINUS) {
        return AKEYCODE_NUMPAD_SUBTRACT;
    }
    if (keycode == SDLK_KP_PLUS) {
        return AKEYCODE_NUMPAD_ADD;
    }
    if (keycode == SDLK_KP_DECIMAL) {
        return AKEYCODE_NUMPAD_DOT;
    }
    if (keycode == SDLK_KP_ENTER) {
        return AKEYCODE_NUMPAD_ENTER;
    }
    if (keycode == SDLK_KP_EQUALS) {
        return AKEYCODE_NUMPAD_EQUALS;
    }
    return AKEYCODE_UNKNOWN;
}

int getGameKeyCode(int keycode) {
    if (keycode == SDLK_w) {
        return MCKEY_FORWARD;
    } else if (keycode == SDLK_a) {
        return MCKEY_LEFT;
    } else if (keycode == SDLK_s) {
        return MCKEY_BACK;
    } else if (keycode == SDLK_d) {
        return MCKEY_RIGHT;
    } else if (keycode == SDLK_SPACE && !is_keyboard_visible) {
        return MCKEY_JUMP;
    } else if (keycode == SDLK_e) {
        return MCKEY_INVENTORY;
    } else if (keycode == SDLK_ESCAPE) {
        return MCKEY_PAUSE;
    } else if (keycode == SDLK_c && version_id <= version_id_0_8_1) {
        return MCKEY_CRAFTING;
    } else if (keycode == SDLK_RETURN) {
        return MCKEY_SIGN_ENTER;
    } else if (keycode == SDLK_BACKSPACE || keycode == SDLK_DELETE) {
        /* The text box only knows "delete one character", so the desktop's
           Delete key does that too - it was doing nothing at all. */
        return MCKEY_SIGN_BACKSPACE;
    } else if (keycode == SDLK_LCTRL) {
        return MCKEY_MENU_CANCEL;
    } else if (keycode == SDLK_LSHIFT) {
        return MCKEY_SNEAK;
    } else if (keycode == SDLK_q) {
        return MCKEY_DROP;
    } else {
        return 0;
    }
}

void set_ninecraft_size_0_1_0(int width, int height) {
    float *inv_gui_scale = (float *)android_dlsym(handle, "_ZN3Gui11InvGuiScaleE");
    int *mc_width = (int *)android_dlsym(handle, "_ZN9Minecraft5widthE");
    int *mc_height = (int *)android_dlsym(handle, "_ZN9Minecraft6heightE");
    void (*screen_set_size)(void *screen, int width, int height) = (void (*)(void *screen, int width, int height))android_dlsym(handle, "_ZN6Screen7setSizeEii");

    *mc_width = width;
    *mc_height = height;
    
    if (width < 1000) {
        if (width < 800) {
            if (width < 400) {
                *inv_gui_scale = 1.0;
            } else {
                *inv_gui_scale = 0.5;
            }
        } else {
            *inv_gui_scale = 0.3333333;
        }
    } else {
        *inv_gui_scale = 0.25;
    }
    void *screen = *(void **)((char *)ninecraft_app + 0xd14);
    if (screen != NULL) {
        float new_screen_width = (float)(width) * (*inv_gui_scale);
        float new_screen_height = (float)(height) * (*inv_gui_scale);
        screen_set_size(
            screen,
            (int)(0.0 < new_screen_width) * (int)new_screen_width,
            (int)(0.0 < new_screen_height) * (int)new_screen_height);
        ((int *)screen)[6] = 0;
        ((int *)screen)[7] = 0;
        ((int *)screen)[8] = 0;
        ((int *)screen)[9] = 0;
        ((int *)screen)[10] = 0;
        ((int *)screen)[11] = 0;
        ((void (*)(void *))((*(int **)screen)[3]))(screen);
    }
}

float calculate_scale(int width, int height, float dpi) {
    float dpi_scale = (dpi <= 0.0f) ? 1.0f : (dpi / 96.0f);
    float width_scale = (float)width / 1920.0f;
    float height_scale = (float)height / 1080.0f;
    float combined_scale = (dpi_scale * 1.2) + ((width_scale + height_scale) * 0.8);
    combined_scale = fminf(fmaxf(roundf(combined_scale), 1.0f), 4.0f);
    return combined_scale;
}

static void apply_client_size_modern(int width, int height);
/* 0.13+ renamed the client resize entry point: MinecraftClient::setSize(int,int,float)
   does not exist any more, dlsym returns NULL and the old call jumped straight to
   address 0 - which is why any resize (and therefore F11 fullscreen) killed the
   game.  setRenderingSize + setUISizeAndScale are the pair the engine itself
   calls when the Android surface changes, so drive resize through those. */
static void apply_client_size_modern(int width, int height) {
    void *fn_size = android_dlsym(handle, "_ZN15MinecraftClient16setRenderingSizeEii");
    void *fn_ui = android_dlsym(handle, "_ZN15MinecraftClient17setUISizeAndScaleEiif");
    /* Pixel ratio of the UI layer.  3.0 (the Android phone default this was
       originally hard-coded to) made the engine lay the whole UI out at 3x the
       window - a 2160x1440 surface squeezed into 720x480, i.e. nine times the
       pixel work for every widget, and the reason the interface looked blurry
       and hitched; the text field glyphs also came out doubled.  1.0 matches a
       desktop window's pixel grid. */
    const char *ui_env = getenv("NINE_UI_SCALE");
    float ui_scale;
    if (ui_env) {
        ui_scale = (float)atof(ui_env);
    } else {
        /* 3.0 is the value the Android client uses and the one the screen
           layout (Options' guiScale / Config::getGuiScale) assumes: the UI is
           laid out in 240x160 logical units and that is what the hit-testing
           walks.  Feeding a different number to setUISizeAndScale alone makes
           the interface *draw* at one scale and *answer clicks* at another, so
           buttons react ~40 px away from where they are painted.  Keep 3.0 by
           default; NINE_UI_SCALE overrides for experiments. */
        /* The engine builds its glyph atlas at a fixed 2x, so a UI layer of 3.0
           draws every label 1.5x up from a smaller page: the text looks bold
           and smeared ("文字重影") and the buttons come out half again too big
           for the window.  2.0 draws the atlas 1:1 - the labels are crisp and
           the layout lands on the same grid the hit-test walks. */
        ui_scale = 2.0f;
        (void)calculate_scale;
    }
    /* 0.15/0.16 lay the UI out with the automatic scale implied by the window
       (the phone default: the largest of 1..3 that still leaves 320x240 units),
       and our requested scale only decides how big that layout is drawn.  At
       720x480 the engine therefore laid out in 360x240 units while drawing at
       3x, so every screen was 1.5x too big and the buttons overlapped.  Pass
       the scale the engine itself would pick, so both sides agree. */
    if (version_id >= version_id_0_15_0) {
        float auto_scale = (float)(width / 320 < height / 240 ? width / 320 : height / 240);
        if (auto_scale < 1.0f) auto_scale = 1.0f;
        if (auto_scale > 3.0f) auto_scale = 3.0f;
        ui_scale = auto_scale;
    }
    if (!ninecraft_app) return;
    if (fn_size) {
        call_with_custom_stack((void *)fn_size, NULL, 1024 * 1024, 3,
                               ninecraft_app, width, height);
    }
    if (fn_ui) {
        union { float f; int i; } u;
        u.f = ui_scale;
        call_with_custom_stack((void *)fn_ui, NULL, 1024 * 1024, 4,
                               ninecraft_app, width, height, u.i);
    }
    /* The engine recomputes GuiData::GuiScale itself from this call; writing the
       globals by hand afterwards desynchronises the draw transform from the
       hit-test walk (buttons start answering clicks ~40-90 px away), so leave
       them alone. */
    g_ui_w = width;
    g_ui_h = height;
    printf("resize: %dx%d via setRenderingSize\n", width, height);
    fflush(stdout);
}

static void set_ninecraft_size(int width, int height) {
    if (!minecraft_client_set_size) {
        apply_client_size_modern(width, height);
        return;
    }
    if (version_id >= version_id_0_10_0) {
        minecraft_client_set_size(ninecraft_app, width, height, 2.f);
    } else {
        minecraft_set_size(ninecraft_app, width, height);
    }
    size_t screen_offset;
    if (version_id == version_id_0_11_1) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_11_1;
    } else if (version_id == version_id_0_11_0) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_11_0;
    } else if (version_id == version_id_0_10_5) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_10_5;
    } else if (version_id == version_id_0_10_4) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_10_4;
    } else if (version_id == version_id_0_10_3) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_10_3;
    } else if (version_id == version_id_0_10_2) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_10_2;
    } else if (version_id == version_id_0_10_1) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_10_1;
    } else if (version_id == version_id_0_10_0) {
        screen_offset = MINECRAFTCLIENT_SCREEN_OFFSET_0_10_0;
    } else if (version_id == version_id_0_9_5) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_9_5;
    } else if (version_id == version_id_0_9_4) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_9_4;
    } else if (version_id == version_id_0_9_3) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_9_3;
    } else if (version_id == version_id_0_9_2) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_9_2;
    } else if (version_id == version_id_0_9_1) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_9_1;
    } else if (version_id == version_id_0_9_0) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_9_0;
    } else if (version_id == version_id_0_8_1) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_8_1;
    } else if (version_id == version_id_0_8_0) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_8_0;
    } else if (version_id == version_id_0_7_6) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_6;
    } else if (version_id == version_id_0_7_5) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_5;
    } else if (version_id == version_id_0_7_4) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_4;
    } else if (version_id == version_id_0_7_3) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_3;
    } else if (version_id == version_id_0_7_2) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_2;
    } else if (version_id == version_id_0_7_1) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_1;
    } else if (version_id == version_id_0_7_0) {
        screen_offset = NINECRAFTAPP_SCREEN_OFFSET_0_7_0;
    } else {
        return;
    }
    float ddpi = 96.0f;
    SDL_GetDisplayDPI(SDL_GetWindowDisplayIndex(_window), &ddpi, NULL, NULL);
    float scale = calculate_scale(width, height, ddpi);
    *(float *)android_dlsym(handle, "_ZN3Gui11InvGuiScaleE") = 1.0f / scale;
    *(float *)android_dlsym(handle, "_ZN3Gui8GuiScaleE") = scale;
    void *screen = *(void **)((char *)ninecraft_app + screen_offset);
    if (screen) {
        ((void (*)(void *, int, int))android_dlsym(handle, "_ZN6Screen7setSizeEii"))(screen, width / scale, height / scale);
    }
}

static void resize_callback(struct SDL_Window *window, int width, int height) {
    printf("resize: window %dx%d\n", width, height);
    fflush(stdout);
    if (version_id == version_id_0_1_0) {
        set_ninecraft_size_0_1_0(width, height);
    } else {
        set_ninecraft_size(width, height);
    }
}

/* Typed text goes to the screen object itself, not to a keyboard queue: every
   screen class carries handleTextChar(std::string const&, bool) in vtable slot
   0x64.  Screen's own version walks its children and feeds whichever TextBox
   reports focus; the screens with a field of their own (CreateWorldScreen, the
   rename dialog, ChatScreen) override it and hand the string straight to that
   box.  Writing to the slot covers all of them with one path, which is why the
   world-name box and the chat line now take both characters and backspace
   (0x08) from the keyboard. */
static int nc_is_chat_screen(void) {
    return nc_chat_active();
}

static int nc_screen_text_char(const char *utf8) {
    void *scr = nc_current_screen();
    void **vt;
    android_string_t str;
    if (!scr || !utf8 || !utf8[0]) return 0;
    vt = *(void ***)scr;
    if (!vt || !vt[0x64 / 4]) return 0;
    android_string_cstr(&str, utf8);
    if (getenv("NINE_TEXTDBG")) {
        printf("text: scr=%p slot=0x64 fn=so+%x built=\"%s\"\n", scr,
               (unsigned)((uintptr_t)vt[0x64 / 4] - g_so_base), android_string_to_str(&str));
        fflush(stdout);
    }
    ((void (*)(void *, void *, int))vt[0x64 / 4])(scr, &str, 0);
    return 1;
}

static void char_callback(struct SDL_Window *window, char *codepoint) {
    if (version_id >= version_id_0_13_0) {
        /* One path for every screen: the screen's own handleTextChar slot takes
           the character and hands it to whichever field has focus, chat
           included. */
        if (nc_screen_text_char(codepoint)) return;
    }
    if (is_keyboard_visible || version_id >= version_id_0_12_1) {
        chat_mod_append_char(codepoint[0]);
        if (version_id >= version_id_0_6_0 && version_id <= version_id_0_7_1) {
            keyboard_feed_text_0_6_0(codepoint[0]);
        } else if (version_id >= version_id_0_7_2 && version_id < version_id_0_13_0) {
            android_string_t str;
            android_string_cstr(&str, codepoint);
            keyboard_feed_text_0_7_2(&str, false);
        }
    }
}

void *chat_screen_create() {
    void **chat_screen_vtable = (void **)android_dlsym(handle, "_ZTV10ChatScreen");
    void *chat_screen;
    if (!chat_screen_vtable || !screen_construct) {
        return NULL;
    }
    chat_screen = malloc(0x48);
    if (!chat_screen) {
        return NULL;
    }
    screen_construct(chat_screen);
    *(void **)chat_screen = &chat_screen_vtable[2];
    return chat_screen;
}

#ifdef _WIN32
/* Borderless fullscreen instead of a display mode switch: SDL's
   SDL_WINDOW_FULLSCREEN_DESKTOP still goes through a window/surface
   re-creation on some drivers, and everything that follows (new drawable size,
   re-created context) hit the broken resize path.  Covering the monitor with a
   popup window keeps the GL context and the window alive, so the only thing
   that changes is the client rect - which now resizes through
   setRenderingSize. */
static void set_fullscreen_borderless(int on) {
    SDL_SysWMinfo wi;
    static RECT saved_rect;
    static LONG saved_style;
    static int have_saved = 0;
    HWND hwnd;
    SDL_VERSION(&wi.version);
    if (!_window || !SDL_GetWindowWMInfo(_window, &wi)) return;
    hwnd = wi.info.win.window;
    if (on) {
        MONITORINFO mi;
        if (!have_saved) {
            GetWindowRect(hwnd, &saved_rect);
            saved_style = GetWindowLongW(hwnd, GWL_STYLE);
            have_saved = 1;
        }
        memset(&mi, 0, sizeof(mi));
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
        SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        /* TOPMOST, not just TOP: Windows throttles a GL window that any other
           window covers - a taskbar strip or a stray always-on-top helper is
           enough - down to ~10 Hz presents while the swap call itself still
           returns in microseconds, so it reads as "fullscreen halves my frame
           rate" with no hitch and no obvious culprit.  Sitting at the top of
           the z-order keeps DWM compositing every frame at panel rate. */
        SetWindowPos(hwnd, HWND_TOPMOST,
                     mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        SetForegroundWindow(hwnd);
    } else {
        if (!have_saved) return;
        SetWindowLongW(hwnd, GWL_STYLE, saved_style);
        SetWindowPos(hwnd, HWND_NOTOPMOST, saved_rect.left, saved_rect.top,
                     saved_rect.right - saved_rect.left,
                     saved_rect.bottom - saved_rect.top,
                     SWP_FRAMECHANGED | SWP_NOZORDER);
    }
    printf("wnd: fullscreen %s\n", on ? "on" : "off");
    fflush(stdout);
}
#endif

/* ---- 0.12+ keyboard feeding -------------------------------------------
   0.12 dropped the old Keyboard singleton that keyboard_feed() pokes
   (_ZN8Keyboard7_inputsE / _states no longer exist in 0.13/0.14, so every
   key press went into a NULL vector: the desktop build received no gameplay
   keys at all - no WASD, no jump, no inventory hotkeys).  Keys now travel
   through InputEventQueue, which InputHandler owns at +0x98
   (InputHandler::ctor @0x29eb90 stores the InputEventQueue::ctor result
   there), and are pushed with
   InputEventQueue::enqueueButton(short, ButtonState, bool) @0x2790c0,
   exactly what AppPlatform_android does from its JNI key callback.
   NINE_KEYMAP selects the key numbering while we pin down which one the
   binding table uses: 0 = SDL keycode, 1 = SDL scancode, 2 = Android
   keycode, 3 = plain uppercase ASCII. */
static void *g_kf_enqueue;
static void *g_kf_get_input;
static int g_kf_map = -1;
static int g_kf_down_state = -1;
static int g_kf_dbg;
static int g_kf_rot;
static int g_kf_scan_base = 0xf8; /* +8 and wrap -> first press sweeps 0..7 */

/* The engine keeps every known button code in InputHandler::buttonRegistry
   (a std::map<short, ...>): InputHandler::handleButtonEvent @0x297c40 looks
   the incoming code up in it and drops the event when it is absent.  Walking
   that tree once tells us the exact numbering the binding table uses, which
   is otherwise invisible. */
static void dump_button_registry(void *ih, void *get_reg_fn) {
    unsigned char *map, *node, *parent;
    unsigned *n;
    int i;
    if (!get_reg_fn) return;
    map = (unsigned char *)((void *(*)(void *))get_reg_fn)(ih);
    if (!map || (size_t)map < 0x10000) return;
    n = (unsigned *)(map + 0x10);
    printf("kf: registry map=%p size=%u\n", map, *n);
    node = *(unsigned char **)(map + 8);   /* leftmost */
    for (i = 0; i < 64 && node; i++) {
        printf("kf:   code=%d\n", *(short *)(node + 0x10));
        /* in-order successor */
        if (*(unsigned char **)(node + 0x0c)) {          /* right child */
            node = *(unsigned char **)(node + 0x0c);
            while (*(unsigned char **)(node + 0x08))
                node = *(unsigned char **)(node + 0x08);
        } else {
            parent = *(unsigned char **)(node + 0x04);
            while (parent && node == *(unsigned char **)(parent + 0x0c)) {
                node = parent;
                parent = *(unsigned char **)(parent + 0x04);
            }
            node = parent;
            if (node == map) node = NULL;   /* header reached */
        }
    }
    fflush(stdout);
}

/* Button queue access, kept as close to the pre-0.11 code as this build allows:
   read the engine's InputHandler and push the game key code into the queue it
   owns.  MinecraftClient::getInput() returns the MinecraftInputHandler, the
   InputHandler half is at +0x10 and its InputEventQueue at +0x98
   (InputHandler::ctor @0x29eb90 stores it there). */
static void *kf_queue(void) {
    void *inp, *ih, *q;
    /* Touching the client before a level exists is what blackens start-up: the
       input handler is only fully wired once the game screen is up. */
    if (!ninecraft_is_in_game()) return NULL;
    if (!g_kf_get_input)
        g_kf_get_input = android_dlsym(handle, "_ZNK15MinecraftClient8getInputEv");
    if (!g_kf_get_input || !ninecraft_app) return NULL;
    inp = ((void *(*)(void *))g_kf_get_input)(ninecraft_app);
    if (!inp) return NULL;
    ih = *(void **)((char *)inp + 0x10);
    if ((uintptr_t)ih < 0x10000u) return NULL;
    q = *(void **)((char *)ih + 0x98);
    return ((uintptr_t)q > 0x10000u) ? q : NULL;
}

/* Movement keys.  0.14's binding tables carry no keyboard entries (this is the
   Pocket Edition build: touch and gamepad only), so the button queue alone cannot
   walk the player.  InputEventQueue::enqueueDirection is the channel the touch
   D-pad and the gamepad mapper both end up in, so driving it gives real WASD
   movement without going through any mapping table. */
extern void *ninecraft_client(void);

/* Current local player, or NULL while a level is still loading. */
static void *ninecraft_local_player(void) {
    static void *fn;
    void *client = ninecraft_client();
    if (!client || !g_so_base) return NULL;
    if (!fn) fn = android_dlsym(handle, "_ZN15MinecraftClient14getLocalPlayerEv");
    if (!fn) return NULL;
    return ((void *(*)(void *))fn)(client);
}


static int g_sneak = 0;
static int g_jump_held = 0;
static int g_jump_frames = 0;
static float g_dir_x = 0.0f, g_dir_z = 0.0f;
static int g_dir_id = 0;
static void *g_dir_enq_fn;
static int g_dir_inited;

static void send_direction(void) {
    void *q;
    if (!ninecraft_is_in_game()) return;
    if (!g_dir_inited) {
        const char *e = getenv("NINE_DIRID");
        g_dir_inited = 1;
        g_dir_id = e ? atoi(e) : 0;
        g_dir_enq_fn = android_dlsym(handle, "_ZN15InputEventQueue16enqueueDirectionE11DirectionIdff");
        printf("dir: enqueueDirection=%p id=%d\n", g_dir_enq_fn, g_dir_id);
        fflush(stdout);
    }
    if (!g_dir_enq_fn) return;
    q = kf_queue();
    if (!q) return;
    ((void (*)(void *, int, float, float))g_dir_enq_fn)(q, g_dir_id, g_dir_x, g_dir_z);
}

void ninecraft_selftest_dir(float dx, float dz) {
    g_dir_x = dx;
    g_dir_z = dz;
    send_direction();
}

int ninecraft_set_jumping(int on);
void ninecraft_selftest_jump(void) {
    key_feed_code(57, 1);
    key_feed_code(57, 0);
}

void ninecraft_selftest_sneak(int on) {
    g_sneak = on ? 1 : 0;
    nc_sneak(g_sneak);
}

void ninecraft_send_direction_tick(void) {
    /* Only while a key is actually held: a steady (0,0) every frame would
       overwrite the vector the on-screen D-pad writes into the same slot. */
    if (g_dir_x == 0.0f && g_dir_z == 0.0f) return;
    send_direction();
}

int ninecraft_view_touch_mode(void) {
    return getenv("NINE_VIEWTOUCH") != NULL;
}

/* Mouse look.  LocalPlayer::localPlayerTurn(Vec2 const&) @0x493230 is the one
   function the engine itself uses to apply a look delta - yaw wrap, pitch clamp
   and the interpolated copies all happen inside it, so calling it is the same as
   a real input device turning the camera. */
void ninecraft_feed_view(float dx, float dy) {
    static float sens = -1.0f;
    /* One path only: LocalPlayer::localPlayerTurn takes the same delta a real
       input device would hand it (yaw wrap, pitch clamp, interpolation all
       inside).  The old pre-0.11 build turned through the controller sticks;
       this is the same motion, just applied per event instead of per frame, so
       the deltas are not sent twice (that doubled the speed and let the two
       paths pick opposite signs). */
    extern int ninecraft_look_delta(float dyaw, float dpitch);
    if (sens < 0.0f) { const char *e = getenv("NINE_LOOKSENS"); sens = e ? (float)atof(e) : 0.9f; }
    /* The Vec2 LocalPlayer::localPlayerTurn takes is {pitch, yaw} on this build,
       not {yaw, pitch}: a purely horizontal mouse delta was tilting the view
       instead of turning it, which is exactly what "the mouse is inverted"
       looked like.  Y goes to pitch and X goes to yaw; both signs are flipped
       against the raw delta because the engine's turn axes run opposite to the
       on-screen motion (up on the pad = look up, right on the pad = turn right). */
    ninecraft_look_delta(-dy * sens, dx * sens);
}

/* One game key into the queue - the 0.13+ form of keyboard_feed().  Both the
   real keyboard and the scripted driver go through it. */
static void key_feed_code(int code, int st) {
    void *q;
    if (!code) return;
    if (!g_kf_enqueue)
        g_kf_enqueue = android_dlsym(handle, "_ZN15InputEventQueue13enqueueButtonEs11ButtonStateb");
    if (!g_kf_enqueue) return;
    q = kf_queue();
    if (!q) return;
    ((void (*)(void *, int, int, int))g_kf_enqueue)(q, code, st, 0);
}

static void key_feed_modern(int sdlkey, int scancode, int down) {
    /* The keyboard is the game's controller here: every key below drives the
       engine through the same call its own buttons end in. */
    (void)scancode;
    /* Touchscreen mode is the engine's own control layer for movement and
       actions - but the keyboard is not dead there: ESC/back, the chat opener
       and text editing have always worked on a phone with a keyboard attached,
       and on 0.13/0.15/0.16 (which stay in touch mode) a lost ESC meant there
       was no way out of a level at all. */
    if (g_touch_seed) {
        if (down && sdlkey == SDLK_ESCAPE) {
            /* MinecraftClient::handleBack is the exact call a real ESC makes on
               these builds (see the 0.10+ branch below); routing through the
               generic "back" action instead walked screen vtables that differ
               per version and faulted. */
            if (minecraft_client_handle_back && ninecraft_is_in_game()) {
#ifdef _WIN32
                call_with_custom_stack(minecraft_client_handle_back, NULL, 1024*1024, 2, ninecraft_app, false);
#else
                minecraft_client_handle_back(ninecraft_app, false);
#endif
            }
            return;
        }
        return;
    }
    /* A chat box on top owns RETURN: 0.11 sent MCKEY_SIGN_ENTER and the screen
       delivered the line; ChatScreen::sendChatMessage is the same action. */
    if (down && sdlkey == SDLK_RETURN) {
        if (nc_chat_active()) {
            void *fn = nc_sym("_ZN10ChatScreen15sendChatMessageEv");
            if (fn) { ((void (*)(void *))(fn)) (nc_current_screen()); return; }
        }
    }
    {
        /* Outside a level the keyboard is not a game controller, but it is not
           dead either: ESC backs out of whatever screen is on top, T and "/"
           open the chat, and RETURN/BACKSPACE reach the engine so a text field
           can be driven from the keyboard.  Everything else belongs to the
           level. */
        extern int ninecraft_is_in_game(void);
        int in_world = world_captured();
        if (!in_world) {
            if (!down) return;
            if (sdlkey == SDLK_ESCAPE) {
                /* In a menu ESC is the back button, exactly like 0.11's
                   MCKEY_MENU_CANCEL.  On the title screen there is nothing to
                   go back to, so it is ignored. */
                if (ninecraft_is_in_game()) nc_action("back", 0);
                return;
            }
            if (sdlkey == SDLK_RETURN || sdlkey == SDLK_BACKSPACE ||
                sdlkey == SDLK_DELETE) {
                int kc = getGameKeyCode(sdlkey);
                /* Deleting is the 0x08 character in this engine, for chat just
                   as much as for a menu field. */
                if (down && (sdlkey == SDLK_BACKSPACE || sdlkey == SDLK_DELETE) &&
                    nc_screen_text_char("\b"))
                    return;
                if (kc) key_feed_code(kc, down);
            }
            return;
        }
    }
    if (!getenv("NINE_NOKBD2")) {
        /* Keyboard is bound only while "play with touchscreen" is off - the
           touch build owns the input stack otherwise, and injecting keys there
           fights the on-screen controls.  Holding state lives here; the frame
           loop re-sends it because a queue entry is consumed by the next tick. */
        int changed = 0;
        switch (sdlkey) {
            case SDLK_w: g_dir_z = down ? 1.0f : 0.0f; changed = 1; break;
            case SDLK_s: g_dir_z = down ? -1.0f : 0.0f; changed = 1; break;
            case SDLK_a: g_dir_x = down ? 1.0f : 0.0f; changed = 1; break;
            case SDLK_d: g_dir_x = down ? -1.0f : 0.0f; changed = 1; break;
            case SDLK_UP:    g_look_key_y = down ? -1 : 0; break;
            case SDLK_DOWN:  g_look_key_y = down ?  1 : 0; break;
            case SDLK_LEFT:  g_look_key_x = down ? -1 : 0; break;
            case SDLK_RIGHT: g_look_key_x = down ?  1 : 0; break;
            case SDLK_SPACE:
            case SDLK_h:
                /* Jump: 0.11 fed MCKEY_JUMP.  On this build the same action
                   lives in Mob::setJumping - the state the player's own tick
                   turns into a ground jump and clears on landing. */
                nc_action(down ? "jump" : "jumpoff", 0);
                g_jump_held = down ? 1 : 0;
                break;
            case SDLK_LSHIFT:
            case SDLK_RSHIFT:
                /* Held, not toggled.  _toggleSneak is the on-screen button and
                   stays on after a tap, which is not what a shift key does.
                   0.11 fed MCKEY_SNEAK down/up and the handler mirrored it into
                   +0x4e; the same single bit is written here on the key's own
                   edges, and nothing else - no setSneaking (it leaves the
                   movement handler dead) and no toggle. */
                {
                    void *mi = nc_move_input();
                    if (mi) *(char *)((char *)mi + 0x4e) = down ? 1 : 0;
                }
                break;
            case SDLK_LCTRL:
                /* Sprint is not an input bit the handler toggles - the player
                   owns it, and setSprinting is idempotent (it compares first),
                   so a held CTRL maps straight onto it. */
                {
                    void *lp = ninecraft_local_player();
                    if (lp) nc_call("_ZN11LocalPlayer12setSprintingEb", lp, down ? 1 : 0, 1);
                    nc_sprint(down ? 1 : 0);
                }
                break;
            case SDLK_ESCAPE:
                if (down) nc_action("pause", 0);
                break;
            case SDLK_e:
                if (down) nc_action("inv", 0);
                break;
            case SDLK_t:
            case SDLK_SLASH: {
                /* 0.14 has no chat press handler, only a release that crashes if
                   no chat screen is up; the screen chooser is the safe door and
                   is what the engine's own chat button ends in.  The key itself
                   is also a character, so the text input that follows is
                   dropped for a moment instead of being typed into the box. */
                static unsigned int last_open = 0;
                unsigned int now = SDL_GetTicks();
                void *get_chooser, *chooser;
                extern int ninecraft_is_showing_menu(void);
                if (!down) break;
                if (last_open && now - last_open < 400u) break;
                /* Chat only belongs to the world: pushing it from a menu (the
                   language list of the world-create screen, a paused game) has
                   no player to attach to and takes the process down. */
                if (ninecraft_is_showing_menu()) break;
                get_chooser = nc_sym("_ZNK15MinecraftClient16getScreenChooserEv");
                chooser = (get_chooser && ninecraft_app)
                        ? ((void *(*)(void *))get_chooser)(ninecraft_app) : NULL;
                if (!chooser) break;
                nc_call("_ZN13ScreenChooser14pushChatScreenEv", chooser, 0, 0);
                last_open = now;
                g_text_suppress_until = now + 250u;
                if (sdlkey == SDLK_SLASH) g_pending_chat_slash = 3;
                break;
            }
            case SDLK_q:
                if (down) nc_action("drop", 0);
                break;
            case SDLK_BACKSPACE:
            case SDLK_DELETE:
                /* Every text field on this build deletes on the 0x08 character:
                   the chat screen's own handler trims the last utf8 character
                   and menus hand it to the focused box.  Feeding the engine the
                   key code as well is what used to stall the game. */
                if (down && nc_screen_text_char("\b")) break;
                key_feed_code(MCKEY_SIGN_BACKSPACE, down ? 1 : 0);
                break;
            case SDLK_F5:
                if (down) nc_act("_ZN15MinecraftClient38handleToggleThirdPersonViewButtonPressEv", 0, 0);
                break;
            case SDLK_F1:
                if (down) nc_act("_ZN15MinecraftClient24handleHideGuiButtonPressEv", 0, 0);
                break;
            case SDLK_F2:
                if (down) nc_act("_ZN15MinecraftClient23handleRequestScreenshotEv", 0, 0);
                break;
            case SDLK_F3:
                if (down) nc_act("_ZN15MinecraftClient28handleRenderDebugButtonPressEv", 0, 0);
                break;
            case SDLK_F4:
                if (down) nc_act("_ZN15MinecraftClient31handleToggleGameModeButtonPressEv", 0, 0);
                break;
            case SDLK_F6:
                if (down) nc_act("_ZN15MinecraftClient31handleToggleFlyFlastButtonPressEv", 0, 0);
                break;
            case SDLK_F7:
                if (down) nc_act("_ZN15MinecraftClient39handleDecreaseRenderDistanceButtonPressEv", 0, 0);
                break;
            case SDLK_F8:
                if (down) nc_act("_ZN15MinecraftClient39handleIncreaseRenderDistanceButtonPressEv", 0, 0);
                break;
            case SDLK_1: case SDLK_2: case SDLK_3: case SDLK_4: case SDLK_5:
            case SDLK_6: case SDLK_7: case SDLK_8: case SDLK_9:
                if (down) nc_action("slot", sdlkey - SDLK_1);
                break;
            default: break;
        }
        if (changed) send_direction();
    }
    /* Everything the keyboard owns is handled above.  Feeding the same key to
       the engine's button queue as well fired every action twice (ESC opened
       the pause screen twice, SHIFT fought the sneak input bit it had just
       written), so the queue is not fed from here any more. */
}

static void write_touchscreen_option(int value);
static void toggle_touch_option(void);

static void key_callback(struct SDL_Window *window, int key, int scancode, int action, int mod) {
    int android_key = sdl_to_android_key(key);
    if (action == SDL_KEYDOWN) {
        mod_loader_execute_on_key_pressed(android_key);
    } else if (action == SDL_KEYUP) {
        mod_loader_execute_on_key_released(android_key);
    }
    if (key == SDLK_F9) {
        /* The "Use touchscreen" switch every build shares (Ctrl+... none): it
           writes ctrl_usetouchscreen the way 0.11's own options screen did and
           the engine follows it immediately. */
        if (action == SDL_KEYDOWN) toggle_touch_option();
    } else if (key == SDLK_F11) {
        if (action == SDL_KEYDOWN) {
            is_fullscreen = !is_fullscreen;
#ifdef _WIN32
            set_fullscreen_borderless(is_fullscreen);
#else
            SDL_SetWindowFullscreen(_window, is_fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
#endif
        }
    } else {
        if (key == SDLK_LCTRL) {
            if (action == SDL_KEYDOWN) {
                ctrl_pressed = true;
            } else if (action == SDL_KEYUP) {
                ctrl_pressed = false;
            }
        }
        int game_keycode = getGameKeyCode(key);
        if (key == SDLK_q && action == SDL_KEYDOWN && mouse_pointer_hidden && version_id >= version_id_0_5_0 && version_id <= version_id_0_11_1) {
            size_t player_offset, inventory_offset;
            if (version_id == version_id_0_5_0) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_5_0;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_5_0;
            } else if (version_id == version_id_0_5_0_j) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_5_0_J;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_5_0_J;
            } else if (version_id == version_id_0_6_0) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_6_0;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_6_0;
            } else if (version_id == version_id_0_6_1) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_6_1;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_6_1;
            } else if (version_id == version_id_0_7_0) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_0;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_0;
            } else if (version_id == version_id_0_7_1) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_1;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_1;
            } else if (version_id == version_id_0_7_2) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_2;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_2;
            } else if (version_id == version_id_0_7_3) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_3;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_3;
            } else if (version_id == version_id_0_7_4) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_4;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_4;
            } else if (version_id == version_id_0_7_5) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_5;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_5;
            } else if (version_id == version_id_0_7_6) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_7_6;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_7_6;
            } else if (version_id == version_id_0_8_0) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_8_0;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_8_0;
            } else if (version_id == version_id_0_8_1) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_8_1;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_8_1;
            } else if (version_id == version_id_0_9_0) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_9_0;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_9_0;
            } else if (version_id == version_id_0_9_1) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_9_1;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_9_1;
            } else if (version_id == version_id_0_9_2) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_9_2;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_9_2;
            } else if (version_id == version_id_0_9_3) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_9_3;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_9_3;
            } else if (version_id == version_id_0_9_4) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_9_4;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_9_4;
            } else if (version_id == version_id_0_9_5) {
                player_offset = MINECRAFT_LOCAL_PLAYER_OFFSET_0_9_5;
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_9_5;
            } else if (version_id == version_id_0_10_0) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_10_0;
            } else if (version_id == version_id_0_10_1) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_10_1;
            } else if (version_id == version_id_0_10_2) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_10_2;
            } else if (version_id == version_id_0_10_3) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_10_3;
            } else if (version_id == version_id_0_10_4) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_10_4;
            } else if (version_id == version_id_0_10_5) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_10_5;
            } else if (version_id == version_id_0_11_0) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_11_0;
            } else if (version_id == version_id_0_11_1) {
                inventory_offset = PLAYER_INVENTORY_OFFSET_0_11_1;
            }
            void *player = NULL;
            if (version_id >= version_id_0_5_0 && version_id <= version_id_0_9_5) {
                player = *(void **)((char *)ninecraft_app + player_offset);
            } else if (version_id >= version_id_0_10_0 && version_id <= version_id_0_11_1) {
                player = minecraft_client_get_local_player(ninecraft_app);
            }
            if (player) {
                bool is_creative = ((bool (*)(void *))android_dlsym(handle, "_ZN9Minecraft14isCreativeModeEv"))(ninecraft_app);
                if (!is_creative) {
                    void *player_inventory = *(void **)((char *)player + inventory_offset);
                    void *item_instance = NULL;
                    if (version_id >= version_id_0_11_0 && version_id <= version_id_0_11_1) {
                        item_instance = ((void *(*)(void *))android_dlsym(handle, "_ZNK9Inventory15getSelectedItemEv"))(player_inventory);
                    } else {
                        item_instance = ((void *(*)(void *))android_dlsym(handle, "_ZN9Inventory11getSelectedEv"))(player_inventory);
                    }
                    if (item_instance) {
                        bool is_empty = ((bool (*)(void *))android_dlsym(handle, "_ZNK12ItemInstance6isNullEv"))(item_instance);
                        if (!is_empty) {
                            void *item_instance_copy = ((void *(*)(void *, void *))android_dlsym(handle, "_ZN12ItemInstance5cloneEPKS_"))(item_instance, NULL);
                            if (!ctrl_pressed) {
                                *(int8_t *)item_instance_copy = 1;
                                *(int8_t *)item_instance -= 1;
                            }
                            if (*(int8_t *)item_instance < 1 || ctrl_pressed) {
                                android_vector_t *slots = NULL;
                                if (version_id >= version_id_0_11_0 && version_id <= version_id_0_11_1) { 
                                    slots = (android_vector_t *)((char *)player_inventory + 16);
                                } else {
                                    slots = ((android_vector_t *(*)(void *))android_dlsym(handle, "_ZN16FillingContainer11getSlotListERi"))(player_inventory);
                                }
                                size_t slot = 0;
                                for (; slot < android_vector_size(slots, sizeof(void *)); ++slot) {
                                    if (*(void **)android_vector_at(slots, slot, sizeof(void *)) == item_instance) {
                                        break;
                                    }
                                }
                                ((void (*)(void *, int))android_dlsym(handle, "_ZN16FillingContainer7releaseEi"))(player_inventory, slot);
                                ((void (*)(void *, int))android_dlsym(handle, "_ZN16FillingContainer22compressLinkedSlotListEi"))(player_inventory, slot);
                            }

                            if (version_id >= version_id_0_5_0 && version_id <= version_id_0_7_1) {
                                ((void (*)(void *, void *, bool))android_dlsym(handle, "_ZN11LocalPlayer4dropEP12ItemInstanceb"))(player, item_instance_copy, false);
                            } else if (version_id >= version_id_0_7_2 && version_id <= version_id_0_11_1) {
                                ((void (*)(void *, void *, bool))android_dlsym(handle, "_ZN11LocalPlayer4dropEPK12ItemInstanceb"))(player, item_instance_copy, false);
                            }
                        }
                    }
                }
            }         
        } else if (mouse_pointer_hidden && key == SDLK_LSHIFT && version_id <= version_id_0_4_0_j) {
            if (controller_states) {
                if (action == SDL_KEYDOWN) {
                    controller_states[0] = 1;
                } else if (action == SDL_KEYUP) {
                    controller_states[0] = 0;
                }
            }
        } else if (mouse_pointer_hidden && key == SDLK_t) {
            if (action == SDL_KEYDOWN) {
                if (version_id >= version_id_0_7_0 && version_id <= version_id_0_11_1) {
                    size_t minecraft_screenchooser_offset;
                    if (version_id == version_id_0_7_0) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_0;
                    } else if (version_id == version_id_0_7_1) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_1;
                    } else if (version_id == version_id_0_7_2) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_2;
                    } else if (version_id == version_id_0_7_3) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_3;
                    } else if (version_id == version_id_0_7_4) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_4;
                    } else if (version_id == version_id_0_7_5) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_5;
                    } else if (version_id == version_id_0_7_6) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_7_6;
                    } else if (version_id == version_id_0_8_0) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_8_0;
                    } else if (version_id == version_id_0_8_1) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_8_1;
                    } else if (version_id == version_id_0_9_0) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_9_0;
                    } else if (version_id == version_id_0_9_1) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_9_1;
                    } else if (version_id == version_id_0_9_2) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_9_2;
                    } else if (version_id == version_id_0_9_3) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_9_3;
                    } else if (version_id == version_id_0_9_4) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_9_4;
                    } else if (version_id == version_id_0_9_5) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_9_5;
                    } else if (version_id == version_id_0_10_0) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_10_0;
                    } else if (version_id == version_id_0_10_1) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_10_1;
                    } else if (version_id == version_id_0_10_2) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_10_2;
                    } else if (version_id == version_id_0_10_3) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_10_3;
                    } else if (version_id == version_id_0_10_4) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_10_4;
                    } else if (version_id == version_id_0_10_5) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_10_5;
                    } else if (version_id == version_id_0_11_0) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_11_0;
                    } else if (version_id == version_id_0_11_1) {
                        minecraft_screenchooser_offset = MINECRAFT_SCREENCHOOSER_OFFSET_0_11_1;
                    }
                    void *minecraft_screenchooser = NULL;
                    if (version_id >= version_id_0_10_0) {
                        minecraft_screenchooser = *(void **)((char *)ninecraft_app + minecraft_screenchooser_offset);
                    } else {
                        minecraft_screenchooser = (void *)((char *)ninecraft_app + minecraft_screenchooser_offset);
                    }
                    if (version_id >= version_id_0_9_0) {
                        ((void (*)(void *, int))android_dlsym(handle, "_ZN13ScreenChooser9setScreenE8ScreenId"))(minecraft_screenchooser, 5);
                    } else {
                        ((void (*)(void *, int))android_dlsym(handle, "_ZN13ScreenChooser9setScreenE8ScreenId"))(minecraft_screenchooser, 7);
                    }
                } else if (version_id >= version_id_0_1_0 && version_id <= version_id_0_6_1) {
                    void *chat_screen = chat_screen_create();
                    if (chat_screen) {
                        minecraft_set_screen(ninecraft_app, chat_screen);
                    }
                }
            }
        } else if (version_id >= version_id_0_1_1 && key == SDLK_ESCAPE) {
            if (action == SDL_KEYDOWN) {
                if (version_id >= version_id_0_10_0) {
#ifdef _WIN32
                    call_with_custom_stack(minecraft_client_handle_back, NULL, 1024*1024, 2, ninecraft_app, false);
#else
                    minecraft_client_handle_back(ninecraft_app, false);
#endif
                } else {
                    ninecraft_app_handle_back(ninecraft_app, false);
                }
            }
        } else if (version_id >= version_id_0_13_0 && action == SDL_KEYDOWN) {
            key_feed_modern(key, scancode, 1);
        } else if (version_id >= version_id_0_13_0 && action == SDL_KEYUP) {
            key_feed_modern(key, scancode, 0);
        } else if (action == SDL_KEYDOWN && game_keycode) {
            keyboard_feed(game_keycode, 1);
        } else if (action == SDL_KEYUP && game_keycode) {
            keyboard_feed(game_keycode, 0);
        }
    }
}

void grab_mouse() {
    puts("grab_mouse");
    mouse_pointer_hidden = true;
    SDL_ShowCursor(SDL_DISABLE);
    SDL_SetRelativeMouseMode(true);
    SDL_SetWindowGrab(_window, true);
    mod_loader_execute_on_minecraft_grab_mouse(ninecraft_app, version_id);
}

void release_mouse() {
    puts("release_mouse");
    mouse_pointer_hidden = false;
    SDL_ShowCursor(SDL_ENABLE);
    SDL_SetRelativeMouseMode(false);
    SDL_SetWindowGrab(_window, false);
    mod_loader_execute_on_minecraft_release_mouse(ninecraft_app, version_id);
}

void gles_hook() {
    add_custom_hook("glAlphaFunc", (void *)gl_alpha_func);
    add_custom_hook("glBindBuffer", (void *)gl_bind_buffer);
    add_custom_hook("glBindTexture", (void *)gl_bind_texture);
    add_custom_hook("glBlendFunc", (void *)gl_blend_func);
    add_custom_hook("glBufferData", (void *)gl_buffer_data);
    add_custom_hook("glClear", (void *)gl_clear);
    add_custom_hook("glClearColor", (void *)gl_clear_color);
    add_custom_hook("glColor4f", (void *)gl_color_4_f);
    add_custom_hook("glColorMask", (void *)gl_color_mask);
    add_custom_hook("glColorPointer", (void *)gl_color_pointer);
    add_custom_hook("glCullFace", (void *)gl_cull_face);
    add_custom_hook("glDeleteBuffers", (void *)gl_delete_buffers);
    add_custom_hook("glDeleteTextures", (void *)gl_delete_textures);
    add_custom_hook("glDepthFunc", (void *)gl_depth_func);
    add_custom_hook("glDepthMask", (void *)gl_depth_mask);
    add_custom_hook("glDepthRangef", (void *)gl_depth_range_f);
    add_custom_hook("glDisable", (void *)gl_disable);
    add_custom_hook("glDisableClientState", (void *)gl_disable_client_state);
    add_custom_hook("glDrawArrays", (void *)gl_draw_arrays);
    add_custom_hook("glEnable", (void *)gl_enable);
    add_custom_hook("glEnableClientState", (void *)gl_enable_client_state);
    add_custom_hook("glFogf", (void *)gl_fog_f);
    add_custom_hook("glFogfv", (void *)gl_fog_f_v);
    add_custom_hook("glFogx", (void *)gl_fog_x);
    add_custom_hook("glGenTextures", (void *)gl_gen_textures);
    add_custom_hook("glGetFloatv", (void *)gl_get_float_v);
    add_custom_hook("glGetString", (void *)gl_get_string);
    add_custom_hook("glHint", (void *)gl_hint);
    add_custom_hook("glLineWidth", (void *)gl_line_width);
    add_custom_hook("glLoadIdentity", (void *)gl_load_identity);
    add_custom_hook("glMatrixMode", (void *)gl_matrix_mode);
    add_custom_hook("glMultMatrixf", (void *)gl_mult_matrix_f);
    add_custom_hook("glNormal3f", (void *)gl_normal_3_f);
    add_custom_hook("glOrthof", (void *)gl_ortho_f);
    add_custom_hook("glPolygonOffset", (void *)gl_polygon_offset);
    add_custom_hook("glPopMatrix", (void *)gl_pop_matrix);
    add_custom_hook("glPushMatrix", (void *)gl_push_matrix);
    add_custom_hook("glReadPixels", (void *)gl_read_pixels);
    add_custom_hook("glRotatef", (void *)gl_rotate_f);
    add_custom_hook("glScalef", (void *)gl_scale_f);
    add_custom_hook("glScissor", (void *)gl_scissor);
    add_custom_hook("glShadeModel", (void *)gl_shade_model);
    add_custom_hook("glTexCoordPointer", (void *)gl_tex_coord_pointer);
    add_custom_hook("glTexImage2D", (void *)gl_tex_image_2_d);
    add_custom_hook("glTexParameteri", (void *)gl_tex_parameter_i);
    add_custom_hook("glTexSubImage2D", (void *)gl_tex_sub_image_2_d);
    add_custom_hook("glTranslatef", (void *)gl_translate_f);
    add_custom_hook("glVertexPointer", (void *)gl_vertex_pointer);
    add_custom_hook("glViewport", (void *)gl_viewport);
    add_custom_hook("glDrawElements", (void *)gl_draw_elements);
    add_custom_hook("glGetError", (void *)gl_get_error);
    add_custom_hook("glGenBuffers", (void *)gl_gen_buffers);
    add_custom_hook("glStencilFunc", (void *)gl_stencil_func);
    add_custom_hook("glStencilMask", (void *)gl_stencil_mask);
    add_custom_hook("glLightModelf", (void *)gl_light_model_f);
    add_custom_hook("glLightfv", (void *)gl_light_f_v);
    add_custom_hook("glNormalPointer", (void *)gl_normal_pointer);
    add_custom_hook("glStencilOp", (void *)gl_stencil_op);
    add_custom_hook("glActiveTexture", (void *)gl_active_texture);
    add_custom_hook("glAttachShader", (void *)gl_attach_shader);
    add_custom_hook("glClearStencil", (void *)gl_clear_stencil);
    add_custom_hook("glCompileShader", (void *)gl_compile_shader);
    add_custom_hook("glCreateProgram", (void *)gl_create_program);
    add_custom_hook("glCreateShader", (void *)gl_create_shader);
    add_custom_hook("glDeleteProgram", (void *)gl_delete_program);
    add_custom_hook("glEnableVertexAttribArray", (void *)gl_enable_vertex_attrib_array);
    add_custom_hook("glGetActiveAttrib", (void *)gl_get_active_attrib);
    add_custom_hook("glGetActiveUniform", (void *)gl_get_active_uniform);
    add_custom_hook("glGetAttribLocation", (void *)gl_get_attrib_location);
    add_custom_hook("glGetProgramInfoLog", (void *)gl_get_program_info_log);
    add_custom_hook("glGetProgramiv", (void *)gl_get_program_i_v);
    add_custom_hook("glGetShaderInfoLog", (void *)gl_get_shader_info_log);
    add_custom_hook("glGetShaderiv", (void *)gl_get_shader_i_v);
    add_custom_hook("glGetShaderPrecisionFormat", (void *)gl_get_shader_precision_format);
    add_custom_hook("glGetUniformLocation", (void *)gl_get_uniform_location);
    add_custom_hook("glLinkProgram", (void *)gl_link_program);
    add_custom_hook("glReleaseShaderCompiler", (void *)gl_release_shader_compiler);
    add_custom_hook("glShaderSource", (void *)gl_shader_source);
    add_custom_hook("glUniform1fv", (void *)gl_uniform_1_f_v);
    add_custom_hook("glUniform1iv", (void *)gl_uniform_1_i_v);
    add_custom_hook("glUniform2fv", (void *)gl_uniform_2_f_v);
    add_custom_hook("glUniform2iv", (void *)gl_uniform_2_i_v);
    add_custom_hook("glUniform3fv", (void *)gl_uniform_3_f_v);
    add_custom_hook("glUniform3iv", (void *)gl_uniform_3_i_v);
    add_custom_hook("glUniform4fv", (void *)gl_uniform_4_f_v);
    add_custom_hook("glUniform4iv", (void *)gl_uniform_4_i_v);
    add_custom_hook("glUniformMatrix2fv", (void *)gl_uniform_matrix_2_f_v);
    add_custom_hook("glUniformMatrix3fv", (void *)gl_uniform_matrix_3_f_v);
    add_custom_hook("glUniformMatrix4fv", (void *)gl_uniform_matrix_4_f_v);
    add_custom_hook("glUseProgram", (void *)gl_use_program);
    add_custom_hook("glVertexAttribPointer", (void *)gl_vertex_attrib_pointer);
    add_custom_hook("glStencilFuncSeparate", (void *)gl_stencil_func_separate);
    add_custom_hook("glStencilOpSeparate", (void *)gl_stencil_op_separate);
    add_custom_hook("glDeleteShader", (void *)gl_delete_shader);
    add_custom_hook("glUniform1i", (void *)gl_uniform_1_i);
    add_custom_hook("glBufferSubData", (void *)gl_buffer_sub_data);
    /* GLES2 补充 (0.14+ 引擎) */
    add_custom_hook("glBindAttribLocation", (void *)gl_bind_attrib_location);
    add_custom_hook("glCompressedTexImage2D", (void *)gl_compressed_tex_image_2_d);
    add_custom_hook("glCompressedTexSubImage2D", (void *)gl_compressed_tex_sub_image_2_d);
    add_custom_hook("glPixelStorei", (void *)gl_pixel_store_i);
    add_custom_hook("glFrontFace", (void *)gl_front_face);
    add_custom_hook("glFinish", (void *)gl_finish);
    add_custom_hook("glFlush", (void *)gl_flush);
    add_custom_hook("glDetachShader", (void *)gl_detach_shader);
    add_custom_hook("glDisableVertexAttribArray", (void *)gl_disable_vertex_attrib_array);
    add_custom_hook("glValidateProgram", (void *)gl_validate_program);
    add_custom_hook("glVertexAttrib1f", (void *)gl_vertex_attrib_1_f);
    add_custom_hook("glVertexAttrib2f", (void *)gl_vertex_attrib_2_f);
    add_custom_hook("glVertexAttrib3f", (void *)gl_vertex_attrib_3_f);
    add_custom_hook("glVertexAttrib4f", (void *)gl_vertex_attrib_4_f);
    add_custom_hook("glVertexAttrib4fv", (void *)gl_vertex_attrib_4_f_v);
    add_custom_hook("glGetIntegerv", (void *)gl_get_integer_v);
    add_custom_hook("glSampleCoverage", (void *)gl_sample_coverage);
    add_custom_hook("glBlendEquation", (void *)gl_blend_equation);
    add_custom_hook("glBlendFuncSeparate", (void *)gl_blend_func_separate);
    add_custom_hook("glBlendColor", (void *)gl_blend_color);
    add_custom_hook("glStencilMaskSeparate", (void *)gl_stencil_mask_separate);
    add_custom_hook("glCopyTexImage2D", (void *)gl_copy_tex_image_2_d);
    add_custom_hook("glGetBooleanv", (void *)gl_get_boolean_v);
    add_custom_hook("glGetShaderSource", (void *)gl_get_shader_source);
    add_custom_hook("glClearDepthf", (void *)gl_clear_depth_f);
    add_custom_hook("glBlendEquationSeparate", (void *)gl_blend_equation_separate);
    add_custom_hook("glBindFramebuffer", (void *)gl_bind_framebuffer);
    add_custom_hook("glBindRenderbuffer", (void *)gl_bind_renderbuffer);
    add_custom_hook("glCheckFramebufferStatus", (void *)gl_check_framebuffer_status);
    add_custom_hook("glDeleteFramebuffers", (void *)gl_delete_framebuffers);
    add_custom_hook("glDeleteRenderbuffers", (void *)gl_delete_renderbuffers);
    add_custom_hook("glFramebufferRenderbuffer", (void *)gl_framebuffer_renderbuffer);
    add_custom_hook("glFramebufferTexture2D", (void *)gl_framebuffer_texture_2_d);
    add_custom_hook("glGenFramebuffers", (void *)gl_gen_framebuffers);
    add_custom_hook("glGenRenderbuffers", (void *)gl_gen_renderbuffers);
    add_custom_hook("glRenderbufferStorage", (void *)gl_renderbuffer_storage);
    add_custom_hook("glGetTexParameteriv", (void *)gl_get_tex_parameter_iv);
    add_custom_hook("glIsTexture", (void *)gl_is_texture);
}

int __my_srget(FILE *astream) {
    puts("__srget");
    return EOF;
}

void missing_hook() {
    add_custom_hook("deflateInit_", deflateInit_);
    add_custom_hook("deflateInit2_", deflateInit2_);
    add_custom_hook("deflate", deflate);
    add_custom_hook("deflateEnd", deflateEnd);
    add_custom_hook("inflateInit_", inflateInit_);
    add_custom_hook("inflateInit2_", inflateInit2_);
    add_custom_hook("inflate", inflate);
    add_custom_hook("inflateEnd", inflateEnd);
    add_custom_hook("uncompress", uncompress);
    add_custom_hook("compress", compress);
    add_custom_hook("compressBound", compressBound);

    add_custom_hook("__srget", __my_srget);
}

unsigned char mcpi_api_initialized = 0;

void piapi_init() {
    void *command_server;
    size_t minecraft_command_server_offset = version_id_unknown;

    if (version_id == version_id_0_6_0) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_6_0;
    } else if (version_id == version_id_0_6_1) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_6_1;
    } else if (version_id == version_id_0_7_0) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_0;
    } else if (version_id == version_id_0_7_1) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_1;
    } else if (version_id == version_id_0_7_2) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_2;
    } else if (version_id == version_id_0_7_3) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_3;
    } else if (version_id == version_id_0_7_4) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_4;
    } else if (version_id == version_id_0_7_5) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_5;
    } else if (version_id == version_id_0_7_6) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_7_6;
    } else if (version_id == version_id_0_8_0) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_8_0;
    } else if (version_id == version_id_0_8_1) {
        minecraft_command_server_offset = MINECRAFT_COMMANDSERVER_OFFSET_0_8_1;
    }
    command_server = *(void **)((char *)ninecraft_app + minecraft_command_server_offset);
    if (command_server != NULL) {
        command_server_deconstruct(command_server);
        if (command_server) {
            free(command_server);
        }
    }
    command_server = malloc(0xaaa);
    command_server_construct(command_server, ninecraft_app);
    *(void **)((char *)ninecraft_app + minecraft_command_server_offset) = command_server;
    command_server_init(command_server, 4711);
}

/* Last resort for a version string the literal table does not know: parse the
   numbers and take the closest id on the same minor line.  Every consumer only
   compares against ids ("at least 0.13.0", "exactly 0.11.1"), so picking the
   highest patch known for that minor keeps the feature gates right. */
static int version_id_from_string(const char *verstr) {
    int a = 0, b = 0, c = 0;
    const char *p = verstr;

    if (!p) return version_id_unknown;
    if (*p == 'v') p++;
    if (sscanf(p, "%d.%d.%d", &a, &b, &c) != 3) return version_id_unknown;
    if (a != 0) return version_id_unknown;

    switch (b) {
    case 12:
        if (c >= 3) return version_id_0_12_3;
        if (c >= 2) return version_id_0_12_2;
        return version_id_0_12_1;
    case 13:
        if (c >= 2) return version_id_0_13_2;
        if (c >= 1) return version_id_0_13_1;
        return version_id_0_13_0;
    case 14:
        if (c >= 3) return version_id_0_14_3;
        if (c >= 2) return version_id_0_14_2;
        if (c >= 1) return version_id_0_14_1;
        return version_id_0_14_0;
    case 15:
        if (c >= 2) return version_id_0_15_2;
        if (c >= 1) return version_id_0_15_1;
        return version_id_0_15_0;
    case 16:
        return version_id_0_16_0;
    default:
        return version_id_unknown;
    }
}

static bool detect_version() {
    bool found = true;
    static android_string_t in;
    void (*get_game_version_string)(android_string_t *, android_string_t *);
    void (*get_game_version_string_2)(android_string_t *);

    if (!handle) {
        return false;
    }

    android_string_cstr(&in, "v%d.%d.%d alpha");

    get_game_version_string = (void (*)(android_string_t *, android_string_t *))android_dlsym(handle, "_ZN6Common20getGameVersionStringERKSs");
    get_game_version_string_2 = (void (*)(android_string_t *))android_dlsym(handle, "_ZN6Common20getGameVersionStringEv");
    
    if (get_game_version_string != NULL) {
        bool is_j = android_dlsym(handle, "Java_com_mojang_minecraftpe_MainActivity_nativeOnCreate") != NULL;
        static android_string_t game_version;
        char *verstr;

#if defined(__i386__) || defined(_M_IX86)
        sysv_call_func(get_game_version_string, &game_version, 1, &in);
#else
        get_game_version_string(&game_version, &in);
#endif

        verstr = android_string_to_str(&game_version);

        printf("Ninecraft is running mcpe %.6s%s\n", verstr, is_j ? "j" : "");

        if (strncmp(verstr, "v0.2.1", 6) == 0) {
            if (is_j) {
                version_id = version_id_0_2_1_j;
            } else {
                version_id = version_id_0_2_1;
            }
        } else if (strncmp(verstr, "v0.2.2", 6) == 0) {
            version_id = version_id_0_2_2;
        } else if (strncmp(verstr, "v0.3.0", 6) == 0) {
            if (is_j) {
                version_id = version_id_0_3_0_j;
            } else {
                version_id = version_id_0_3_0;
            }
        } else if (strncmp(verstr, "v0.3.2", 6) == 0) {
            if (is_j) {
                version_id = version_id_0_3_2_j;
            } else {
                version_id = version_id_0_3_2;
            }
        } else if (strncmp(verstr, "v0.3.3", 6) == 0) {
            if (is_j) {
                version_id = version_id_0_3_3_j;
            } else {
                version_id = version_id_0_3_3;
            }
        } else if (strncmp(verstr, "v0.4.0", 6) == 0) {
            if (is_j) {
                version_id = version_id_0_4_0_j;
            } else {
                version_id = version_id_0_4_0;
            }
        } else if (strncmp(verstr, "v0.5.0", 6) == 0) {
            if (is_j) {
                version_id = version_id_0_5_0_j;
            } else {
                version_id = version_id_0_5_0;
            }
        } else if (strncmp(verstr, "v0.6.0", 6) == 0) {
            version_id = version_id_0_6_0;
        } else if (strncmp(verstr, "v0.6.1", 6) == 0) {
            version_id = version_id_0_6_1;
        } else if (strncmp(verstr, "v0.7.0", 6) == 0) {
            version_id = version_id_0_7_0;
        } else if (strncmp(verstr, "v0.7.1", 6) == 0) {
            version_id = version_id_0_7_1;
        } else if (strncmp(verstr, "v0.7.2", 6) == 0) {
            version_id = version_id_0_7_2;
        } else if (strncmp(verstr, "v0.7.3", 6) == 0) {
            version_id = version_id_0_7_3;
        } else if (strncmp(verstr, "v0.7.4", 6) == 0) {
            version_id = version_id_0_7_4;
        } else if (strncmp(verstr, "v0.7.5", 6) == 0) {
            version_id = version_id_0_7_5;
        } else if (strncmp(verstr, "v0.7.6", 6) == 0) {
            version_id = version_id_0_7_6;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.13.0", 6) == 0) {
            version_id = version_id_0_13_0;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.13.1", 6) == 0) {
            version_id = version_id_0_13_1;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.13.2", 6) == 0) {
            version_id = version_id_0_13_2;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.0", 6) == 0) {
            version_id = version_id_0_14_0;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.1", 6) == 0) {
            version_id = version_id_0_14_1;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.2", 6) == 0) {
            version_id = version_id_0_14_2;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.3", 6) == 0) {
            version_id = version_id_0_14_3;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.15.0", 6) == 0) {
            version_id = version_id_0_15_0;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.15.1", 6) == 0) {
            version_id = version_id_0_15_1;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.15.2", 6) == 0) {
            version_id = version_id_0_15_2;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.16.0", 6) == 0) {
            version_id = version_id_0_16_0;
        } else if ((version_id = version_id_from_string(verstr)) == version_id_unknown) {
            /* 未知版本：不拒绝，交由动态适配层，由 adapter 表自动回退偏移 */
            printf("Ninecraft: version not in static table, falling back to dynamic adapter\n");
        }
        /* 无论已知与否，统一注册到动态适配层 */
        g_adapter_version = adapter_parse_version(verstr, is_j);
    } else if (get_game_version_string_2 != NULL) {
        static android_string_t game_version;
        char *verstr;

#if defined(__i386__) || defined(_M_IX86)
        sysv_call_func(get_game_version_string_2, &game_version, 0);
#else
        get_game_version_string_2(&game_version);
#endif

        verstr = android_string_to_str(&game_version);

        printf("Ninecraft is running mcpe %s\n", verstr);

        if (strcmp(verstr, "v0.8.0 alpha") == 0) {
            version_id = version_id_0_8_0;
        } else if (strcmp(verstr, "v0.8.1 alpha") == 0) {
            version_id = version_id_0_8_1;
        } else if (strcmp(verstr, "v0.9.0 alpha") == 0) {
            version_id = version_id_0_9_0;
        } else if (strcmp(verstr, "v0.9.1 alpha") == 0) {
            version_id = version_id_0_9_1;
        } else if (strcmp(verstr, "v0.9.2 alpha") == 0) {
            version_id = version_id_0_9_2;
        } else if (strcmp(verstr, "v0.9.3 alpha") == 0) {
            version_id = version_id_0_9_3;
        } else if (strcmp(verstr, "v0.9.4 alpha") == 0) {
            version_id = version_id_0_9_4;
        } else if (strcmp(verstr, "v0.9.5 alpha") == 0) {
            version_id = version_id_0_9_5;
        } else if (strcmp(verstr, "v0.10.0 alpha") == 0) {
            version_id = version_id_0_10_0;
        } else if (strcmp(verstr, "v0.10.1 alpha") == 0) {
            version_id = version_id_0_10_1;
        } else if (strcmp(verstr, "v0.10.2 alpha") == 0) {
            version_id = version_id_0_10_2;
        } else if (strcmp(verstr, "v0.10.3 alpha") == 0) {
            version_id = version_id_0_10_3;
        } else if (strcmp(verstr, "v0.10.4 alpha") == 0) {
            version_id = version_id_0_10_4;
        } else if (strcmp(verstr, "v0.10.5 alpha") == 0) {
            version_id = version_id_0_10_5;
        } else if (strcmp(verstr, "v0.11.0 alpha") == 0) {
            version_id = version_id_0_11_0;
        } else if (strcmp(verstr, "v0.11.1 alpha") == 0) {
            version_id = version_id_0_11_1;
        } else if (strcmp(verstr, "v0.12.1 alpha") == 0) {
            version_id = version_id_0_12_1;
        } else if (strcmp(verstr, "v0.12.2 alpha") == 0) {
            version_id = version_id_0_12_2;
        } else if (strcmp(verstr, "v0.12.3 alpha") == 0) {
            version_id = version_id_0_12_3;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.0", 6) == 0) {
            version_id = version_id_0_14_0;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.1", 6) == 0) {
            version_id = version_id_0_14_1;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.2", 6) == 0) {
            version_id = version_id_0_14_2;
        } else if (strncmp(verstr + (verstr[0] == 'v' ? 1 : 0), "0.14.3", 6) == 0) {
            version_id = version_id_0_14_3;
        } else if ((version_id = version_id_from_string(verstr)) == version_id_unknown) {
            printf("Ninecraft: version not in static table, falling back to dynamic adapter\n");
        }
        /* 0.8.0+ 无 "j" 特化版，统一注册到动态适配层 */
        g_adapter_version = adapter_parse_version(verstr, false);
    } else {
        android_Dl_info info;

        android_dladdr(android_dlsym(handle, "_ZN12NinecraftAppC2Ev"), &info);

        if (strncmp((char *)info.dli_fbase + 0x15d3a8, "v0.2.0", 6) == 0) { // v0.2.0
            version_id = version_id_0_2_0;
        } else if (strncmp((char *)info.dli_fbase + 0x15a480, "v0.2.0", 6) == 0) { // v0.2.0-demo
            version_id = version_id_0_2_0;
        } else if (strncmp((char *)info.dli_fbase + 0x1574f8, "v0.2.0", 6) == 0) { // v0.2.0j
            version_id = version_id_0_2_0_j;
        } else if (strncmp((char *)info.dli_fbase + 0x1545d8, "v0.2.0", 6) == 0) { // v0.2.0j-demo
            version_id = version_id_0_2_0_j;
        } else if (strncmp((char *)info.dli_fbase + 0xfca6c, "v0.1.3", 6) == 0) { // v0.1.3-2
            version_id = version_id_0_1_3;
        } else if (strncmp((char *)info.dli_fbase + 0xfca2c, "v0.1.3", 6) == 0) { // v0.1.3-1
            version_id = version_id_0_1_3;
        } else if (strncmp((char *)info.dli_fbase + 0xfae24, "v0.1.3", 6) == 0) { // v0.1.3-2-demo
            version_id = version_id_0_1_3;
        } else if (strncmp((char *)info.dli_fbase + 0xfade4, "v0.1.3", 6) == 0) { // v0.1.3-1-demo
            version_id = version_id_0_1_3;
        } else if (strncmp((char *)info.dli_fbase + 0x19d910, "v0.1.3", 6) == 0) { // v0.1.3j
            version_id = version_id_0_1_3_j;
        } else if (strncmp((char *)info.dli_fbase + 0x19a320, "v0.1.3", 6) == 0) { // v0.1.3j-demo
            version_id = version_id_0_1_3_j;
        } else if (strncmp((char *)info.dli_fbase + 0xf799c, "v0.1.2", 6) == 0) { // v0.1.2
            version_id = version_id_0_1_2;
        } else if (strncmp((char *)info.dli_fbase + 0xf5dc8, "v0.1.2", 6) == 0) { // v0.1.2-demo
            version_id = version_id_0_1_2;
        } else if (strncmp((char *)info.dli_fbase + 0x1966c0, "v0.1.2", 6) == 0) { // v0.1.2j
            version_id = version_id_0_1_2_j;
        } else if (strncmp((char *)info.dli_fbase + 0x193128, "v0.1.2", 6) == 0) { // v0.1.2j-demo
            version_id = version_id_0_1_2_j;
        } else if (strncmp((char *)info.dli_fbase + 0xf6d30, "v0.1.1", 6) == 0) { // v0.1.1
            version_id = version_id_0_1_1;
        } else if (strncmp((char *)info.dli_fbase + 0xf5154, "v0.1.1", 6) == 0) { // v0.1.1-demo
            version_id = version_id_0_1_1;
        } else if (strncmp((char *)info.dli_fbase + 0x19557c, "v0.1.1", 6) == 0) { // v0.1.1j
            version_id = version_id_0_1_1_j;
        } else if (strncmp((char *)info.dli_fbase + 0x191ce4, "v0.1.1", 6) == 0) { // v0.1.1j-demo
            version_id = version_id_0_1_1_j;
        } else if (strncmp((char *)info.dli_fbase + 0x119c64, "v0.1.0", 6) == 0) { // v0.1.0-touch
            version_id = version_id_0_1_0_touch;
        } else if (strncmp((char *)info.dli_fbase + 0x131480, "v0.1.0", 6) == 0) { // v0.1.0
            version_id = version_id_0_1_0;
        } else if (strncmp((char *)info.dli_fbase + 0x12f938, "v0.1.0", 6) == 0) { // v0.1.0-demo-canada
            version_id = version_id_0_1_0;
        } else if (strncmp((char *)info.dli_fbase + 0x12f968, "v0.1.0", 6) == 0) { // v0.1.0-demo
            version_id = version_id_0_1_0;
        } else {
            puts("Unsupported Version!");
            found = false;
        }
    }

    /* 第三路径（0.1.x-0.2.0，无版本串符号）：按 version_id 补填适配对象，
     * 使 adapter 偏移表对所有已识别版本一致可用 */
    if (found) {
        switch (version_id) {
        case version_id_0_1_0:
            g_adapter_version = adapter_parse_version("v0.1.0", false); break;
        case version_id_0_1_0_touch:
            g_adapter_version = adapter_parse_version_variant("v0.1.0", 2); break;
        case version_id_0_1_1:
            g_adapter_version = adapter_parse_version("v0.1.1", false); break;
        case version_id_0_1_1_j:
            g_adapter_version = adapter_parse_version("v0.1.1", true); break;
        case version_id_0_1_2:
            g_adapter_version = adapter_parse_version("v0.1.2", false); break;
        case version_id_0_1_2_j:
            g_adapter_version = adapter_parse_version("v0.1.2", true); break;
        case version_id_0_1_3:
            g_adapter_version = adapter_parse_version("v0.1.3", false); break;
        case version_id_0_1_3_j:
            g_adapter_version = adapter_parse_version("v0.1.3", true); break;
        case version_id_0_2_0:
            g_adapter_version = adapter_parse_version("v0.2.0", false); break;
        case version_id_0_2_0_j:
            g_adapter_version = adapter_parse_version("v0.2.0", true); break;
        default:
            break;
        }
    }

    android_string_destroy(&in);

    return found;
}


#ifdef _WIN32
/* --- main-thread sampler: prints where the game is stuck when a frame takes
   far too long. Every sample is one "spin:" line with eip and stack returns
   expressed as offsets into libminecraftpe.so. --------------------------- */
#include <windows.h>
static unsigned int g_watch_base;
static unsigned int g_watch_barrier;
static DWORD g_watch_tid;

static DWORD WINAPI ninecraft_watchdog(LPVOID unused) {
    int i;
    (void)unused;
    Sleep(6000);
    for (i = 0; i < 6; ++i) {
        HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                               THREAD_QUERY_INFORMATION, FALSE, g_watch_tid);
        if (!th) { printf("spin: no thread\n"); fflush(stdout); continue; }
        SuspendThread(th);
        {
            CONTEXT ctx;
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(th, &ctx)) {
                unsigned int *sp = (unsigned int *)ctx.Esp;
                int k, printed = 0;
                printf("spin: eip=+0x%x esp=%08x stack:",
                       (unsigned)(ctx.Eip - g_watch_base), ctx.Esp);
                for (k = 0; k < 400 && printed < 24; ++k) {
                    unsigned int v;
                    if (IsBadReadPtr(sp + k, sizeof(unsigned int))) break;
                    v = sp[k];
                    if (v >= g_watch_base && v < g_watch_base + 0xC00000) {
                        printf(" +0x%x", (unsigned)(v - g_watch_base));
                        ++printed;
                    }
                }
                printf("\n");
                fflush(stdout);
            }
        }
        ResumeThread(th);
        CloseHandle(th);
        Sleep(4000);
    }
    return 0;
}

/* Flat EIP histogram of the main thread.  Sampling the render thread every few
   milliseconds answers "where does the frame time go" without touching any other
   thread, and printing the top buckets turns the answer into a list of module
   offsets.  Enabled only with NINE_SAMPLEP. */
/* Stall probe.  The engine freezes the frame thread for ~100 ms on a fixed
   two second beat; a fixed-time sampler almost never lands inside one.  This
   thread instead watches a frame counter and only opens the thread once the
   counter has stopped, so every sample is taken during a real stall.  The
   frozen EIP is resolved to module+offset so the answer is a function name,
   not an address. Enabled only with NINE_HITCHDBG. */

static void stall_probe_mod(unsigned int addr) {
    MEMORY_BASIC_INFORMATION mbi;
    char path[260];
    if (!VirtualQuery((void *)addr, &mbi, sizeof(mbi))) {
        printf(" +0x%x", addr);
        return;
    }
    if (!GetModuleFileNameA((HMODULE)mbi.AllocationBase, path, 260)) {
        printf(" +0x%x", addr - (unsigned)mbi.AllocationBase);
        return;
    }
    {
        const char *nm = path, *p;
        for (p = path; *p; ++p) if (*p == '\\' || *p == '/') nm = p + 1;
        printf(" %s+0x%x", nm, addr - (unsigned)mbi.AllocationBase);
    }
}

static DWORD WINAPI stall_probe(LPVOID unused) {
    long last = 0;
    int stuck = 0, samples = 0;
    (void)unused;
    Sleep(70000);            /* outlast loading */
    for (;;) {
        long cur = g_frame_seq;
        if (cur == last) {
            if (!stuck++) {
                HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                       THREAD_QUERY_INFORMATION, FALSE, g_watch_tid);
                if (th && samples < 24) {
                    CONTEXT ctx;
                    unsigned int eip = 0, sf[16];
                    int sn = 0, k;
                    ctx.ContextFlags = CONTEXT_CONTROL;
                    SuspendThread(th);
                    if (GetThreadContext(th, &ctx)) {
                        unsigned int *sp = (unsigned int *)ctx.Esp;
                        eip = (unsigned)ctx.Eip;
                        /* Copy raw words out while the thread is frozen, but do
                           no printing here: the frozen thread may hold the stdio
                           or heap lock. */
                        for (k = 0; k < 256 && sn < 12; ++k) {
                            if (IsBadReadPtr(sp + k, sizeof(unsigned int))) break;
                            if (sp[k] > 0x10000) sf[sn++] = sp[k];
                        }
                    }
                    ResumeThread(th);
                    CloseHandle(th);
                    if (eip) {
                        printf("stall: frame=%ld eip", cur);
                        stall_probe_mod(eip);
                        printf(" stack:");
                        for (k = 0; k < sn; ++k) stall_probe_mod(sf[k]);
                        printf("\n");
                        fflush(stdout);
                        ++samples;
                    }
                } else if (th) {
                    CloseHandle(th);
                }
            }
        } else {
            last = cur;
            stuck = 0;
        }
        Sleep(40);
    }
    return 0;
}

static DWORD WINAPI eip_hist(LPVOID unused) {
    enum { CAP = 128 };
    static unsigned int key[CAP], cnt[CAP];
    int n = 0, i, k, total = 0;
    HANDLE th;
    (void)unused;
    /* Wait out loading: the interesting samples are in the world, and opening a
       thread handle once keeps the sampler from spending its time in OpenThread. */
    Sleep(70000);
    th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                    THREAD_QUERY_INFORMATION, FALSE, g_watch_tid);
    printf("eiphist: begin th=%p\n", (void *)th);
    fflush(stdout);
    if (!th) { printf("sample: OpenThread failed %lu\n", (unsigned long)GetLastError()); fflush(stdout); return 0; }
    for (k = 0; k < 4000; ++k) {
        CONTEXT ctx;
        unsigned int eip;
        if (SuspendThread(th) == (DWORD)-1) { Sleep(1); continue; }
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (!GetThreadContext(th, &ctx)) { ResumeThread(th); Sleep(1); continue; }
        ResumeThread(th);
        eip = (unsigned)ctx.Eip;
        ++total;
        for (i = 0; i < n; ++i) if (key[i] == eip) { ++cnt[i]; break; }
        if (i == n && n < CAP) { key[n] = eip; cnt[n] = 1; ++n; }
        Sleep(3);
    }
    CloseHandle(th);
    printf("eiphist: samples=%d\n", total);
    for (k = 0; k < 12 && k < n; ++k) {
        int best = -1;
        for (i = 0; i < n; ++i)
            if (cnt[i] && (best < 0 || cnt[i] > cnt[best])) best = i;
        if (best < 0) break;
        printf("eiphist: eip=%08x rel=+0x%x n=%u\n", key[best],
               (unsigned)(key[best] - g_watch_base), cnt[best]);
        cnt[best] = 0;
    }
    fflush(stdout);
    return 0;
}

static void ninecraft_start_watchdog(unsigned int base) {
    g_watch_base = base;
    g_watch_tid = GetCurrentThreadId();
    CreateThread(NULL, 0, ninecraft_watchdog, NULL, 0, NULL);
    /* The watchdog above samples on a fixed schedule and is done after 40 s.
       A hitch is not on a schedule, so this one watches the frame counter and
       only looks at the main thread once it has stopped advancing - that lands
       the sample inside the stall instead of next to it. */
    if (getenv("NINE_HITCHDBG")) {
        printf("hitchdbg: probe on base=%08x tid=%u\n", g_watch_base,
               (unsigned)g_watch_tid);
        fflush(stdout);
        CreateThread(NULL, 0, stall_probe, NULL, 0, NULL);
    }
}
#endif

/* Sampled straight after the .so is loaded and before app_init() runs, because
   the engine rewrites options.txt with its defaults during initialisation. */

static const char *touchscreen_option_path(void);
static int read_bool_option(const char *key, int def_value);

/* Value of ctrl_usetouchscreen in the options file the settings screen writes
   (0/1), or -1 when the key is missing.  Mirrors AppPlatform_linux$isTouchscreen
   from the original ninecraft, which read the same option. */
static int read_touchscreen_option(void) {
    return read_bool_option("ctrl_usetouchscreen", -1);
}

/* Same key, but only the literal words 0.11 and earlier understand count as a
   value.  Earlier builds of this port wrote a bare 0/1 there, and such a file
   must not silently pin every version to desktop mode. */
static int read_touchscreen_word(void) {
    FILE *fp = fopen(touchscreen_option_path(), "rb");
    char line[256];
    int hit = -1;
    if (!fp) return -1;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "ctrl_usetouchscreen:", 20) == 0) {
            const char *v = line + 20;
            while (*v == ' ' || *v == '\t') ++v;
            if (strncmp(v, "true", 4) == 0) hit = 1;
            else if (strncmp(v, "false", 5) == 0) hit = 0;
            break;
        }
    }
    fclose(fp);
    return hit;
}

/* The one touch-vs-desktop switch every build shares.  It lives in options.txt
   as ctrl_usetouchscreen (the key 0.11 and earlier read on their own), the host
   seeds the engine from it at start-up, and F9 flips it at any time. */
static int g_touch_opt = 1;
static void apply_touch_option(void);
static void toggle_touch_option(void) {
    g_touch_opt = g_touch_opt ? 0 : 1;
    write_touchscreen_option(g_touch_opt);
    apply_touch_option();
}

/* Called from the engine's own "Play with touch" row when the player taps it
   (Options::setUseTouchScreen is detoured to this). */
void ninecraft_host_touch_option(int value) {
    if ((value ? 1 : 0) == g_touch_opt) return;
    printf("touch: options row -> %d\n", value);
    fflush(stdout);
    g_touch_opt = value ? 1 : 0;
    write_touchscreen_option(g_touch_opt);
    apply_touch_option();
}

/* Push g_touch_opt into the running build: the host's own gate always, and the
   engine's side wherever that build has one.  0.11 and earlier ask
   AppPlatform::isTouchscreen() every time they draw, which reads
   platform_options - the very table their own options screen edits - so the
   live value has to go in there too, exactly as that build would have done. */
static void apply_touch_option(void) {
    g_touch_seed = g_touch_opt ? 1 : 0;
    if (version_id <= version_id_0_11_1) {
        extern ninecraft_options_t platform_options;
        extern void ninecraft_set_option(ninecraft_options_t *options, char *name, char *value, bool override);
        ninecraft_set_option(&platform_options, "ctrl_usetouchscreen",
                             g_touch_opt ? (char *)"true" : (char *)"false", true);
    } else if (version_id == version_id_0_14_3) {
        extern int ninecraft_set_touch_option(void *, int);
        if (ninecraft_app) ninecraft_set_touch_option(ninecraft_app, g_touch_opt);
    } else if (version_id >= version_id_0_12_1) {
        /* 0.11 and earlier only ever switched the way the game is controlled:
           the pointer/keyboard drives the player, the menus stay the pocket
           menus.  The 0.12 - 0.16 builds cannot do more than that either -
           their resource packs ship a single screen family, and telling them the
           host is a desktop sends them looking for the one that is not there
           (0.13.2 faults inside Screen::_init).  So the engine always keeps
           answering "touch", and the host input path is what the option
           changes. */
        extern void nc_set_touch_pref(int);
        nc_set_touch_pref(1);
        {
            /* Keep the settings screen's own row showing what the game is
               actually doing: it displays Options::getUseTouchScreen(). */
            extern void nc_ctrl_touch_from_host(int);
            nc_ctrl_touch_from_host(g_touch_opt);
        }
    }
    printf("touch: ctrl_usetouchscreen = %d\n", g_touch_opt);
    fflush(stdout);
}

/* Generic boolean reader for the same options file.  Used for switches the
   Android UI has no widget for (vsync, desktop UI) so they can still be set by
   hand in options.txt. */
static int read_bool_option(const char *key, int def_value) {
    FILE *fp = fopen(touchscreen_option_path(), "rb");
    char line[256];
    int found = -1;
    unsigned int klen = (unsigned int)strlen(key);
    if (!fp) return def_value;
    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, key, klen) == 0 && line[klen] == ':') {
            const char *v = line + klen + 1;
            while (*v == ' ' || *v == '\t') ++v;
            if (*v == '1' || *v == 't' || *v == 'T') found = 1;
            else if (*v == '0' || *v == 'f' || *v == 'F') found = 0;
            break;
        }
    }
    fclose(fp);
    return found < 0 ? def_value : found;
}

/* One resolver for every options.txt read and write.  The engine keeps its own
   copy under storage/minecraftpe and that is the one it reloads; a file next to
   the exe is what the oldest builds used.  The toggles written here went to the
   second while the engine only ever looked at the first, so they "did not
   save". */
static const char *touchscreen_option_path(void) {
    static char path[1024];
    static int resolved;
    if (!resolved) {
        const char *base = SDL_GetBasePath();
        resolved = 1;
        path[0] = 0;
        if (base) {
            FILE *fp;
            snprintf(path, sizeof(path), "%sstorage/minecraftpe/options.txt", base);
            fp = fopen(path, "rb");
            if (fp) fclose(fp);
            else {
                snprintf(path, sizeof(path), "%soptions.txt", base);
                fp = fopen(path, "rb");
                if (fp) fclose(fp);
                else snprintf(path, sizeof(path), "%sstorage/minecraftpe/options.txt", base);
            }
        }
        if (!path[0]) snprintf(path, sizeof(path), "options.txt");
        printf("opts: file %s\n", path);
        fflush(stdout);
    }
    return path;
}

/* Persist one "key:value" line, copying every other line through verbatim so
   hand edits survive.  The file is rewritten in place through a temp copy
   because the engine holds no handle on it outside its own save. */
static void set_option_line(const char *key, const char *value) {
    const char *src = touchscreen_option_path();
    char tmp[1100], line[512];
    unsigned int klen = (unsigned int)strlen(key);
    FILE *in = fopen(src, "rb");
    FILE *out;
    int wrote = 0;
    if (!in) return;
    snprintf(tmp, sizeof(tmp), "%s.tmp", src);
    out = fopen(tmp, "wb");
    if (!out) { fclose(in); return; }
    while (fgets(line, sizeof(line), in)) {
        if (strncmp(line, key, klen) == 0 && line[klen] == ':') {
            /* Only the first occurrence survives; older runs appended a second
               copy and both were then kept, so the engine saw a stale value. */
            if (!wrote) {
                fprintf(out, "%s:%s\n", key, value);
                wrote = 1;
            }
        } else {
            fputs(line, out);
        }
    }
    if (!wrote) fprintf(out, "%s:%s\n", key, value);
    fclose(in);
    fclose(out);
    remove(src);
    rename(tmp, src);
    printf("opts: %s -> %s\n", key, value);
    fflush(stdout);
}

/* Persist the switch for the versions that no longer write the option card
   themselves (0.12+).  0.11 and earlier store it as the literal "true"/"false"
   that their own options parser compares against, so the file keeps that form
   for every build. */
static void write_touchscreen_option(int value) {
    set_option_line("ctrl_usetouchscreen", value ? "true" : "false");
}

/* Opening a world for the first time in a session stalls while the chunk
   database is read off disk; leaving and coming back is instant because by then
   the pages are in RAM.  Walk the storage tree on a background thread at start
   so that read happens while the splash screen is still up. */
static DWORD WINAPI warm_world_thread(LPVOID param) {
    char dir[MAX_PATH];
    char buf[65536];
    int level;
    (void)param;
    for (level = 0; level < 64; level++) {
        WIN32_FIND_DATAA fd;
        HANDLE h;
        snprintf(dir, sizeof(dir), "%s%.0s", "storage\\minecraftWorlds", "");
        if (level) break;
        h = FindFirstFileA("storage\\minecraftWorlds\\*", &fd);
        if (h == INVALID_HANDLE_VALUE) return 0;
        do {
            char sub[MAX_PATH];
            if (fd.cFileName[0] == '.') continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                HANDLE h2;
                WIN32_FIND_DATAA fd2;
                snprintf(sub, sizeof(sub), "storage\\minecraftWorlds\\%s\\db\\db\\*.ldb", fd.cFileName);
                h2 = FindFirstFileA(sub, &fd2);
                if (h2 != INVALID_HANDLE_VALUE) {
                    do {
                        char path[MAX_PATH];
                        FILE *fp;
                        if (fd2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                        snprintf(path, sizeof(path), "storage\\minecraftWorlds\\%s\\db\\db\\%s", fd.cFileName, fd2.cFileName);
                        fp = fopen(path, "rb");
                        if (fp) { while (fread(buf, 1, sizeof(buf), fp) > 0) { } fclose(fp); }
                    } while (FindNextFileA(h2, &fd2));
                    FindClose(h2);
                }
                snprintf(sub, sizeof(sub), "storage\\minecraftWorlds\\%s\\level.dat", fd.cFileName);
                {
                    FILE *fp = fopen(sub, "rb");
                    if (fp) { while (fread(buf, 1, sizeof(buf), fp) > 0) { } fclose(fp); }
                }
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return 0;
}

int main(int argc, char **argv) {
    /* LFH stays on.  It is worth ~35% off every blast, and the corruption that
       once looked like LFH packing live data too tightly turned out to be our
       own gate stub half-overwriting a `call` (see install_gate), which crashed
       with or without it.  NINE_NOLFH restores the plain heap for A/B. */
    if (getenv("NINE_NOLFH")) {
        ULONG compat = 0;
        HeapSetInformation(GetProcessHeap(), HeapCompatibilityInformation, &compat, sizeof(compat));
    }
    if (getenv("NINE_HEAPCHECK")) g_heapcheck = 1;
    /* Windows grows thread stacks lazily; the engine's leveldb code jumps over
       the guard page with its 128 KB zlib frame.  Commit our stack up front. */
    { extern void ninecraft_commit_stack(void); ninecraft_commit_stack(); }
    /* Keep the console: it carries the startup log, and the flash the player
       sees at launch is not this window (see the start-screen notes). */
    /* Buffered stdout.  Unbuffered kept the last line on disk after a fault, but
       it also meant one console write per character, and startup prints a few
       thousand lines - the window spent the first minutes typing them out.
       A 64 KB buffer flushes in blocks; the crash handler flushes on its way
       out, so a fault still leaves the tail behind. */
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    { HANDLE wt = CreateThread(NULL, 0, warm_world_thread, NULL, 0, NULL); if (wt) CloseHandle(wt); }
    /* Register the fatal-path hooks before any library is relocated, so the
       bindings inside libgnustl/libfmod also point at our probes. */
    ninecraft_crt_setup_hooks();
    ninecraft_exit_setup_hooks();
    ninecraft_log_setup_hooks();
    ninecraft_crash_handler_install();
    struct soinfo *so_liblog, *so_libgles, *so_libgles2, *so_libegl;
    struct soinfo *so_libandroid, *so_libopensles, *so_libz;
    char *storage_path, *mods_path, *ovc_path, *icon_path, *global_overrides_path;
    static struct stat st = {0};
    int icon_width, icon_height;
    SDL_GLContext gl_context;
    size_t ninecraft_app_size, minecraft_isgrabbed_offset;
    bool running = true;
    SDL_Event event;
    char *minecraft_options;
    void *icon_pixels;

    parse_game_parameters(argc, argv);

    storage_path = (char *)malloc(1024);
    if (!storage_path) {
        puts("out of memory");
        return 1;
    }
    storage_path[0] = '\0';
    strncat(storage_path, game_parameters.home_path, 1023);
    strncat(storage_path, "/storage/", 1023);

    mods_path = (char *)malloc(1024);
    if (!mods_path) {
        puts("out of memory");
        free(storage_path);
        return 1;
    }
    mods_path[0] = '\0';
    strncat(mods_path, game_parameters.home_path, 1023);
    strncat(mods_path, "/mods/", 1023);

    global_overrides_path = (char *)malloc(1024);
    if (!global_overrides_path) {
        puts("out of memory");
        free(storage_path);
        free(mods_path);
        return 1;
    }
    global_overrides_path[0] = '\0';
    strncat(global_overrides_path, game_parameters.home_path, 1023);
    strncat(global_overrides_path, "/global_overrides/", 1023);

    ovc_path = (char *)malloc(1024);
    if (!ovc_path) {
        puts("out of memory");
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        return 1;
    }
    ovc_path[0] = '\0';
    strncat(ovc_path, game_parameters.home_path, 1023);
    strncat(ovc_path, "/options.txt", 1023);

    icon_path = (char *)malloc(1024);
    if (!icon_path) {
        puts("out of memory");
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        free(ovc_path);
        return 1;
    }
    icon_path[0] = '\0';
    strncat(icon_path, game_parameters.game_path, 1023);
    strncat(icon_path, "/res/drawable/iconx.png", 1023);

    if (stat(game_parameters.home_path, &st) == -1) {
        mkdir(game_parameters.home_path, 0700);
    }

    if (stat(storage_path, &st) == -1) {
        mkdir(storage_path, 0700);
    }

    if (stat(mods_path, &st) == -1) {
        mkdir(mods_path, 0700);
    }

    if (stat(global_overrides_path, &st) == -1) {
        mkdir(global_overrides_path, 0700);
    }

    ninecraft_read_options_file(&platform_options, ovc_path);
    ninecraft_set_default_options(&platform_options, ovc_path);

    android_linker_init();

#ifdef _WIN32
    /* 1 ms scheduler tick so the frame pacer can actually land on 16.67 ms. */
    timeBeginPeriod(1);
    /* The render thread waits on worker events every couple of seconds; at
       normal priority those wake-ups queue behind everything else the desktop is
       doing and the wait stretches to ~100 ms.  Above-normal keeps the frame
       thread ahead of background work without starving anything. */
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
#endif
    /* A click on a window that has not received a mouse-enter yet used to be
       swallowed as "focus click": the first tap after start-up or after a screen
       change did nothing and the second one worked.  Letting the click through
       to an unfocused window fixes it at the source. */
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    /* SDL keeps the system IME window hidden unless asked: the input method is
       switched on and composes, but no candidate window ever appears, which is
       exactly "there is no Chinese input box". */
    SDL_SetHint(SDL_HINT_IME_SHOW_UI, "1");
    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        printf("SDL_Init Error: %s\n", SDL_GetError());
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        free(ovc_path);
        free(icon_path);
        return 1;
    }

    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 2);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_COMPATIBILITY);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 8);

    _window = SDL_CreateWindow(
        "Ninecraft",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        720, 480,
        SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN | SDL_WINDOW_RESIZABLE
    );
    if (!_window) {
        printf("SDL_CreateWindow Error: %s\n", SDL_GetError());
        SDL_Quit();
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        free(ovc_path);
        free(icon_path);
        return 1;
    }

    ninecraft_subclass_window();

    icon_pixels = (void *)stbi_load(icon_path, &icon_width, &icon_height, NULL, STBI_rgb_alpha);
    if (icon_pixels) {
        SDL_Surface *icon = SDL_CreateRGBSurfaceFrom(
            icon_pixels, icon_width, icon_height, 32, icon_width * 4,
#if SDL_BYTEORDER == SDL_BIG_ENDIAN
            0xff000000, 0x00ff0000, 0x0000ff00, 0x000000ff
#else
            0x000000ff, 0x0000ff00, 0x00ff0000, 0xff000000
#endif
        );
        SDL_SetWindowIcon(_window, icon);
        SDL_FreeSurface(icon);
        stbi_image_free(icon_pixels);
    }

    gl_context = SDL_GL_CreateContext(_window);
    ninecraft_subclass_window();
    /* Text input on, so the platform IME is attached: a Chinese IME needs its
       candidate window, and SDL only brings one up once text input is started.
       Characters still arrive through SDL_TEXTINPUT, which the chat box already
       reads. */
    SDL_StartTextInput();
    if (!gl_context) {
        printf("SDL_GL_CreateContext Error: %s\n", SDL_GetError());
        SDL_DestroyWindow(_window);
        SDL_Quit();
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        free(ovc_path);
        free(icon_path);
        return 1;
    }

    gladLoadGL((GLADloadfunc)SDL_GL_GetProcAddress);

    /* One line, once: which GL implementation is actually doing the work.
       Everything about world-side frame time depends on the answer (hardware
       driver vs. a software rasteriser), so it is worth one printf. */
    printf("gl: renderer=%s version=%s\n",
           (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));
    fflush(stdout);

    if (!getenv("NINE_NO_AUDIO")) audio_engine_init();

    gles_hook();
    missing_hook();
    add_custom_hook("__android_log_print", (void *)__android_log_print);
    stub_symbols(android_symbols, (void *)android_stub);
    stub_symbols(egl_symbols, (void *)egl_stub);
    ninecraft_egl_swap_window = ninecraft_swap_window_callback;
    ninecraft_egl_window_size = ninecraft_window_size_callback;
    ninecraft_egl_setup_hooks();
    ninecraft_crt_setup_hooks();
    ninecraft_exit_setup_hooks();
    ninecraft_cxx_setup_hooks();
    ninecraft_trace_hooks(handle);
    ninecraft_log_setup_hooks();
    {
        extern void ninecraft_asset_setup_hooks(void);
        ninecraft_asset_setup_hooks();
    }
    {
        /* Older builds fault inside the library's static initialisers, i.e.
           before the loader returns and the real base is known; have the
           reporter ready for that window too. */
        extern void ninecraft_fault_veh_install(void);
        ninecraft_fault_veh_install();
    }
    {
        extern void ninecraft_install_fmod_shim(void);
        ninecraft_install_fmod_shim();
    }
    ninecraft_crash_handler_install();
    {
        extern void ninecraft_pure_virtual_trap(void);
    add_custom_hook("__cxa_pure_virtual", (void *)ninecraft_pure_virtual_trap);
    }

    add_custom_hook("SL_IID_VOLUME", &sles_iid_volume);
    add_custom_hook("SL_IID_ENGINE", &sles_iid_engine);
    add_custom_hook("SL_IID_BUFFERQUEUE", &sles_iid_bufferqueue);
    add_custom_hook("SL_IID_PLAY", &sles_iid_play);
    add_custom_hook("slCreateEngine", sles_create_engine);

    so_liblog = android_library_create("liblog.so");
    so_libgles = android_library_create("libGLESv1_CM.so");
    so_libgles2 = android_library_create("libGLESv2.so");
    so_libegl = android_library_create("libEGL.so");
    so_libandroid = android_library_create("libandroid.so");
    so_libopensles = android_library_create("libOpenSLES.so");
    so_libz = android_library_create("libz.so");

    handle = load_library("libminecraftpe.so");

    if (!handle) {
        puts("libminecraftpe.so not loaded");
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        free(ovc_path);
        free(icon_path);
        return 1;
    }
    
    android_alloc_setup_hooks(handle);
    {
        /* 0.16 carries its own GLAD table inside the .so and leaves it empty on
           this host, so the first glGetString call jumps to 0. */
        extern void ninecraft_bind_glad(void *handle);
        ninecraft_bind_glad(handle);
    }

    if (!detect_version()) {
        free(storage_path);
        free(mods_path);
        free(global_overrides_path);
        free(ovc_path);
        free(icon_path);
        return 1;
    }

    if (version_id >= version_id_0_13_0) {
        extern void gnustl_strings_init(void);
        gnustl_strings_init();
    }

    /* Record where the library actually landed so a fault can be reported as an
       offset inside it, for every version (the old probe base was 0.14.3-only). */
    {
        extern unsigned int g_so_load_base;
        extern void ninecraft_fault_veh_install(void);
        void *anchor = android_dlsym(handle, "_ZN4I18n13loadLanguagesEv");
        if (anchor) {
            android_Dl_info info;
            android_dladdr(anchor, &info);
            g_so_load_base = (unsigned int)(uintptr_t)info.dli_fbase;
            printf("probe: so base = %08x\n", g_so_load_base);
            ninecraft_fault_veh_install();
            nc_start_sampler();
        }
        if (getenv("NINE_SYMPROBE")) {
            static const char *probe_syms[] = {
                "_ZN15MinecraftClientC2EiPPc",
                "_ZN15MinecraftClient4initEv",
                "_ZN3App4initER10AppContext",
                "_ZN9Minecraft6updateEv",
                "_ZN11AppPlatform10mSingletonE",
                "_ZTV19AppPlatform_android",
                NULL
            };
            for (int i = 0; probe_syms[i]; i++) {
                void *p = android_dlsym(handle, probe_syms[i]);
                printf("symprobe %-40s = %p (%s)\n", probe_syms[i], p,
                       p ? "ok" : android_dlerror());
            }
            fflush(stdout);
        }
    }

    {
        extern void ninecraft_patch_gs_canary(void);
        ninecraft_patch_gs_canary();
    }

    printf("stage: multitouch_setup_hooks\n");
    multitouch_setup_hooks(handle);
    printf("stage: keyboard_setup_hooks\n");
    keyboard_setup_hooks(handle);
    printf("stage: minecraft_setup_hooks\n");
    minecraft_setup_hooks(handle);
    {
        extern void ninecraft_generic_hooks(void *handle);
        ninecraft_generic_hooks(handle);
    }
    printf("stage: inject_mods\n");
    inject_mods(handle, version_id);
    if (getenv("NINE_SYMPROBE")) printf("probe: ctor after mods = %p\n", (void *)minecraft_client_construct);
    printf("stage: mod_loader_load_all\n");
    mod_loader_load_all(handle, version_id);
    if (getenv("NINE_SYMPROBE")) printf("probe: ctor after loader = %p\n", (void *)minecraft_client_construct);
    printf("stage: hooks done\n");

    controller_states = (unsigned char *)android_dlsym(handle, "_ZN10Controller15isTouchedValuesE");
    controller_x_stick = (float *)android_dlsym(handle, "_ZN10Controller12stickValuesXE");
    controller_y_stick = (float *)android_dlsym(handle, "_ZN10Controller12stickValuesYE");

    if (version_id >= version_id_0_9_0 && version_id <= version_id_0_9_5) {
        printf("nine construct %p\n", ninecraft_app_construct_2);
    } else if (version_id >= version_id_0_10_0) {
        printf("nine construct %p\n", minecraft_client_construct);
    } else {
        printf("nine construct %p\n", ninecraft_app_construct);
    }

    /* 0.13+ MinecraftClient layout was never measured: the size variable used
       to stay uninitialised, so the client object was allocated with a garbage
       length and its constructor/init() ran off the end of the buffer.  Over-
       allocating is harmless here, so give every 0.13+ build a fixed 0x400
       byte object (measured max write offset in the 0.14.3 ctor is +0x1f0). */
    if (version_id >= version_id_0_13_0) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_13_PLUS;
    }

    if (version_id == version_id_0_1_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_0;
    } else if (version_id == version_id_0_1_0_touch) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_0_TOUCH;
    } else if (version_id == version_id_0_1_1) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_1;
    } else if (version_id == version_id_0_1_1_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_1_J;
    } else if (version_id == version_id_0_1_2) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_2;
    } else if (version_id == version_id_0_1_2_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_2_J;
    } else if (version_id == version_id_0_1_3) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_3;
    } else if (version_id == version_id_0_1_3_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_1_3_J;
    } else if (version_id == version_id_0_2_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_2_0;
    } else if (version_id == version_id_0_2_0_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_2_0_J;
    } else if (version_id == version_id_0_2_1) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_2_1;
    } else if (version_id == version_id_0_2_1_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_2_1_J;
    } else if (version_id == version_id_0_2_2) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_2_2;
    } else if (version_id == version_id_0_3_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_3_0;
    } else if (version_id == version_id_0_3_0_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_3_0_J;
    } else if (version_id == version_id_0_3_2) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_3_2;
    } else if (version_id == version_id_0_3_2_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_3_2_J;
    } else if (version_id == version_id_0_3_3) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_3_3;
    } else if (version_id == version_id_0_3_3_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_3_3_J;
    } else if (version_id == version_id_0_4_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_4_0;
    } else if (version_id == version_id_0_4_0_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_4_0_J;
    } else if (version_id == version_id_0_5_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_5_0;
    } else if (version_id == version_id_0_5_0_j) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_5_0_J;
    } else if (version_id == version_id_0_6_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_6_0;
    } else if (version_id == version_id_0_6_1) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_6_1;
    } else if (version_id == version_id_0_7_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_0;
    } else if (version_id == version_id_0_7_1) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_1;
    } else if (version_id == version_id_0_7_2) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_2;
    } else if (version_id == version_id_0_7_3) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_3;
    } else if (version_id == version_id_0_7_4) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_4;
    } else if (version_id == version_id_0_7_5) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_5;
    } else if (version_id == version_id_0_7_6) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_7_6;
    } else if (version_id == version_id_0_8_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_8_0;
    } else if (version_id == version_id_0_8_1) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_8_1;
    } else if (version_id == version_id_0_9_0) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_9_0;
    } else if (version_id == version_id_0_9_1) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_9_1;
    } else if (version_id == version_id_0_9_2) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_9_2;
    } else if (version_id == version_id_0_9_3) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_9_3;
    } else if (version_id == version_id_0_9_4) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_9_4;
    } else if (version_id == version_id_0_9_5) {
        ninecraft_app_size = NINECRAFTAPP_SIZE_0_9_5;
    } else if (version_id == version_id_0_10_0) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_10_0;
    } else if (version_id == version_id_0_10_1) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_10_1;
    } else if (version_id == version_id_0_10_2) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_10_2;
    } else if (version_id == version_id_0_10_3) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_10_3;
    } else if (version_id == version_id_0_10_4) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_10_4;
    } else if (version_id == version_id_0_10_5) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_10_5;
    } else if (version_id == version_id_0_11_0) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_11_0;
    } else if (version_id == version_id_0_12_3) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_12_3;
    } else if (version_id == version_id_0_12_2) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_12_2;
    } else if (version_id == version_id_0_12_1) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_12_1;
    } else if (version_id == version_id_0_11_1) {
        ninecraft_app_size = MINECRAFTCLIENT_SIZE_0_11_1;
    }
    /* 0.13+ reaches the platform through AppPlatform::getInstance() while the
       client constructor runs, so the platform has to exist first. */
    app_platform_0_9_0_t *early_plat = NULL;
    if (version_id >= version_id_0_12_1) {
        early_plat = (app_platform_0_9_0_t *)calloc(1, sizeof(app_platform_0_9_0_t));
        app_platform_construct(early_plat);
        ninecraft_platform_modern_install(handle, early_plat);
    }

    /* Zero the whole object: several versions' init() probe nullable members
       (MinecraftClient::mOptions, screen, ...) before the constructor chain has
       filled them in, and dereferencing uninitialised malloc memory sends them
       straight into the heap. */
    ninecraft_app = calloc(1, ninecraft_app_size);
    if (version_id >= version_id_0_9_0 && version_id <= version_id_0_9_5) {
        ninecraft_app_construct_2(ninecraft_app, 0, NULL);
    } else if (version_id >= version_id_0_10_0) {
        minecraft_client_construct(ninecraft_app, 0, NULL);
    } else {
        ninecraft_app_construct(ninecraft_app);
    }

    /* gdb hook: store the .so base for debugger sessions before we trap. The
       base is found from the ELF header instead of a per-version symbol
       offset, so the same helper works for every build. */
    if (getenv("NINE_DBGBRK") && minecraft_client_construct) {
        uintptr_t p = (uintptr_t)minecraft_client_construct & ~(uintptr_t)0xFFF;
        int guard;
        for (guard = 0; guard < 0x4000; ++guard, p -= 0x1000) {
            if (*(volatile uint32_t *)p == 0x464c457fu) { g_dbg_so_base = p; break; }
        }
        printf("dbg base=%p\n", (void *)g_dbg_so_base);
        fflush(stdout);
        __asm__ volatile("int3");
    }

    if (getenv("NINE_CLDBG")) {
        unsigned w[24]; size_t k;
        memcpy(w, ninecraft_app, sizeof(w));
        printf("client after ctor:");
        for (k = 0; k < 24; ++k) printf(" %08x", w[k]);
        printf("\n");
        fflush(stdout);
    }

    if (version_id >= version_id_0_12_1 && early_plat) {
        /* The base App constructor may reset the platform singleton; put our
           vtable and singleton back before anything else touches it. */
        ninecraft_platform_modern_install(handle, early_plat);
        puts("stage: platform re-installed after client ctor");
    }

    if (version_id <= version_id_0_10_5) {
        uintptr_t int_off = get_ninecraftapp_internal_storage_offset(version_id);
        uintptr_t ext_off = get_ninecraftapp_external_storage_offset(version_id);

        if (int_off) {
            android_string_equ((android_string_t *)((char *)ninecraft_app + int_off), storage_path);
        }
        if (ext_off) {
            android_string_equ((android_string_t *)((char *)ninecraft_app + ext_off), storage_path);
        }
    }

    mod_loader_execute_on_minecraft_construct(ninecraft_app, version_id);

    if (version_id >= version_id_0_9_0) {
        app_platform_0_9_0_t *plat = malloc(sizeof(app_platform_0_9_0_t));
        app_context_0_9_0_t *context = (app_context_0_9_0_t *)malloc(sizeof(app_context_0_9_0_t));

        context->egl_context = NULL;
        context->egl_display = NULL;
        context->egl_surface = NULL;
        context->u0 = NULL;
        context->platform = NULL;
        context->do_render = false;

        app_platform_construct(plat);
        if (version_id >= version_id_0_12_1 && early_plat) {
            /* app_platform_construct() points AppPlatform::mSingleton at this
               fresh object and resets its vtable to the pure base table.  For
               0.13+ we keep the single platform created earlier and re-apply
               the Linux vtable, otherwise MinecraftClient::init() would call
               pure virtuals through the base vtable. */
            free(plat);
            plat = early_plat;
            ninecraft_platform_modern_install(handle, plat);
            puts("stage: modern platform applied on 0.9+ path");
        } else if (version_id >= version_id_0_9_0 && version_id <= version_id_0_9_5) {
            memcpy(&platform_vtable_0_9_0, plat->vtable, sizeof(app_platform_vtable_0_9_0_t));
            plat->vtable = (void **)&platform_vtable_0_9_0;
            platform_vtable_0_9_0.getImagePath = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getImagePath);
            platform_vtable_0_9_0.loadPNG = (void *)AppPlatform_linux$loadPNG_0_9_0;
            platform_vtable_0_9_0.loadTGA = (void *)AppPlatform_linux$loadTGA_0_9_0;
            platform_vtable_0_9_0.getDateString = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString);
            platform_vtable_0_9_0.readAssetFile = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile_0_9_0);
            platform_vtable_0_9_0.getScreenHeight = (void *)AppPlatform_linux$getScreenHeight;
            platform_vtable_0_9_0.getScreenWidth = (void *)AppPlatform_linux$getScreenWidth;
            platform_vtable_0_9_0.showKeyboard = (void *)AppPlatform_linux$showKeyboard;
            platform_vtable_0_9_0.hideKeyboard = (void *)AppPlatform_linux$hideKeyboard;
            platform_vtable_0_9_0.getBroadcastAddresses = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getBroadcastAddresses);
            platform_vtable_0_9_0.getAvailableMemory = (void *)AppPlatform_linux$getAvailableMemory;
            platform_vtable_0_9_0.getPlatformStringVar = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar);
            platform_vtable_0_9_0.getLoginInformation = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation);
            platform_vtable_0_9_0.setLoginInformation = (void *)AppPlatform_linux$setLoginInformation;
            platform_vtable_0_9_0.supportsTouchscreen = (void *)AppPlatform_linux$supportsTouchscreen;
            platform_vtable_0_9_0.isNetworkEnabled = (void *)AppPlatform_linux$isNetworkEnabled;
            platform_vtable_0_9_0.getPixelsPerMillimeter = (void *)AppPlatform_linux$getPixelsPerMillimeter;
        } else if (version_id >= version_id_0_10_0 && version_id <= version_id_0_10_5) {
            memcpy(&platform_vtable_0_10_0, plat->vtable, sizeof(app_platform_vtable_0_10_0_t));
            plat->vtable = (void **)&platform_vtable_0_10_0;
            platform_vtable_0_10_0.getImagePath = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getImagePath);
            platform_vtable_0_10_0.loadPNG = (void *)AppPlatform_linux$loadPNG_0_9_0;
            platform_vtable_0_10_0.loadTGA = (void *)AppPlatform_linux$loadTGA_0_9_0;
            platform_vtable_0_10_0.getDateString = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString);
            platform_vtable_0_10_0.readAssetFile = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile_0_9_0);
            platform_vtable_0_10_0.getScreenHeight = (void *)AppPlatform_linux$getScreenHeight;
            platform_vtable_0_10_0.getScreenWidth = (void *)AppPlatform_linux$getScreenWidth;
            platform_vtable_0_10_0.showKeyboard = (void *)AppPlatform_linux$showKeyboard;
            platform_vtable_0_10_0.hideKeyboard = (void *)AppPlatform_linux$hideKeyboard;
            platform_vtable_0_10_0.getBroadcastAddresses = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getBroadcastAddresses);
            platform_vtable_0_10_0.getAvailableMemory = (void *)AppPlatform_linux$getAvailableMemory;
            platform_vtable_0_10_0.getPlatformStringVar = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar);
            platform_vtable_0_10_0.getLoginInformation = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation);
            platform_vtable_0_10_0.setLoginInformation = (void *)AppPlatform_linux$setLoginInformation;
            platform_vtable_0_10_0.supportsTouchscreen = (void *)AppPlatform_linux$supportsTouchscreen;
            platform_vtable_0_10_0.isNetworkEnabled = (void *)AppPlatform_linux$isNetworkEnabled;
            platform_vtable_0_10_0.getPixelsPerMillimeter = (void *)AppPlatform_linux$getPixelsPerMillimeter;
            platform_vtable_0_10_0.swapBuffers = (void *)AppPlatform_linux$swapBuffers;
        } else if (version_id >= version_id_0_11_0 && version_id <= version_id_0_11_1) {
            memcpy(&platform_vtable_0_11_0, plat->vtable, sizeof(app_platform_vtable_0_11_0_t));
            plat->vtable = (void **)&platform_vtable_0_11_0;
            platform_vtable_0_11_0.getImagePath = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getImagePath);
            platform_vtable_0_11_0.loadPNG = (void *)AppPlatform_linux$loadPNG_0_9_0;
            platform_vtable_0_11_0.loadTGA = (void *)AppPlatform_linux$loadTGA_0_9_0;
            platform_vtable_0_11_0.getDateString = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDateString);
            platform_vtable_0_11_0.readAssetFile = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$readAssetFile_0_9_0);
            platform_vtable_0_11_0.getScreenHeight = (void *)AppPlatform_linux$getScreenHeight;
            platform_vtable_0_11_0.getScreenWidth = (void *)AppPlatform_linux$getScreenWidth;
            platform_vtable_0_11_0.showKeyboard = (void *)AppPlatform_linux$showKeyboard;
            platform_vtable_0_11_0.hideKeyboard = (void *)AppPlatform_linux$hideKeyboard;
            platform_vtable_0_11_0.getBroadcastAddresses = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getBroadcastAddresses);
            platform_vtable_0_11_0.getAvailableMemory = (void *)AppPlatform_linux$getAvailableMemory;
            platform_vtable_0_11_0.getPlatformStringVar = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getPlatformStringVar);
            platform_vtable_0_11_0.getLoginInformation = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getLoginInformation);
            platform_vtable_0_11_0.setLoginInformation = (void *)AppPlatform_linux$setLoginInformation;
            platform_vtable_0_11_0.supportsTouchscreen = (void *)AppPlatform_linux$supportsTouchscreen;
            platform_vtable_0_11_0.isNetworkEnabled = (void *)AppPlatform_linux$isNetworkEnabled;
            platform_vtable_0_11_0.getPixelsPerMillimeter = (void *)AppPlatform_linux$getPixelsPerMillimeter;
            platform_vtable_0_11_0.swapBuffers = (void *)AppPlatform_linux$swapBuffers;
            platform_vtable_0_11_0.getSystemRegion = (void *)AppPlatform_linux$getSystemRegion;
            platform_vtable_0_11_0.getGraphicsVendor = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getGraphicsVendor);
            platform_vtable_0_11_0.getGraphicsRenderer = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getGraphicsRenderer);
            platform_vtable_0_11_0.getGraphicsVersion = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getGraphicsVersion);
            platform_vtable_0_11_0.getGraphicsExtensions = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getGraphicsExtensions);
            platform_vtable_0_11_0.getExternalStoragePath = (void *)AppPlatform_linux$getExternalStoragePath;
            platform_vtable_0_11_0.getInternalStoragePath = (void *)AppPlatform_linux$getInternalStoragePath;
            platform_vtable_0_11_0.getApplicationId = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getApplicationId);
            platform_vtable_0_11_0.getDeviceId = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$getDeviceId);
            platform_vtable_0_11_0.createUUID = (void *)GET_SYSV_WRAPPER(AppPlatform_linux$createUUID);
            platform_vtable_0_11_0.isFirstSnoopLaunch = (void *)AppPlatform_linux$isFirstSnoopLaunch;
            platform_vtable_0_11_0.hasHardwareInformationChanged = (void *)AppPlatform_linux$hasHardwareInformationChanged;
            platform_vtable_0_11_0.isTablet = (void *)AppPlatform_linux$isTablet;
            platform_vtable_0_11_0.pickImage = (void *)AppPlatform_linux$pickImage;

            DETOUR(android_dlsym(handle, "_ZN26HTTPRequestInternalAndroidC2ER11HTTPRequest"), ninecraft_http_construct, 1);
            DETOUR(android_dlsym(handle, "_ZN26HTTPRequestInternalAndroid4sendEv"), ninecraft_http_send, 1);
            DETOUR(android_dlsym(handle, "_ZN26HTTPRequestInternalAndroid5abortEv"), ninecraft_http_abort, 1);
            DETOUR(android_dlsym(handle, "_ZN12AndroidStore21createGooglePlayStoreERKSsR13StoreListener"), GET_SYSV_WRAPPER(ninecraft_store_create), 1);
        }
        context->platform = plat;
#ifdef _WIN32
        /* The 0.14.3 layout is fixed and validated; the probes only make sense
           for that exact library build. */
        if (getenv("NINE_DIAG")) {
            ninecraft_install_diag_veh();
        }
        {
            /* One touch-vs-desktop switch for every build, read once here so the
               engine sees it before it builds its UI.  0.11 and earlier default
               to the desktop layout (that is what their own options file says),
               the pocket builds default to their touch UI; a value already in
               options.txt always wins. */
            int f = read_touchscreen_word();
            if (f < 0) f = (version_id <= version_id_0_11_1) ? 0 : 1;
            if (getenv("NINE_DESKTOPMODE")) f = 0;
            g_touch_opt = f;
            g_touch_seed = f;
            write_touchscreen_option(f);
            printf("touch: ctrl_usetouchscreen from file = %d (%s)\n", f, f ? "touch" : "desktop");
            fflush(stdout);
        }
        if (version_id == version_id_0_14_3) {
            /* The engine rewrites options.txt with its own defaults while it
               initialises, so the file has to be sampled before app_init runs
               or the host always reads back "0" and the touch switch looks
               like it reads and writes nothing. */
            g_touch_seed = read_touchscreen_option();
            printf("probe: ctrl_usetouchscreen from file = %d\n", g_touch_seed);
            fflush(stdout);
            ninecraft_probe_patch_all(handle);
        }
#endif
        {
            void **vt = *(void ***)ninecraft_app;
            void *anchor = android_dlsym(handle, "_ZN4I18n13loadLanguagesEv");
            { extern void nc_patch_unaligned_sse(void *); nc_patch_unaligned_sse(anchor); }
            uintptr_t modbase = (uintptr_t)anchor - 0x590670u;
            g_so_base = (version_id == version_id_0_14_3) ? modbase : 0;
            g_dbg_so_base = modbase;   /* every version, for debugger sessions */
            { extern void nc_install_json_guard(void *); nc_install_json_guard(handle); }
            /* 0.12 - 0.13.2 decide touch-vs-desktop inside three getters rather
               than through the Options object; tell compat_extra to take them
               over, and hand it the value the player set in options.txt. */
            g_nc_version_legacy_touch = (version_id >= version_id_0_12_1 && version_id < version_id_0_14_3) ? 1 : 0;
            if (g_nc_version_legacy_touch) {
                extern void nc_set_touch_pref(int);
                nc_set_touch_pref(g_touch_opt);
                printf("probe: legacy touch preference = %d\n", g_touch_opt);
                fflush(stdout);
            }
            if (g_so_base) install_prof_kill();
            install_net_pump();
            install_frame_counters();
            if (g_so_base) install_rx_probe();   /* packet visibility, no stack games */
            if (g_so_base) install_onnew_probe();
            if (g_so_base) install_rakpeer_startup_probe();
            /* legacy probe soup removed: those stubs corrupted the receive path */
    if (g_so_base) {    /* who really receives RakNet's connection callbacks? */
        unsigned int *vt = (unsigned int *)(g_so_base + 0xa77d38u);
        printf("net: cbtab %08x %08x %08x %08x\n", vt[0], vt[1], vt[2], vt[3]);
        fflush(stdout);
    }
    if (g_so_base && getenv("NINE_NOPING")) {   /* experiment: keep pingHost from
        owning the socket so connect() starts the peer itself */
        hook_jmp32(0x538380u, (void *)ping_skip);
        printf("net: pingHost disabled\n");
        fflush(stdout);
    }
            if (g_so_base) install_peer_send_probe();
            install_chunk_queue_patch();
            install_light_queue_only();
            install_rebuild_budget();
            install_discard_nowait();
            printf("app=%p vptr=%p vptr_off=0x%x slot23=%p slot23_off=0x%x expZTV=0x%x\n",
                   ninecraft_app, (void *)vt,
                   (unsigned)((uintptr_t)vt - modbase),
                   vt ? vt[23] : NULL,
                   vt ? (unsigned)((uintptr_t)vt[23] - modbase) : 0,
                   (unsigned)(0xa08ca8u));
            if (vt) {
                printf("  vtslots: 22=%08x 23=%08x 24=%08x 25=%08x 26=%08x 27=%08x\n",
                       vt[22], vt[23], vt[24], vt[25], vt[26], vt[27]);
                fflush(stdout);
            }
        }
        puts("stage: calling app_init");
        /* Align probe: report the ESP the engine's entry point actually sees.
           The engine keeps 16-byte aligned locals, so a 4-off entry makes every
           frame below it wrong (odd EBP -> movdqa faults deep inside). */
        g_app_init_ptr = (void *)app_init;
        call_with_custom_stack((void *)nc_app_init_entry, NULL, 1024 * 1024, 2, ninecraft_app, context);
    } else {
        AppPlatform_linux$AppPlatform_linux(&platform, handle, version_id);
        printf("%p\n", &platform);

        *(void **)((char *)ninecraft_app + 0x08) = NULL;      // egl_display
        *(void **)((char *)ninecraft_app + 0x0c) = NULL;      // egl_content
        *(void **)((char *)ninecraft_app + 0x10) = NULL;      // egl_surface
        *(void **)((char *)ninecraft_app + 0x14) = &platform; // app_platform

        if (version_id >= version_id_0_1_0_touch) {
            *(uint8_t *)((char *)ninecraft_app + 0x18) = 0; // do_render
        }

#ifdef _WIN32
        call_with_custom_stack(ninecraft_app_init, NULL, 1024 * 1024, 1, ninecraft_app);
#else
        ninecraft_app_init(ninecraft_app);
#endif

        if (version_id >= version_id_0_1_0_touch) {
            *(uint8_t *)((char *)ninecraft_app + 4) = 1; // is_inited
        }
    }

    puts("stage: app_init returned");

    /* Bind the two engine queries the input router needs (is a level loaded,
       is a menu up) by symbol, and hand over the client object every version
       updates.  Without this the host only ever knew the answers for 0.14.3. */
    {
        extern void ninecraft_bind_core(void *handle, int ver);
        extern void ninecraft_set_client(void *client);
        ninecraft_bind_core(handle, version_id);
        ninecraft_set_client(ninecraft_app);
        /* 0.12 has no readable grabbed flag, and the 0.11 one it used to be
           asked for made the host grab the pointer for ever: no cursor at all.
           0.12 keeps the cursor visible and never grabs. */
        if (version_id >= version_id_0_12_1 && version_id < version_id_0_13_0)
            SDL_ShowCursor(SDL_ENABLE);
    }

    if (version_id >= version_id_0_13_0 &&
        !(version_id >= version_id_0_16_0 && !getenv("NINE_I18NBLK"))) {
        /* The engine never selects a current Localization on this platform
           (I18n::mCurrentLocalization stays NULL), so every lookup falls back
           to the raw translation key.  Pick the loaded language explicitly. */
        {
            void *(*p_get_langs)(void) = (void *(*)(void))
                android_dlsym(handle, "_ZN4I18n19getSupportedLocalesEv");
            void (*p_choose)(const void *) = (void (*)(const void *))
                android_dlsym(handle, "_ZN4I18n14chooseLanguageERK12Localization");
            void *(*p_current)(void) = (void *(*)(void))
                android_dlsym(handle, "_ZN4I18n18getCurrentLanguageEv");
            if (p_current) {
                if (version_id >= version_id_0_16_0) {
                    /* 0.16 returns through a hidden slot and pops it (`ret $4`);
                       the call is made through the ESP-preserving helper because
                       the same engine build leaves the stack four bytes off on
                       one of the neighbouring i18n paths, and that drift would
                       otherwise survive into this frame. */
                    void *loc = NULL;
                    printf("i18n: p_current=%p p_choose=%p p_get_langs=%p\n",
                           (void *)p_current, (void *)p_choose, (void *)p_get_langs);
                    fflush(stdout);
                    nc_call1_espfix((void *)p_current, &loc);
                    printf("i18n: current before=%p\n", loc);
                } else {
                    printf("i18n: current before=%p\n", p_current());
                }
            }
            if (p_get_langs && p_choose) {
                uintptr_t vec = (uintptr_t)p_get_langs();
                printf("i18n: locales=%p\n", (void *)vec);
                if (vec) {
                    uintptr_t b = *(uintptr_t *)vec, e = *(uintptr_t *)(vec + 4);
                    int n = (int)((e - b) / 4), i, chosen = -1;
                    printf("i18n: locales count=%d\n", n);
                    /* Honour game_language from options.txt instead of always
                       taking the first loaded localization (which is en_US). */
                    char want[16] = {0};
                    {
                        FILE *fp = fopen(touchscreen_option_path(), "rb");
                        char line[256];
                        if (fp) {
                            while (fgets(line, sizeof(line), fp)) {
                                if (strncmp(line, "game_language:", 14) == 0) {
                                    size_t len = strcspn(line + 14, "\r\n \t");
                                    if (len > 0 && len < sizeof(want)) {
                                        memcpy(want, line + 14, len);
                                        want[len] = '\0';
                                    }
                                    break;
                                }
                            }
                            fclose(fp);
                        }
                        if (want[0]) printf("i18n: want language %s\n", want);
                    }
                    for (i = 0; i < n; i++) {
                        uintptr_t o = ((uintptr_t *)b)[i];
                        unsigned int mc;
                        const char *code = NULL;
                        if (!o) continue;
                        mc = *(unsigned int *)(o + 0x20);
                        code = *(const char *const *)(o + 8);
                        printf("i18n: [%d] obj=%p entries=%u code=%s\n", i, (void *)o, mc,
                               (code && (uintptr_t)code > 0x10000) ? code : "?");
                        if (want[0] && code && strncmp(code, want, strlen(want)) == 0) {
                            chosen = i;
                            break;
                        }
                        if (chosen < 0 && mc > 0) chosen = i;
                    }
                    if (chosen >= 0) {
                        if (version_id >= version_id_0_16_0) {
                            nc_call1_espfix((void *)p_choose,
                                            (void *)((uintptr_t *)b)[chosen]);
                        } else {
                            p_choose((const void *)((uintptr_t *)b)[chosen]);
                        }
                        printf("i18n: chooseLanguage [%d]\n", chosen);
                        /* The I18n facade is what the menus ask for their text,
                           and it has no Localization object to hand us, so the
                           table it should read has to be picked here. */
                        {
                            extern void nc_lang_set_code(const char *code);
                            const char *code = *(const char *const *)(((uintptr_t *)b)[chosen] + 8);
                            if (code && (uintptr_t)code > 0x10000) nc_lang_set_code(code);
                        }
                    }
                }
            }
            if (p_current)
                printf("i18n: current after=%p\n", p_current());
            fflush(stdout);
        }
    }

    if (version_id >= version_id_0_13_0) {
        /* MinecraftClient::updateGraphics() only renders while the "resumed"
           byte at +0x180 is set; onAppResumed() also initialises the render
           material context and the tessellator, both needed before the first
           frame. */
        void *fn = android_dlsym(handle, "_ZN15MinecraftClient12onAppResumedEv");
        printf("stage: onAppResumed=%p\n", fn);
        fflush(stdout);
        if (fn) {
#ifdef _WIN32
            call_with_custom_stack((void (*)())fn, NULL, 1024 * 1024, 1, ninecraft_app);
#else
            ((void (*)(void *))fn)(ninecraft_app);
#endif
            puts("stage: onAppResumed returned");
        }
        /* The GL viewport is still 0x0 after init: the client's renderer only
           sizes itself when AppPlatform reports a surface size, which the
           Android platform normally does from the sensor/display callback.
           Without it every draw call is clipped away and the window stays
           black, so push the real drawable size in explicitly. */
        {
            int dw = 0, dh = 0;
            void *fn_size = android_dlsym(handle, "_ZN15MinecraftClient16setRenderingSizeEii");
            SDL_GL_GetDrawableSize(_window, &dw, &dh);
            printf("stage: setRenderingSize=%p size=%dx%d\n", fn_size, dw, dh);
            g_ui_w = dw; g_ui_h = dh;
            if (fn_size && dw > 0 && dh > 0) {
#ifdef _WIN32
                call_with_custom_stack((void *)fn_size, NULL, 1024 * 1024, 3,
                                       ninecraft_app, dw, dh);
#else
                ((void (*)(void *, int, int))fn_size)(ninecraft_app, dw, dh);
#endif
                puts("stage: setRenderingSize returned");
            } else if (dw > 0 && dh > 0) {
                /* 0.12 - 0.13.2 name the same operation MinecraftClient::setSize
                   (int, int, float).  Without it the client keeps its 0x0
                   surface, every UI quad is clipped and the window shows nothing
                   but the clear colour.  The trailing float is the pixel scale;
                   the SysV i386 ABI passes it on the stack like an int, so it
                   goes through the same integer trampoline as a bit pattern. */
                void *fn_set = android_dlsym(handle, "_ZN15MinecraftClient7setSizeEiif");
                printf("stage: setSize=%p\n", fn_set);
                fflush(stdout);
                if (fn_set) {
#ifdef _WIN32
                    call_with_custom_stack((void *)fn_set, NULL, 1024 * 1024, 4,
                                           ninecraft_app, dw, dh, 0x3f800000 /* 1.0f */);
#else
                    ((void (*)(void *, int, int, float))fn_set)(ninecraft_app, dw, dh, 1.0f);
#endif
                    puts("stage: setSize returned");
                }
            }
            fflush(stdout);
        }
    }
    minecraft_options = minecraft_get_options(ninecraft_app, version_id);
    puts("stage: options done");

    if (version_id >= version_id_0_5_0 && version_id <= version_id_0_11_1 && minecraft_options && minecraft_options != ninecraft_app) {
        if (version_id >= version_id_0_7_0 && options_set_key) {
            options_set_key((void *)minecraft_options, MCKEY_ID_SNEAK, MCKEY_SNEAK);
        } else if (version_id >= version_id_0_5_0 && version_id <= version_id_0_6_1) {
            int options_keys_offset = 0;

            if (version_id == version_id_0_5_0) {
                options_keys_offset = OPTIONS_KEYS_OFFSET_0_5_0;
            } else if (version_id == version_id_0_5_0_j) {
                options_keys_offset = OPTIONS_KEYS_OFFSET_0_5_0_J;
            } else if (version_id == version_id_0_6_0) {
                options_keys_offset = OPTIONS_KEYS_OFFSET_0_6_0;
            } else if (version_id == version_id_0_6_1) {
                options_keys_offset = OPTIONS_KEYS_OFFSET_0_6_1;
            }
            if (options_keys_offset) {
                void **options_keys = (void **)(minecraft_options + options_keys_offset);

                *(int *)((char *)options_keys[MCKEY_ID_SNEAK] + android_string_tsize()) = MCKEY_SNEAK;
            }
        }
    }

    puts("stage: mod init");
    mod_loader_execute_on_minecraft_init(ninecraft_app, version_id);
    puts("stage: mod init done");

    if (version_id >= version_id_0_13_0) {
        /* 0.13+ layouts are not in the offset tables yet; writing through a
           zero offset would corrupt the client object. */
        puts("stage: skipped size/grab setup for 0.13+");
    } else if (version_id >= version_id_0_1_0_touch) {
        set_ninecraft_size(720, 480);
    } else {
        set_ninecraft_size_0_1_0(720, 480);
    }

    if (version_id >= version_id_0_13_0) {
        minecraft_isgrabbed_offset = 0;
    } else if (version_id == version_id_0_11_1) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_11_1;
    } else if (version_id == version_id_0_11_0) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_11_0;
    } else if (version_id == version_id_0_10_5) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_10_5;
    } else if (version_id == version_id_0_10_4) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_10_4;
    } else if (version_id == version_id_0_10_3) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_10_3;
    } else if (version_id == version_id_0_10_2) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_10_2;
    } else if (version_id == version_id_0_10_1) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_10_1;
    } else if (version_id == version_id_0_10_0) {
        minecraft_isgrabbed_offset = MINECRAFTCLIENT_ISGRABBED_OFFSET_0_10_0;
    } else if (version_id == version_id_0_9_5) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_9_5;
    } else if (version_id == version_id_0_9_4) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_9_4;
    } else if (version_id == version_id_0_9_3) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_9_3;
    } else if (version_id == version_id_0_9_2) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_9_2;
    } else if (version_id == version_id_0_9_1) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_9_1;
    } else if (version_id == version_id_0_9_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_9_0;
    } else if (version_id == version_id_0_8_1) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_8_1;
    } else if (version_id == version_id_0_8_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_8_0;
    } else if (version_id == version_id_0_7_6) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_6;
    } else if (version_id == version_id_0_7_5) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_5;
    } else if (version_id == version_id_0_7_4) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_4;
    } else if (version_id == version_id_0_7_3) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_3;
    } else if (version_id == version_id_0_7_2) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_2;
    } else if (version_id == version_id_0_7_1) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_1;
    } else if (version_id == version_id_0_7_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_7_0;
    } else if (version_id == version_id_0_6_1) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_6_1;
    } else if (version_id == version_id_0_6_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_6_0;
    } else if (version_id == version_id_0_5_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_5_0;
    } else if (version_id == version_id_0_5_0_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_5_0_J;
    } else if (version_id == version_id_0_4_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_4_0;
    } else if (version_id == version_id_0_4_0_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_4_0_J;
    } else if (version_id == version_id_0_3_3) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_3_3;
    } else if (version_id == version_id_0_3_3_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_3_3_J;
    } else if (version_id == version_id_0_3_2) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_3_2;
    } else if (version_id == version_id_0_3_2_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_3_2_J;
    } else if (version_id == version_id_0_3_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_3_0;
    } else if (version_id == version_id_0_3_0_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_3_0_J;
    } else if (version_id == version_id_0_2_2) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_2_2;
    } else if (version_id == version_id_0_2_1) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_2_1;
    } else if (version_id == version_id_0_2_1_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_2_1_J;
    } else if (version_id == version_id_0_2_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_2_0;
    } else if (version_id == version_id_0_2_0_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_2_0_J;
    } else if (version_id == version_id_0_1_3) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_3;
    } else if (version_id == version_id_0_1_3_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_3_J;
    } else if (version_id == version_id_0_1_2) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_2;
    } else if (version_id == version_id_0_1_2_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_2_J;
    } else if (version_id == version_id_0_1_1) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_1;
    } else if (version_id == version_id_0_1_1_j) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_1_J;
    } else if (version_id == version_id_0_1_0_touch) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_0_TOUCH;
    } else if (version_id == version_id_0_1_0) {
        minecraft_isgrabbed_offset = MINECRAFT_ISGRABBED_OFFSET_0_1_0;
    }
    
    puts("stage: entering main loop");
    if (getenv("NINE_BP")) {
        ninecraft_install_diag_veh();
        ninecraft_diag_set_bp(0, android_dlsym(handle, "_ZN6Screen12mouseClickedEiii"));
        ninecraft_diag_set_bp(1, android_dlsym(handle, "_ZN6Screen13mouseReleasedEiii"));
    }
#ifdef _WIN32
    if (getenv("NINE_SPIN") || getenv("NINE_HITCHDBG")) {
        void *anchor = android_dlsym(handle, "_ZN4I18n13loadLanguagesEv");
        ninecraft_start_watchdog((unsigned int)((uintptr_t)anchor - 0x590670u));
    }
#endif
    {
        static int frame_no = 0;
        extern void ninecraft_apply_input_mode(void *client, int mode);
        extern int ninecraft_get_touch_option(void *client);
        extern int ninecraft_set_touch_option(void *client, int value);
        static int drawlog_printed = 0;
        unsigned int last_tick = SDL_GetTicks();
        int touch_mode_now = -1;
        while (running) {
        /* A wheel notch on a holo list becomes a synthetic finger drag, but it
           has to be played from here: feeding mouse events from inside the SDL
           wheel callback re-enters the engine mid-event and faults. */
        if (g_wheel_drag_pending) {
            int u = g_wheel_drag_pending;
            g_wheel_drag_pending = 0;
            nc_synth_drag_scroll(u > 0 ? 1 : -1);
        }
        nc_drag_step_tick();
        if (g_eip_frame_t0 > 0.0) g_prof_tail = prof_now() - g_eip_frame_t0;
        g_frame_start_ms = prof_now();
        if (version_id >= version_id_0_13_0 && version_id != version_id_0_14_3 &&
            (frame_no % 20) == 0) {
            double _t20 = prof_now();
            /* 0.13/0.15/0.16 are Pocket builds: their own UI is the touch one,
               and the engine cannot be flipped to a desktop layout from the host
               on those (the input-mode broadcast is a 0.14.3 offset call), so
               "desktop mode" there only ever meant "the host stops feeding
               touch, binds the keyboard and turns clicks into dig".  That is
               what made 0.16's on-screen controls look broken - the D-pad was
               drawn by the engine while the host treated every press as a mouse
               click.  The engine's touch UI and the host's touch gate have to
               agree, which is what ctrl_usetouchscreen now says (F9 flips it). */
            g_touch_seed = g_touch_opt ? 1 : 0;
            { extern void nc_touch_row_hijack(void *); nc_touch_row_hijack(handle);
              extern void nc_opt_strings(void); if (getenv("NINE_OPTSTR")) nc_opt_strings();
              static int once; if (!once) { once = 1; printf("row: hijack called\n"); fflush(stdout); } }
            if (version_id >= version_id_0_15_0) {
                extern int ninecraft_client_input_mode(void);
                static int last = -100;
                int m = ninecraft_client_input_mode();
                if (m >= 0 && m != last) {
                    last = m;
                    printf("input: client mode %d\n", m);
                    fflush(stdout);
                }
            }
            if (version_id >= version_id_0_12_1) {
                /* The engine's settings screen has its own "Play with touch"
                   row and it saves the answer into options.txt under
                   ctrl_usetouchscreen - the very key 0.11 and earlier read on
                   every frame.  So the row is the button on those builds too;
                   the host just has to notice the file changed and move the
                   input path with it. */
                int from_file = read_touchscreen_word();
                if (from_file >= 0 && from_file != g_touch_opt) {
                    printf("touch: options row -> %d\n", from_file);
                    fflush(stdout);
                    g_touch_opt = from_file;
                    apply_touch_option();
                }
            }
            g_prof_misc += prof_now() - _t20;
        }
        if (version_id == version_id_0_14_3 && (frame_no % 20) == 0) {
            /* One switch for every version.  0.11 and earlier keep the value in
               options.txt under ctrl_usetouchscreen and are happy with the file
               alone; 0.12+ stopped writing (and reading) it, so the host seeds
               the engine's Options object from the file at start-up and writes
               the file back whenever the player flips the switch in-game. */
            static int touch_synced = -1;
            static int touch_known = -1;
            int want_touch = ninecraft_get_touch_option(ninecraft_app);
            if (want_touch < 0) want_touch = read_touchscreen_option();
            if (touch_synced < 0) {
                int from_file = g_touch_seed >= 0 ? g_touch_seed : read_touchscreen_option();
                touch_synced = 1;
                if (from_file >= 0 && from_file != want_touch) {
                    ninecraft_set_touch_option(ninecraft_app, from_file);
                    want_touch = from_file;
                    /* app_init() rewrote the file with its own defaults, so put
                       our value back - otherwise the switch silently "forgets"
                       itself on every launch. */
                    write_touchscreen_option(from_file);
                }
                touch_known = want_touch;
            } else if (want_touch >= 0 && want_touch != touch_known) {
                printf("probe: touch option %d -> %d (file sync)\n", touch_known, want_touch);
                fflush(stdout);
                touch_known = want_touch;
                write_touchscreen_option(want_touch);
            }
            if (want_touch >= 0) {
                int mode = want_touch ? 2 : 1;
                /* The host's own gate has to follow the switch too: flipping it
                   to "play with touchscreen" in-game must unbind the keyboard and
                   the mouse at once, not only on the next launch. */
                g_touch_seed = want_touch ? 1 : 0;
                if (mode != touch_mode_now) {
                    touch_mode_now = mode;
                    ninecraft_apply_input_mode(ninecraft_app, mode);
                }
                /* Same switch drives the edition string, so flipping it changes
                   the UI family as well as the input scheme: desktop mode makes
                   the client report itself as the Windows 10 edition, touch mode
                   restores the pocket edition.  Only the edition literal is
                   touched -- forcing the screen type to 0 as well needs the
                   Win10 metadata-driven JSON screens, which this build does not
                   ship, and blacks the window out. */
                {
                    static int edition_set = -1;
                    int want_win10 = want_touch ? 0 : 1;
                    if (edition_set != want_win10 && !getenv("NINE_NO_WIN10UI")) {
                        extern void ninecraft_set_edition(int win10);
                        edition_set = want_win10;
                        ninecraft_set_edition(want_win10);
                    }
                }
            }
            /* updateInputMode() is what installs the gameplay InputMapping, and
               it only does so once the client is inside a level, so re-assert
               it periodically (cheap: it early-outs when the name is unchanged). */
            if (touch_mode_now > 0) {
                static int reapply_tick;
                if ((++reapply_tick % 6) == 0)
                    ninecraft_apply_input_mode(ninecraft_app, touch_mode_now);
            }
        }
        if (version_id >= version_id_0_13_0) {
            /* 0.13+ has no readable grabbed flag.  The 0.14.3 baseline (the
               reference build this port is tuned against) never grabbed the
               pointer here and mouse look works off the window-relative deltas,
               so nothing is done for it either - changing it would alter a
               verified behaviour.  Only 0.12 needs the host rule below. */
        } else if (version_id >= version_id_0_12_1) {
            /* 0.12 moved the "grabbed" flag; reading the 0.11 offset there
               returned junk, so the host grabbed the pointer at start-up and
               never let go - that is why 0.12 had no cursor.  It is left alone
               here: the cursor stays visible. */
        } else if (((bool *)ninecraft_app)[minecraft_isgrabbed_offset]) {
            if (!mouse_pointer_hidden) {
                grab_mouse();
            }
        } else {
            if (mouse_pointer_hidden) {
                release_mouse();
            }
        }
        if (version_id >= version_id_0_6_0 && version_id <= version_id_0_8_1) {
            if (minecraft_is_level_generated(ninecraft_app)) {
                if (!mcpi_api_initialized) {
                    puts("MCPI-API initialized");
                    piapi_init();
                    mcpi_api_initialized = 1;
                }
            } else {
                mcpi_api_initialized = 0;
            }
        }

#ifdef _WIN32
        click_pulse_tick();
        if (version_id >= version_id_0_13_0) {
            /* 0.13+ App::update is an empty stub; the real frame lives in
               MinecraftClient::update(), which also renders. */
            if (frame_no < 2) {
                void *anchor = android_dlsym(handle, "_ZN4I18n13loadLanguagesEv");
                uintptr_t modbase = (uintptr_t)anchor - 0x590670u;
                printf("dbg: client_update=%p off=0x%x minecraft=%p client_mc=%p\n",
                       (void *)minecraftclient_update,
                       (unsigned)((uintptr_t)minecraftclient_update - modbase),
                       (void *)minecraft_update,
                       ((void **)ninecraft_app)[0x60 / 4]);
                fflush(stdout);
            }
            /* MinecraftClient::getWidth()/getHeight() read the pixel size from
               +0x50/+0x54; the UI projection is built from them and turns into
               NaN when they are 0. Keep them in sync with the drawable. */
            if (g_ui_w > 0 && g_ui_h > 0) {
                static int ui_set = 0;
                if (!ui_set && frame_no > 2 && !getenv("NINE_NOUI")) {
                    /* Real resize path: stores width/height, recomputes the GUI
                       scale and forwards the virtual size to the active screen.
                       This used to pass 3.0f unconditionally, which silently
                       undid the adaptive scale set at resize time: the UI was
                       laid out at 2160x1440 and squeezed into 720x480, i.e.
                       nine times the widget pixels for every screen. */
                    apply_client_size_modern(g_ui_w, g_ui_h);
                    ui_set = 1;
                    fflush(stdout);
                }
            }
            if (!getenv("NINE_NOMC")) {
                double _u = prof_now();
                nc_call1_aligned(minecraftclient_update, ninecraft_app);
                g_prof_upd = prof_now() - _u;
            }
        } else if (version_id >= version_id_0_10_0) {
            nc_call1_aligned(minecraft_update, ninecraft_app);
        } else {
            nc_call1_aligned(ninecraft_app_update, ninecraft_app);
        }
#else
        if (version_id >= version_id_0_10_0) {
            minecraft_update(ninecraft_app);
        } else {
            ninecraft_app_update(ninecraft_app);
        }
#endif
        {
            double _m = prof_now();
            mod_loader_execute_on_minecraft_update(ninecraft_app, version_id);
            g_prof_misc = prof_now() - _m;
        }

        if (frame_no == 20) gles_nan_report = 1;
        if (frame_no == 300 && getenv("NINE_GLDUMP")) gles_dump_draw = 1;
        if (frame_no == 200 && getenv("NINE_GLDUMP")) {
            int vp[4] = {0, 0, 0, 0};
            unsigned char px[64];
            int i, nonblack = 0, maxc = 0;
            glGetIntegerv(GL_VIEWPORT, vp);
            memset(px, 0, sizeof(px));
            glReadPixels(vp[0] + vp[2] / 2 - 2, vp[1] + vp[3] / 2 - 2, 8, 8,
                         GL_RGBA, GL_UNSIGNED_BYTE, px);
            for (i = 0; i < 64; i++) {
                if (px[i] != 0) nonblack++;
                if ((int)px[i] > maxc) maxc = (int)px[i];
            }
            printf("fb: viewport=%d,%d %dx%d nonblack=%d/64 max=%d rgb=%d,%d,%d glerr=%d\n",
                   vp[0], vp[1], vp[2], vp[3], nonblack, maxc,
                   px[0], px[1], px[2], (int)glGetError());
            fflush(stdout);
        }

        if (!getenv("NINE_NO_AUDIO")) {
            double _a = prof_now();
            audio_engine_tick();
            g_prof_audio = prof_now() - _a;
        }
#ifdef _WIN32
        if (!g_main_tid) {
            g_main_tid = GetCurrentThreadId();
            start_sampler();
            { extern int gles_prof_on; extern unsigned gles_main_thread_id;
              if (getenv("NINE_PROF")) gles_prof_on = 1;
              gles_main_thread_id = (unsigned)g_main_tid; }
            if (getenv("NINE_WD")) CreateThread(NULL, 0, nw_wd_thread, NULL, 0, NULL);
            if (getenv("NINE_EIPS")) {
                g_eip_want = 1;
                CreateThread(NULL, 0, eip_thread, NULL, 0, NULL);
            }
            if (getenv("NINE_ALLEIP"))
                CreateThread(NULL, 0, alleip_thread, NULL, 0, NULL);
        }
        ++g_hb;
#endif
        {
            double _s = prof_now();
            selftest_poll();
            g_prof_self = prof_now() - _s;
        }
#ifdef _WIN32
        /* A screen draws one frame before its layout pass, so its widgets are
           still piled at the origin: that is the grey box in the top-left
           corner.  Only a screen change needs a held frame now - startup is
           covered by showing the window late, and a slow frame is no longer
           treated as a glitch, because that hold is what made the picture
           stutter whenever a list scrolled. */
        {
            static void *prev_screen = NULL;
            static int shown = 0;
            void *cur_screen = nc_current_screen();
            int switched = prev_screen && cur_screen && cur_screen != prev_screen;
            prev_screen = cur_screen;
            if (switched && !getenv("NINE_SHOWGLITCH")) {
                /* Hold the previous picture for the one frame a freshly pushed
                   screen needs to lay out.  That frame never swaps, so the
                   ordinary profiler cannot see it - and a screen whose layout
                   costs seconds is exactly the "clicking Play hangs" report.
                   Print it here, where the update cost is still known. */
                if (getenv("NINE_PROF")) {
                    double hold = prof_now() - g_frame_start_ms;
                    if (hold > 50.0) {
                        printf("prof: hold %.1fms upd=%.1f misc=%.1f\n", hold, g_prof_upd, g_prof_misc);
                        fflush(stdout);
                    }
                    /* A hold of seconds means the engine spent that long inside
                       update(); every other thread's stack then says what it was
                       waiting for. */
                    if (hold > 1000.0) { tstack_dump(); fflush(stdout); }
                }
            } else {
                double _p = prof_now();
                present_frame();
                g_prof_pres = prof_now() - _p;
                /* The first frames are drawn with the window hidden, so the
                   pre-layout garbage never reaches the screen at all. */
                if (shown < 3 && ++shown == 3 && _window) SDL_ShowWindow(_window);
            }
        }
#else
        if (!getenv("NINE_NOSWAP")) SDL_GL_SwapWindow(_window);
#endif
        double _tail0 = prof_now();
        { double _n = prof_now(); net_pump(); g_t_net += prof_now() - _n; }
        if (getenv("NINE_NETDBG")) net_state_log();
        {
            static int fps_cap = -1;
            static unsigned int deadline = 0;
            if (fps_cap < 0) {
                const char *e = getenv("NINE_FPS");
                /* vblank is the default again, because that is what every retail
                   and pre-0.11 build actually did: on Android eglSwapBuffers is
                   vsync-locked, so the phone releases always presented on the
                   panel's own cadence.  Running with swap interval 0 and pacing
                   by hand to (refresh-1) puts every frame roughly half a refresh
                   off the beam - the counter still reads 59 fps and no single
                   frame is slow, but the picture never lines up, and that is the
                   "it is not as smooth as the other client" feeling.  With
                   vblank on, the driver aligns each frame to the same interval
                   and the CPU sleeps instead of spinning, so it is also cheaper. */
                int vsync_on = getenv("NINE_NOSYNC") ? 0
                             : (getenv("NINE_VSYNC") ? 1 : read_bool_option("graphics_vsync", 1));
                SDL_GL_SetSwapInterval(vsync_on);
                fps_cap = e ? atoi(e) : 0;
                /* Only the explicit NINE_FPS path keeps the software pacer; the
                   vblank path must not pace on top of the driver or the two
                   fight and every few frames slips one interval. */
                if (fps_cap <= 0 && !vsync_on && _window) {
                    SDL_DisplayMode dm;
                    int disp = SDL_GetWindowDisplayIndex(_window);
                    if (disp >= 0 && SDL_GetCurrentDisplayMode(disp, &dm) == 0 &&
                        dm.refresh_rate >= 50 && dm.refresh_rate <= 240)
                        fps_cap = dm.refresh_rate - 1;
                    else fps_cap = 59;
                }
                printf("prof: pacing vsync=%d cap=%d\n", vsync_on, fps_cap);
                fflush(stdout);
            }
            /* Deadline pacing: aim every frame at start+interval instead of
               sleeping a flat slice after the work.  A flat SDL_Delay() adds its
               whole duration on top of the frame cost (16ms + 5ms render = 21ms
               => ~47fps with visible judder) and SDL_Delay rounds up to the next
               timer tick, which is what makes the pacing uneven. */
            if (fps_cap > 0) {
                /* Frame pacing has to be precise: SDL_Delay() only ever sleeps
                   in OS timer ticks (~15.6 ms here), so a 16 ms target turns
                   into 3.5 ms of render + 15.6 ms of sleep = 19 ms per frame,
                   i.e. 52 fps with an uneven 15/18 ms alternation that reads as
                   stutter even though the renderer finishes in a few ms.
                   Sleep in 1 ms slices and spin on the performance counter for
                   the last fraction of a millisecond. */
                double interval = 1000.0 / (double)fps_cap;
                static double dl = 0.0;
                double freq = (double)SDL_GetPerformanceFrequency();
                double nowms = freq > 0.0 ? (double)SDL_GetPerformanceCounter() * 1000.0 / freq : 0.0;
                if (dl <= 0.0) dl = nowms;
                dl += interval;
                /* A frame that already overran its budget (a wall of TNT costs
                   36 ms) must not be charged a second full interval on top: the
                   old code re-anchored only after falling two whole frames
                   behind, which turned 36 ms of work into 54 ms per frame for
                   as long as the burst lasted.  Re-anchor as soon as we are
                   late and go straight to the next frame. */
                if (nowms >= dl) {
                    dl = nowms;
                    g_prof_pace = 0.0;
                    g_prof_pace_target = interval;
                } else {
                double _pace = prof_now();
                for (;;) {
                    nowms = freq > 0.0 ? (double)SDL_GetPerformanceCounter() * 1000.0 / freq : 0.0;
                    double left = dl - nowms;
                    if (left <= 0.0) break;
                    /* Sleep() only resolves to the scheduler tick: sleeping for
                       "1 ms" here actually returns up to 15 ms later, which
                       wrecks every frame that has less than a tick of slack
                       left (a 11 ms world frame became 26 ms => 38 fps).  Use a
                       high-resolution waitable timer for the bulk of the wait
                       and spin only the last half millisecond. */
                    if (left > 0.6) pace_wait_ms(left - 0.4);
                }
                g_prof_pace = prof_now() - _pace;
                g_prof_pace_target = interval;
            }
            }
            /* Parked: with the window minimised the renderer still submits
               frames at full rate, which is the "huge background CPU usage".
               Only an iconic window is idled - an unfocused but visible one is
               still being watched, and keying this off INPUT_FOCUS meant a
               window that lost the flag (alt-tab, a modal on top, the launcher
               spawning it behind the terminal) sat at 80 ms per frame forever,
               which is exactly "it gets slower the more I play, and starting it
               again straight after closing stays slow". */
            if (SDL_GetWindowFlags(_window) & SDL_WINDOW_MINIMIZED) {
                double _z = prof_now();
                pace_wait_ms(80.0);
                g_prof_misc += prof_now() - _z;
            }
        }
        g_t_pace = prof_now() - _tail0; _tail0 = prof_now();
        ++frame_no;
        if ((frame_no & 31u) == 0) { double _sl = prof_now(); nc_sync_language(0); g_prof_misc += prof_now() - _sl; }
        if (version_id >= version_id_0_13_0 && !getenv("NINE_NOKBD2") && !g_touch_seed) {
            extern void ninecraft_send_direction_tick(void);
            ninecraft_send_direction_tick();
            if (g_view_dx != 0.0f || g_view_dy != 0.0f) {
                extern void ninecraft_feed_view(float dx, float dy);
                ninecraft_feed_view(g_view_dx, g_view_dy);
                g_view_dx = g_view_dy = 0.0f;
            }
            if (g_jump_frames > 0 && --g_jump_frames == 0) {
                g_jump_held = 0;
                ninecraft_set_jumping(0);
            }
            if (g_jump_held) {
                extern int ninecraft_set_jumping(int on);
                /* The player clears its jump state on every tick, so the jump
                   request is re-issued while the key is held - which is exactly
                   how the pre-0.11 build behaved with SPACE down. */
                nc_action("jump", 0);
            }
            /* Arrow keys steer the camera with the same path the mouse uses,
               one small step per frame so the motion is smooth. */
            if (g_look_key_x || g_look_key_y) {
                extern void ninecraft_feed_view(float dx, float dy);
                extern int ninecraft_is_showing_menu(void);
                if (!ninecraft_is_showing_menu())
                    ninecraft_feed_view((float)g_look_key_x * 2.5f,
                                        (float)g_look_key_y * 2.5f);
            }
            if (g_hud_refresh_frames > 0) {
                --g_hud_refresh_frames;
                nc_hud_refresh();
            }
            /* The highlight is a HUD draw that only re-runs when the HUD is told
               the selection moved.  Every path that changes the slot without
               going through the HUD's own button - the wheel, a number key, the
               inventory screen - leaves the box behind, and that is what "the
               box does not redraw" was.  Watching the inventory index covers
               all of them, empty slots included. */
            {
                static int last_sel = -1;
                static int probe = 0;
                /* Reading the inventory index is a virtual call into the so, so
                   it is sampled every fourth frame instead of every one - the
                   highlight can lag by 50 ms at 90 fps, which is not visible,
                   and it keeps the per-frame cost of the HUD at zero. */
                if (ninecraft_is_in_game()) {
                    if ((++probe & 3) == 0) {
                        int cs = nc_selected_slot();
                        if (cs >= 0 && cs != last_sel) {
                            last_sel = cs;
                            nc_hud_refresh();
                            g_hud_refresh_frames = 1;
                        }
                    }
                } else {
                    last_sel = -1;
                    probe = 0;
                }
            }
            nc_drag_tick();
            nc_click_tick();
            if (g_pending_chat_slash > 0 && --g_pending_chat_slash == 0) {
                char slash[2];
                slash[0] = '/';
                slash[1] = 0;
                char_callback(_window, slash);
            }
            /* The chat box is the only text field, and Windows only pops its IME
               candidate window up while a composition rectangle is registered -
               without one the input method stayed invisible even though it was
               active.  Re-arm on every chat frame and keep text input started,
               since focus changes silently turn it off. */
            if (nc_chat_active()) {
                SDL_Rect r;
                int w = g_ui_w > 0 ? g_ui_w : 720;
                int h = g_ui_h > 0 ? g_ui_h : 480;
                r.x = 4;
                r.y = h - h / 3;
                r.w = w - 8;
                r.h = 24;
                if (!SDL_IsTextInputActive()) SDL_StartTextInput();
                SDL_SetTextInputRect(&r);
#ifdef _WIN32
                /* SDL decides once, in its own IME_Init, whether this machine
                   has an input method at all: if the very first ImmGetContext
                   fails it marks the IME unavailable for good and never
                   associates a context again, so every later keystroke is dead
                   and no candidate window can appear.  The context is therefore
                   made and attached here, only while a text box is up, and the
                   composition/candidate windows are pinned over the chat line
                   so they do not land in the corner. */
                {
                    static HWND ih;
                    static HIMC ic;
                    static int placed;
                    if (!ih) {
                        SDL_SysWMinfo wi;
                        SDL_VERSION(&wi.version);
                        if (SDL_GetWindowWMInfo(_window, &wi)) {
                            ih = wi.info.win.window;
                            if (!ImmGetContext(ih)) {
                                ic = ImmCreateContext();
                                if (ic) {
                                    ImmAssociateContext(ih, ic);
                                    printf("ime: attached own context %p\n", ic);
                                    fflush(stdout);
                                }
                            }
                        }
                    }
                    if (ic && !placed) {
                        COMPOSITIONFORM cf;
                        placed = 1;
                        ImmSetOpenStatus(ic, TRUE);
                        cf.dwStyle = CFS_POINT;
                        cf.ptCurrentPos.x = w / 2;
                        cf.ptCurrentPos.y = r.y;
                        ImmSetCompositionWindow(ic, &cf);
                    }
                }
#endif
            }
        }
        /* Keep the pointer captured while actually playing so mouse motion does
           not stop at the screen edge; hand it back the moment an in-game menu
           shows up so the cursor is usable again.  Touchscreen mode leaves the
           pointer absolute - the on-screen D-pad needs real positions. */
        if (version_id >= version_id_0_13_0 && !getenv("NINE_NORELMOUSE")) {
            extern int ninecraft_is_showing_menu(void);
            static int rel_state = -1;
            int want = (ninecraft_is_in_game() && !ninecraft_is_showing_menu() && !g_touch_seed) ? 1 : 0;
            if (want != rel_state) {
                rel_state = want;
                SDL_SetRelativeMouseMode(want ? SDL_TRUE : SDL_FALSE);
                printf("view: relative mouse %s\n", want ? "on" : "off");
                fflush(stdout);
            }
        }
        if (getenv("NINE_PLYDUMP") && version_id >= version_id_0_13_0 && (frame_no % 6) == 0) {
            extern int ninecraft_player_snapshot(unsigned char *out, int maxn);
            unsigned char pb[384];
            int prc = ninecraft_player_snapshot(pb, (int)sizeof(pb));
            if (prc > 0) {
                int k;
                printf("ply:");
                for (k = 0; k < 192; k++) printf(" %02x", pb[k]);
                printf("\n");
                fflush(stdout);
            } else if (prc < 0) { printf("ply: rc=%d\n", prc); fflush(stdout); }
        }
        if (getenv("NINE_PLYDUMP") && version_id >= version_id_0_13_0 && (frame_no % 25) == 0) {
            extern int ninecraft_move_input_dump(unsigned char *out, int maxn);
            unsigned char mb[48];
            int i;
            int rc = ninecraft_move_input_dump(mb, (int)sizeof(mb));
            if (rc < 0) { printf("mvin: rc=%d\n", rc); fflush(stdout); }
            if (rc > 0) {
                printf("mvin:");
                for (i = 0; i < 40; i++) printf(" %02x", mb[i]);
                printf("\n");
                fflush(stdout);
            }
        }
        if ((frame_no % 60) == 1) {
            unsigned int now = SDL_GetTicks();
            if (!diag_off()) printf("stage: frame %d, %.1f ms/frame, glerr=%d draw=%lu tex=%lu clear=%lu fbo=%lu prog=%lu elem=%lu blit=%lu\n",
                   frame_no, (float)(now - last_tick) / 60.0f, (int)glGetError(),
                   gles_stat[0], gles_stat[1], gles_stat[4], gles_stat[3], gles_stat[2],
                   gles_stat[10], gles_stat[6]);
            if (!diag_off()) printf("spot: scissor=%d,%d %dx%d calls=%lu idx=%lu\n",
                   gles_scissor_rect[0], gles_scissor_rect[1],
                   gles_scissor_rect[2], gles_scissor_rect[3],
                   gles_scissor_calls, gles_draw_indices);
            if (!diag_off()) {
                static unsigned long pd = 0, pe = 0, pt = 0, pc = 0;
                printf("perf2: draws/frame=%.1f elems/frame=%.1f texbind/frame=%.1f clears/frame=%.1f renderer=%s\n",
                       (double)(gles_stat[0] - pd) / 60.0, (double)(gles_stat[10] - pe) / 60.0,
                       (double)(gles_stat[1] - pt) / 60.0, (double)(gles_stat[4] - pc) / 60.0,
                       (const char *)glGetString(GL_RENDERER));
                pd = gles_stat[0]; pe = gles_stat[10]; pt = gles_stat[1]; pc = gles_stat[4];
            }
            if (!diag_off()) {
                extern double gles_prof_buf_ms, gles_prof_draw_ms;
                extern unsigned long gles_prof_buf_n, gles_prof_draw_n;
                extern unsigned long gles_prof_probes, gles_prof_hits;
                extern unsigned long gles_prof_buf_other_thread;
                printf("glprof: buffer=%.2fms/%lu(off %lu) draw=%.2fms/%lu guard=%lu/%lu\n",
                       gles_prof_buf_ms, gles_prof_buf_n, gles_prof_buf_other_thread,
                       gles_prof_draw_ms, gles_prof_draw_n,
                       gles_prof_probes, gles_prof_hits);
                gles_prof_buf_ms = 0; gles_prof_buf_n = 0;
                gles_prof_draw_ms = 0; gles_prof_draw_n = 0;
                gles_prof_probes = 0; gles_prof_hits = 0;
                { extern unsigned long gles_prof_buf_other_thread; gles_prof_buf_other_thread = 0; }
            }
            /* 0.14.3-only disassembly probe: the offsets are hard-coded for that
               library build, so never touch them on other versions. */
            if (frame_no == 241 && version_id == version_id_0_14_3 && getenv("NINE_LOCDBG")) {
                uintptr_t vec = *(uintptr_t *)(g_so_base + 0xa78034u);
                if (vec) {
                    uintptr_t b = *(uintptr_t *)vec, e = *(uintptr_t *)(vec + 4);
                    int n = (int)((e - b) / 4);
                    printf("locdbg: locvector=%p count=%d\n", (void *)vec, n);
                    for (int i = 0; i < n && i < 6; i++) {
                        uintptr_t o = ((uintptr_t *)b)[i];
                        if (!o) continue;
                        printf("locdbg: [%d] obj=%p mapcount=%u\n", i, (void *)o,
                               *(unsigned int *)(o + 0x20));
                    }
                } else {
                    puts("locdbg: locvector null");
                }
                fflush(stdout);
            }
            if (frame_no == 241)
                gles_draw_log_n = 0;
            if (drawlog_printed < 1 && frame_no == 301 && getenv("NINE_GLDUMP")) {
                {
                    GLint vp[4], be = 0, de = 0, src = 0, dst = 0, cur = 0;
                    unsigned char *px = (unsigned char *)malloc(720 * 480 * 4);
                    int by, bx;
                    glGetIntegerv(0x0BA2, vp);
                    be = glIsEnabled(0x0BE2);
                    de = glIsEnabled(0x0B71);
                    glGetIntegerv(0x80CB, &src);
                    glGetIntegerv(0x80CA, &dst);
                    glGetIntegerv(0x8B8D, &cur);
                    printf("glstate: blend=%d depth=%d src=%x dst=%x prog=%d vp=%d,%d %dx%d\n",
                           be, de, (unsigned)src, (unsigned)dst, cur,
                           vp[0], vp[1], vp[2], vp[3]);
                    {
                        static const unsigned int ids[3] = { 4u, 16u, 117u };
                        int ti;
                        GLint prev = 0;
                        glGetIntegerv(0x8069, &prev);
                        for (ti = 0; ti < 3; ti++) {
                            GLint tw = 0, th = 0, ii, ok = 0, nonz = 0, mx = 0;
                            unsigned char *tb;
                            glBindTexture(0x0DE1, ids[ti]);
                            glGetTexLevelParameteriv(0x0DE1, 0, 0x1000 /*WIDTH*/, &tw);
                            glGetTexLevelParameteriv(0x0DE1, 0, 0x1001 /*HEIGHT*/, &th);
                            if (tw > 0 && th > 0 && tw <= 2048 && th <= 2048) {
                                tb = (unsigned char *)malloc((size_t)tw * th * 4);
                                if (tb) {
                                    glGetTexImage(0x0DE1, 0, 0x1908, 0x1401, tb);
                                    ok = 1;
                                    for (ii = 0; ii < tw * th; ii++) {
                                        int a = tb[ii * 4 + 3];
                                        if (a) nonz++;
                                        if (a > mx) mx = a;
                                    }
                                    free(tb);
                                }
                            }
                            printf("texprobe id=%u %dx%d ok=%d nonzero_alpha=%d maxalpha=%d\n",
                                   ids[ti], tw, th, ok, nonz, mx);
                        }
                        glBindTexture(0x0DE1, (GLuint)prev);
                    }
                    if (px) {
                        glReadPixels(0, 0, 720, 480, 0x1908, 0x1401, px);
                        for (by = 11; by >= 0; by--) {
                            printf("grid%02d:", by);
                            for (bx = 0; bx < 24; bx++) {
                                long r = 0, g = 0, b = 0;
                                int yy, xx;
                                for (yy = 0; yy < 40; yy++)
                                    for (xx = 0; xx < 30; xx++) {
                                        long o = (((long)(by * 40 + yy) * 720) + (bx * 30 + xx)) * 4;
                                        r += px[o]; g += px[o + 1]; b += px[o + 2];
                                    }
                                printf(" %02x%02x%02x", (unsigned)(r / 1200), (unsigned)(g / 1200), (unsigned)(b / 1200));
                            }
                            printf("\n");
                        }
                        free(px);
                    }
                }

                int k, lim = gles_draw_log_n < 24 ? gles_draw_log_n : 24;
                for (k = 0; k < lim; k++)
                    printf("drawlog %d: count=%d tex=%d mode=0x%x\n", k,
                           gles_draw_log[0][k], gles_draw_log[1][k],
                           (unsigned)gles_draw_log[2][k]);
                printf("drawlog total=%d\n", gles_draw_log_n);
                drawlog_printed++;
            }
            fflush(stdout);
            last_tick = now;
        }

        if (version_id >= version_id_0_13_0) { double _fp = prof_now(); feed_pending_input(); g_prof_misc += prof_now() - _fp; }
        /* Heap tripwire, off by default.  HeapValidate(NULL segment) walks
           every block in the process heap, so running it once per frame made
           the game slower the longer it stayed up - and it grows with the heap,
           which is exactly the "it gets worse every minute" symptom.  Kept
           behind NINE_HEAPCHECK for when a scribble actually needs bracketing. */
        if (version_id >= version_id_0_13_0 && g_heapcheck) {
            static long last_ok_frame = -1;
            static int heap_ok = 1;
            if (heap_ok && !HeapValidate(GetProcessHeap(), 0, NULL)) {
                heap_ok = 0;
                printf("HEAPBAD frame=%ld (last ok frame=%ld)\n", (long)frame_no, last_ok_frame);
                fflush(stdout);
            } else if (heap_ok) {
                last_ok_frame = (long)frame_no;
            }
        }
        present_flush();
        {
        double _ev = prof_now();
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                running = false;
            } else if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
                /* Windows auto-repeat floods us with KEYDOWN every ~30 ms while a
                   key is held; feeding those as fresh presses made held keys look
                   like rapid tap-spam to the input queue.  Only the real
                   transitions matter. */
                if (event.type == SDL_KEYUP || !event.key.repeat)
                    key_callback(_window, event.key.keysym.sym, event.key.keysym.scancode, event.type, event.key.keysym.mod);
            } else if (event.type == SDL_TEXTINPUT) {
                /* Drop the burst of characters the opener key itself produces. */
                if (SDL_GetTicks() >= g_text_suppress_until)
                    char_callback(_window, event.text.text);
            } else if (event.type == SDL_MOUSEBUTTONDOWN) {
                feed_mouse_any(event.button.button, SDL_PRESSED, event.button.x, event.button.y);
            } else if (event.type == SDL_MOUSEBUTTONUP) {
                feed_mouse_any(event.button.button, SDL_RELEASED, event.button.x, event.button.y);
            } else if (event.type == SDL_MOUSEMOTION) {
                if (version_id >= version_id_0_13_0 && ninecraft_is_in_game()) {
                    extern void ninecraft_feed_view(float dx, float dy);
                    extern int ninecraft_is_showing_menu(void);
                    int left = (SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_LEFT)) ? 1 : 0;
                    if (g_touch_seed) {
                        /* Touchscreen mode: no keyboard/mouse binding at all. */
                        ;
                    } else if (left && ninecraft_is_showing_menu()) {
                        /* Coalesced: fed once per frame from the main loop. */
                        extern void feed_hover_set(int x, int y);
                        feed_hover_set(event.motion.x, event.motion.y);
                    } else if (!ninecraft_is_showing_menu()) {
                        g_view_dx += (float)event.motion.xrel;
                        g_view_dy += (float)event.motion.yrel;
                    }
                } else if (version_id >= version_id_0_13_0) {
                    /* Menus: a held button drags the list, which is how 0.11
                       scrolled.  Hover is not fed here - the press feeds its own
                       position first, and flooding the engine with moves while
                       idle makes it drop the press that follows. */
                    if (SDL_GetMouseState(NULL, NULL) & SDL_BUTTON(SDL_BUTTON_LEFT))
                        feed_mouse_move(event.motion.x, event.motion.y);
                } else {
                    mouse_pos_callback(_window, event.motion.x, event.motion.y,
                                       event.motion.xrel, event.motion.yrel);
                }
            } else if (event.type == SDL_MOUSEWHEEL) {
                mouse_scroll_callback(_window, event.wheel.preciseX, event.wheel.preciseY, event.wheel.direction);
            } else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                /* Alt-Tab while a key is held: the KEYUP goes to the other
                   window, so the game keeps walking / sneaking until the key is
                   pressed again.  Clearing every held state on focus loss is what
                   stops that "keys stopped working" feeling. */
                g_dir_x = 0.0f;
                g_dir_z = 0.0f;
                g_sneak = 0;
                g_jump_held = 0;
                send_direction();
                nc_action("jumpoff", 0);
                nc_action("stand", 0);
            } else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                resize_callback(_window, event.window.data1, event.window.data2);
            }
        }
        g_prof_evt = prof_now() - _ev;
        g_t_rest = prof_now() - _tail0;
        }
        }
    }
    audio_engine_destroy();
    /* The engine writes its own copy of options.txt on the way out and takes
       game_language from the locale it booted with, not from the language the
       player picked, so the choice is written again here, after that save. */
    nc_sync_language(1);
    SDL_GL_DeleteContext(gl_context);
    SDL_DestroyWindow(_window);
    SDL_Quit();
    free(storage_path);
    free(mods_path);
    free(global_overrides_path);
    free(ovc_path);
    return 0;
}

