#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <ancmp/android_dlfcn.h>
#include <ancmp/hooks.h>
void ninecraft_probe_install_string_hook(void);
#include <ninecraft/probe_patch.h>
#include <ninecraft/android/android_string.h>
#include <ninecraft/AppPlatform_linux.h>
#include <ninecraft/game_parameters.h>
#include <ninecraft/version_ids.h>
#include <tlhelp32.h>

/* The 0.14.3 x86 library is position dependent and non-PIE, so every address
 * below is a fixed virtual offset inside libminecraftpe.so. The base is derived
 * from an exported symbol instead of trusting the loader's soinfo layout. */
#define OFF_LOAD_LANGUAGES 0x590670u
#define SKIP_I18N 0
#ifndef INSTALL_PROBES
#define INSTALL_PROBES 0
#endif
#define OFF_LOC_CTOR       0x590470u
#define OFF_BW_QUEUE       0x57c440u
#define OFF_LOC_LOAD       0x5902d3u
#define OFF_APPEND_TRANS   0x58fb90u

typedef struct {
    unsigned int offset;
    unsigned int copy_len;
    const char *label;
} probe_entry_t;

/* copy_len is the number of whole prologue bytes moved into the trampoline;
 * every entry must end on an instruction boundary and contain no relative
 * branch, so the copied bytes keep working verbatim. */
static const probe_entry_t probes[] = {
    {OFF_LOAD_LANGUAGES, 10, "P1 I18n::loadLanguages"},
    {OFF_LOC_CTOR,        6, "P2 Localization::Localization"},
    {OFF_BW_QUEUE,        9, "P3 BackgroundWorker::queue"},
    {OFF_APPEND_TRANS,    5, "P5 Localization::_appendTranslations"},
    {0x53112b,            5, "X1 Localization::getFullLanguageCode"},
    {0x531115,            5, "X2 string dispose in loop"},
    {0x531151,            5, "X3 memcmp"},
    {0x531182,            5, "X4 Localization::getLanguageCode"},
};

void ninecraft_probe_print(const char *label) {
    printf("probe: %s\n", label);
    if (label[0] == 'J') {
        void *frames[12];
        USHORT n = RtlCaptureStackBackTrace(1, 12, frames, NULL);
        unsigned int i;
        for (i = 0; i < n; i++) {
            printf("  bt[%u]=%08x\n", i, (unsigned int)(uintptr_t)frames[i]);
        }
    }
    fflush(stdout);
}

static void *tiny_alloc(size_t size) {
    void *p = VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!p) {
        puts("probe: VirtualAlloc failed");
    }
    return p;
}

static void write_jmp_rel32(unsigned char *at, void *target) {
    at[0] = 0xe9;
    *(int *)(at + 1) = (int)((unsigned char *)target - (at + 5));
}

/* ---- hard replacements ------------------------------------------------------
   A few library functions only work on Android (they walk tables that are
   filled by the Android asset pipeline).  For those we do not instrument the
   entry, we overwrite it with our own implementation. */

static char locale_string[4];
static char locale_rep[12];
static char locale_chars[8];

/* Build a gnustl COW std::string in static storage: one pointer to the
   characters, and {length, capacity, refcount} 12 bytes before them.  The
   refcount starts huge so the string is never freed. */
static void *static_cow_string(char *obj, char *rep_mem, char *chars,
                               const char *value) {
    unsigned int len = (unsigned int)strlen(value);
    unsigned int *rep = (unsigned int *)rep_mem;
    rep[0] = len;
    rep[1] = len;
    rep[2] = 0xffffffffu;  /* libstdc++ leaked-forever sentinel */
    memcpy(chars, value, len);
    chars[len] = 0;
    *(char **)obj = chars;
    return obj;
}

/* The FMOD backend of this build is the Android shared object; its init path
   brings up device threads that this platform cannot host.  Audio is not needed
   to play, so both calls report success and do nothing. */
static int modern_noop_true(void) { return 1; }

/* App::useTouchscreen() is a compile-time "this build is a touch build" flag
   (it just returns 1).  Several option rows - the language picker and the
   "play with touch" toggle - are gated on it, so it can be flipped for tests
   to see whether the desktop option set shows up. */
static int app_use_touchscreen_shim(void) {
    static int cached = -1;
    if (cached < 0) cached = getenv("NINE_NOTOUCH") ? 0 : 1;
    return cached;
}

/* InputHandler::getCurrentInputMode() is only `return *(this+0x88)`; every
   consumer that decides whether this is a touch build - the HUD layout,
   InGamePlayScreen::shouldStealMouse(), MinecraftClient::useTouchscreen() -
   compares that value against 2 (InputMode::Touch).  On 0.14 the "play with
   touch" row in the options screen feeds nothing but telemetry, so flipping it
   had no effect at all.  The original ninecraft answered the same question in
   AppPlatform::isTouchscreen() by reading ctrl_usetouchscreen out of
   options.txt; that virtual is gone from AppPlatform_android, so this getter is
   the equivalent hook: report the host's choice instead of the raw member.
   Input is still fed as touch events, so both modes stay playable. */
static int g_input_mode_override = -1;
static unsigned int g_lang_base;
static void *g_client_for_query;
/* ---- version independent engine queries ---------------------------------
   Everything below was written for the 0.14.3 library and reached the engine
   through fixed 0x offsets, so on 0.12 / 0.13 / 0.15 / 0.16 the two questions
   the whole input router turns on - "is a level loaded" and "is a menu up" -
   both answered "no level, menu open".  That is why outside 0.14.3 a click in
   the world became a touch tap (it turned the camera instead of digging), the
   keyboard never bound in a level and the touch/desktop switch had nothing to
   switch.  Both answers are exported by every build, so they are resolved by
   name here and the offsets stay as the 0.14.3 fallback. */
static int (*g_fn_isingame)(void *);
static int (*g_fn_isshowingmenu)(void *);
static void *(*g_fn_getlocalplayer)(void *);
static void *g_fn_turn;              /* LocalPlayer::localPlayerTurn */
static int g_fn_turn_has_bool;
static void *g_opt_use_touch;        /* &Options::Option::USE_TOUCHSCREEN */
static void *g_fn_client_inputmode;  /* MinecraftClient::getCurrentInputMode */
static void *g_core_handle;
void *g_dbg_lp;
int g_dbg_menu = -1;
static int g_ver;
int ninecraft_input_mode(void) { return g_input_mode_override; }
void ninecraft_set_input_mode(int mode) { g_input_mode_override = mode; }
/* True while a level is loaded.  The host needs it to decide whether a click is
   a menu tap (touch) or a world click (Mouse), which is the whole difference
   between "tap the hotbar" and "swing at the block under the crosshair". */
int ninecraft_is_in_game(void) {
    if (!g_client_for_query) return 0;
    if (g_lang_base)
        return ((int (*)(void *))(uintptr_t)(g_lang_base + 0x2d2540))(g_client_for_query);
    if (g_fn_isingame) return g_fn_isingame(g_client_for_query) ? 1 : 0;
    /* 0.13 inlines isInGame.  A live local player plus no menu on top is the
       same answer; 0.12's screen objects are not built the same way and asking
       them there faults, so 0.12 keeps the legacy answers (it drives the old
       Mouse/Multitouch pair and does not need this). */
    if (g_ver >= version_id_0_13_0 && g_fn_getlocalplayer && g_fn_isshowingmenu) {
        void *lp = g_fn_getlocalplayer(g_client_for_query);
        g_dbg_lp = lp;
        g_dbg_menu = g_fn_isshowingmenu(g_client_for_query) ? 1 : 0;
        return (lp && !g_dbg_menu) ? 1 : 0;
    }
    return 0;
}

/* Resolve the cross-version entry points.  Called for every library build,
   right after the so is loaded, before the engine starts. */
void ninecraft_bind_core(void *handle, int ver) {
    g_core_handle = handle;
    g_ver = ver;
    g_fn_isingame = android_dlsym(handle, "_ZN15MinecraftClient8isInGameEv");
    g_fn_isshowingmenu = android_dlsym(handle, "_ZNK15MinecraftClient13isShowingMenuEv");
    if (!g_fn_isshowingmenu)
        g_fn_isshowingmenu = android_dlsym(handle, "_ZN15MinecraftClient13isShowingMenuEv");
    g_fn_getlocalplayer = android_dlsym(handle, "_ZNK15MinecraftClient14getLocalPlayerEv");
    if (!g_fn_getlocalplayer)
        g_fn_getlocalplayer = android_dlsym(handle, "_ZN15MinecraftClient14getLocalPlayerEv");
    g_fn_turn = android_dlsym(handle, "_ZN11LocalPlayer15localPlayerTurnERK4Vec2b");
    if (g_fn_turn) {
        g_fn_turn_has_bool = 1;
    } else {
        g_fn_turn = android_dlsym(handle, "_ZN11LocalPlayer15localPlayerTurnERK4Vec2");
        g_fn_turn_has_bool = 0;
    }
    /* The options screen's own "play with touch" row is the switch: it saves
       ctrl_usetouchscreen into options.txt, which the host watches.  Only the
       static it reads is resolved here, so a build that drops the row is
       noticed at start-up instead of at a click. */
    g_opt_use_touch = android_dlsym(handle, "_ZN7Options6Option15USE_TOUCHSCREENE");
    /* 0.15/0.16 answer "which control method is in use" from the client itself,
       which is the value the settings screen's input pages set. */
    g_fn_client_inputmode = android_dlsym(handle, "_ZNK15MinecraftClient19getCurrentInputModeEv");
    printf("core: inGame=%p isShowingMenu=%p getLocalPlayer=%p turn=%p%s\n",
           (void *)g_fn_isingame, (void *)g_fn_isshowingmenu,
           (void *)g_fn_getlocalplayer, g_fn_turn, g_fn_turn_has_bool ? " (b)" : "");
    printf("core: USE_TOUCHSCREEN=%p\n", (void *)g_opt_use_touch);
    fflush(stdout);
}

/* The client object the queries above are asked about.  It is the same pointer
   every version hands to its own update loop, so the host only has to be told
   once, as soon as the engine has built it. */
void ninecraft_set_client(void *client) { g_client_for_query = client; }

/* Control method the engine currently believes it is in (0.15/0.16 expose it on
   the client), or -1 when this build has no such getter. */
int ninecraft_client_input_mode(void) {
    if (!g_client_for_query || !g_fn_client_inputmode) return -1;
    return ((int (*)(void *))g_fn_client_inputmode)(g_client_for_query);
}
static int input_mode_shim(void *self) {
    if (g_input_mode_override >= 0) return g_input_mode_override;
    return *(int *)((char *)self + 0x88);
}

/* Flip the reported input mode and let the engine rebuild what depends on it
   (HUD buttons vs crosshair).  MinecraftClient::handleInputModeChanged(InputMode)
   is the broadcast the input layer itself uses. */
/* The on-screen D-pad / jump / inventory buttons are drawn by TouchMapper::
   render(), which walks the touch control set.  Hiding that one call is what
   actually turns the UI into the desktop layout: the element set stays alive
   (so touch input keeps working if the player goes back), it just stops being
   drawn.  Switching UI together with the control mode is what 0.11 and earlier
   got for free, because those builds asked AppPlatform::isTouchscreen() every
   time they drew the HUD. */
static int g_touch_render_off = -1;
static void set_touch_render(int off) {
    unsigned char *p;
    DWORD old;
    if (!g_lang_base) return;
    if (g_touch_render_off == off) return;
    p = (unsigned char *)(uintptr_t)(g_lang_base + 0x27f0f0);
    if (!VirtualProtect(p, 1, PAGE_EXECUTE_READWRITE, &old)) return;
    *p = off ? 0xc3 : 0x53;   /* ret / push %ebx - the function's first byte */
    VirtualProtect(p, 1, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 1);
    g_touch_render_off = off;
    printf("probe: touch hud %s\n", off ? "hidden" : "shown");
    fflush(stdout);
}

/* The chat screen asks the platform for the software keyboard height on every
   frame (ChatScreen::updateToggleKeyboardButton -> MinecraftKeyboardManager::
   getKeyboardHeight -> AppPlatform_android::getKeyboardHeight).  On Android
   that last one hops into JNI and reads a Java method; here there is no JVM,
   so it dereferenced a null jmethodID and the process died with c0000005 the
   moment T opened the chat screen.  There is no on-screen keyboard on this
   host, so the honest answer is a constant zero: `push 0; fld [esp]; add esp,4;
   xorps xmm0,xmm0; ret` returns 0.0f through both the x87 and SSE conventions. */
static void patch_keyboard_height(unsigned int base) {
    static const unsigned char code[] = {
        0x6a, 0x00, 0xd9, 0x04, 0x24, 0x83, 0xc4, 0x04, 0x0f, 0x57, 0xc0, 0xc3
    };
    unsigned char *p = (unsigned char *)(uintptr_t)(base + 0x2c5940);
    DWORD old;
    if (!VirtualProtect(p, sizeof(code), PAGE_EXECUTE_READWRITE, &old)) return;
    memcpy(p, code, sizeof(code));
    VirtualProtect(p, sizeof(code), old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, sizeof(code));
    printf("probe: keyboard height -> 0\n");
    fflush(stdout);
}

/* The string ABI differs per build (STLport's 24 byte object, GNU libstdc++
   COW pointer, or libc++'s SSO buffer).  Guessing the layout by hand crashed
   inside pushInputMapping (it dereferenced the first characters as a vtable),
   so let the existing android_string helpers build a value in whichever ABI
   the loaded .so actually reports. */
/* 0.14.3 was built with gnustl, whose std::string is copy-on-write: the object
   is a single pointer to a refcounted _Rep {length, capacity, refcount} and the
   characters start right after it.  Constructing the string by hand in that
   layout (refcount parked high so the engine can never free our block) is what
   pushInputMapping expects - the libc++/STLport guesses dereferenced the first
   characters as a vtable and crashed at +0x21. */
static char *make_gnu_string(const char *text) {
    size_t n = strlen(text);
    android_string_gnu_data_t *rep =
        (android_string_gnu_data_t *)malloc(sizeof(*rep) + 1 + n);
    char *data;
    if (!rep) return NULL;
    rep->length = n;
    rep->capacity = n;
    rep->refcount = 0x7fffffff;
    data = (char *)(rep + 1);
    memcpy(data, text, n);
    data[n] = '\0';
    return data;
}

static void try_push_gameplay_mapping(void *client) {
    static int pushed_for_level;
    void *inp;
    char *data;
    int in_game;
    int before = -1, after = -1;
    const char *map_name;
    if (!client || !g_lang_base) return;
    in_game = ((int (*)(void *))(uintptr_t)(g_lang_base + 0x2d2540))(client);
    if (!in_game) {
        pushed_for_level = 0;
        return;
    }
    if (pushed_for_level) return;
    if (!getenv("NINE_NOPUSHMAP")) {
        inp = *(void **)((char *)client + 0x124);
        if (!inp) return;
        map_name = getenv("NINE_MAPNAME") ? getenv("NINE_MAPNAME") : "gamePlayNormal";
        data = make_gnu_string(map_name);
        if (!data) return;
        {
            void *(*sz)(void *) = (void *(*)(void *))(uintptr_t)(g_lang_base + 0x27b280);
            before = ((int (*)(void *))sz)(inp);
        }
        ((void (*)(void *, char **))(uintptr_t)(g_lang_base + 0x2a2630))(inp, &data);
        {
            void *(*sz)(void *) = (void *(*)(void *))(uintptr_t)(g_lang_base + 0x27b280);
            after = ((int (*)(void *))sz)(inp);
        }
        pushed_for_level = 1;
        printf("probe: pushInputMapping(%s) stack %d -> %d\n", map_name, before, after);
        fflush(stdout);
    } else {
        pushed_for_level = 1;
    }
}

/* Copy the live MoveInput (what the mappers fill in, what the player tick
   consumes) so the host can see whether a key / touch button ever turned into
   movement, instead of guessing from screenshots. */
int ninecraft_player_snapshot(unsigned char *out, int maxn) {
    void *client = g_client_for_query, *lp;
    if (!client || !g_lang_base || !out) return -1;
    lp = ((void *(*)(void *))(uintptr_t)(g_lang_base + 0x2d1ae0))(client);
    if (!lp) return -2;
    memcpy(out, lp, maxn > 384 ? 384 : (size_t)maxn);
    return 1;
}

/* Direct camera look.  LocalPlayer::localPlayerTurn(Vec2 const&) @0x493230 is the
   one function the engine itself uses to apply a look delta - it does the yaw
   wrap, the pitch clamp, the sensitivity scaling and the interpolated copies in
   one go, so calling it is the same as a real input device turning the camera. */
int ninecraft_is_showing_menu(void) {
    void *client = g_client_for_query;
    if (!client) return 1;
    if (g_lang_base)
        return ((int (*)(void *))(uintptr_t)(g_lang_base + 0x2d03c0))(client) ? 1 : 0;
    /* 0.13's isShowingMenu is safe to ask; 0.12's screen stack is not built the
       same way (calling into it faults early), so it keeps the legacy answer. */
    if (g_ver >= version_id_0_13_0 && g_fn_isshowingmenu)
        return g_fn_isshowingmenu(client) ? 1 : 0;
    return 1;
}

int ninecraft_look_delta(float dyaw, float dpitch) {
    void *client = g_client_for_query, *lp;
    float v[2];
    static int reported;
    if (!client) return -1;
    v[0] = dyaw;
    v[1] = dpitch;
    if (g_lang_base) {
        /* 0.14.3: the validated path, untouched. */
        lp = ((void *(*)(void *))(uintptr_t)(g_lang_base + 0x2d1ae0))(client);
        if (!lp) return -2;
        ((void (*)(void *, const float *))(uintptr_t)(g_lang_base + 0x493230))(lp, v);
        return 0;
    }
    if (!g_fn_getlocalplayer) return -1;
    lp = g_fn_getlocalplayer(client);
    if (!lp) return -2;
    if (!reported) {
        reported = 1;
        printf("view: lp=%p turn=%p%s\n", lp, g_fn_turn, g_fn_turn_has_bool ? " (b)" : "");
        fflush(stdout);
    }
    /* 0.15/0.16 export the turn function, so mouse look needs no offset.  The
       Vec2 is two floats by value and 0.15's form takes a trailing bool; the
       engine's SSE-on-stack code needs the standard aligned entry, which the
       nc_callN_aligned thunks provide. */
    if (g_fn_turn) {
        if (g_fn_turn_has_bool)
            nc_call3_aligned((void (*)(void *, void *, void *))g_fn_turn, lp, v, NULL);
        else
            nc_call2_aligned((void (*)(void *, void *))g_fn_turn, lp, v);
        return 0;
    }
    return -3;
}

int ninecraft_move_input_dump(unsigned char *out, int maxn) {
    void *client = g_client_for_query, *inp, *mv;
    int n = maxn > 48 ? 48 : maxn;
    if (!client || !g_lang_base || !out) return -1;
    inp = *(void **)((char *)client + 0x124);
    if (!inp) return -2;
    mv = *(void **)((char *)inp + 0x14);
    if (!mv) return -3;
    memcpy(out, mv, (size_t)n);
    return 1;
}

void ninecraft_apply_input_mode(void *client, int mode) {
    static int last_mode = -1;
    static int last_in_game = -1;
    static void *last_client;
    int in_game = 0;
    int mode_changed, game_changed;

    /* Report the mode the options actually ask for - the pre-0.11 contract.
       "Play with touchscreen" off means the game runs in its desktop input
       mode (keyboard + mouse bound in the level), on means the touch mode.
       A Pocket build dislikes the late "desktop" flip and pauses the level
       when it happens, so the un-pause is undone right after the switch. */
    g_input_mode_override = mode;
    g_client_for_query = client;
    if (!client || !g_lang_base)
        return;

    in_game = ((int (*)(void *))(uintptr_t)(g_lang_base + 0x2d2540))(client);
    mode_changed = (mode != last_mode || client != last_client);
    game_changed = (in_game != last_in_game);
    last_mode = mode;
    last_client = client;
    last_in_game = in_game;

    /* React only on a real change.  Calling updateInputMode() and
       handleInputModeChanged() on every frame kept resetting the input mapping
       stack and the on-screen controls - that is what made the touch buttons
       behave erratically and lost held keys. */
    if (!mode_changed && !game_changed)
        return;

    /* The touch control set stays alive and on screen: the D-pad, jump, sneak and hotbar widgets are the only button sinks this build exposes, and the host keyboard drives them by coordinates. */
    /* The on-screen control set belongs to touch mode only; in desktop mode the
       HUD draws its own layout and the host keyboard/mouse drive the game. */
    set_touch_render(mode == 2 ? 0 : 1);
    {
        void *inp = *(void **)((char *)client + 0x124);
        if (inp) {
            const char *gp = getenv("NINE_GP_MODE");
            int gm = gp ? atoi(gp) : mode;
            /* MinecraftInputHandler::updateInputMode() is what rebuilds the
               mapping stack ("gamePlayNormal"/"touch") and it only does so
               when isInGame() is true, so it has to be re-run when a level is
               entered as well as when the mode flips. */
            ((void (*)(void *, int))(uintptr_t)(g_lang_base + 0x3d86c0))(inp, gm);
            printf("probe: updateInputMode(%d) mode_chg=%d game_chg=%d in_game=%d\n",
                   gm, mode_changed, game_changed, in_game);
            fflush(stdout);
        }
    }
    {
        void (*notify)(void *, int) = (void (*)(void *, int))(uintptr_t)(g_lang_base + 0x2ee7d0);
        notify(client, mode);
    }
    /* Switching the reported input mode is what makes the Pocket build open the
       pause screen on level load - resuming immediately after the switch is the
       same thing the "back to game" button does. */
    if (mode != 2 && in_game) {
        ((void (*)(void *, int))(uintptr_t)(g_lang_base + 0x2d24f0))(client, 0);
        printf("probe: handleSimTimePause(0) after mode switch\n");
        fflush(stdout);
    }
    /* The engine pushes the gameplay mapping itself through updateInputMode()
       above; a hand-built std::string is both unnecessary and crash prone, so
       it stays behind NINE_PUSHMAP for experiments. */
    if (getenv("NINE_PUSHMAP"))
        try_push_gameplay_mapping(client);
    printf("probe: input mode -> %d (%s)\n", mode, mode == 2 ? "touch" : "desktop");
    fflush(stdout);
    if (getenv("NINE_MAPDUMP") && game_changed)
        ninecraft_dump_mapping();
}

void ninecraft_dump_mapping(void) {
    void *inp, *m;
    int n, i;
    if (!g_client_for_query || !g_lang_base) {
        printf("map: no client\n");
        return;
    }
    inp = *(void **)((char *)g_client_for_query + 0x124);
    if (!inp) {
        printf("map: no input handler\n");
        return;
    }
    n = ((int (*)(void *))(uintptr_t)(g_lang_base + 0x27b280))(inp);
    printf("map: stack size = %d\n", n);
    if (n <= 0) return;
    m = ((void *(*)(void *))(uintptr_t)(g_lang_base + 0x27b2c0))(inp);
    printf("map: current = %p\n", m);
    if (!m) return;
    for (i = 0; i < 48; i++) {
        printf("map: +%02x %08x %11d\n", i * 4,
               *(unsigned int *)((char *)m + i * 4),
               *(int *)((char *)m + i * 4));
    }
    fflush(stdout);
}

/* Live value of the "play with touch" option, straight out of the engine's own
   Options object, so a tap in the settings screen is seen immediately (the file
   is only rewritten on some paths).  -1 when it cannot be read. */
int ninecraft_get_touch_option(void *client) {
    void *(*get_options)(void *);
    unsigned char (*get_touch)(void *);
    void *opts;
    if (!client || !g_lang_base) return -1;
    get_options = (void *(*)(void *))(uintptr_t)(g_lang_base + 0x2cf100);
    get_touch = (unsigned char (*)(void *))(uintptr_t)(g_lang_base + 0x3f49a0);
    opts = get_options(client);
    if (!opts) return -1;
    return get_touch(opts) ? 1 : 0;
}

/* Push a value into the engine's own Options object.  0.12+ stopped writing
   ctrl_usetouchscreen to options.txt (and does not read it back either), so
   the host has to seed the option and persist it itself to keep one switch
   that behaves the same on every version. */
int ninecraft_set_touch_option(void *client, int value) {
    void *(*get_options)(void *);
    void (*set_touch)(void *, bool);
    void *opts;
    if (!client || !g_lang_base) return 0;
    get_options = (void *(*)(void *))(uintptr_t)(g_lang_base + 0x2cf100);
    set_touch = (void (*)(void *, bool))(uintptr_t)(g_lang_base + 0x3f4990);
    opts = get_options(client);
    if (!opts) return 0;
    /* getUseTouchScreen() is literally `movzbl 0xf7(%this)` and the setter
       entry point claimed by the symbol table turned out to be padding on this
       build, so the flag is written directly - that is the field the whole
       engine reads. */
    *((unsigned char *)opts + 0xf7) = value ? 1 : 0;
    set_touch(opts, value != 0);
    return 1;
}
static int modern_noop_zero(void) { return 0; }
/* Some entry points are compiled callee-cleanup (`ret $4`): the hidden
   return-value pointer or `this` is popped by the callee.  A plain C stub ends
   with a bare `ret`, so the caller's ESP stays four bytes high and every later
   frame in that thread drifts - which shows up much later as an SSE alignment
   fault somewhere unrelated.  These stdcall variants pop the argument. */
static int gnustl_make_string(void *dst, const char *text);
static int __attribute__((stdcall)) modern_noop_zero_pop1(void *a) { (void)a; return 0; }
static void __attribute__((stdcall)) ret_app_id_pop1(char *ret) { AppPlatform_linux$retAppId(ret); }
static void __attribute__((stdcall)) ret_device_id_pop1(char *ret) { AppPlatform_linux$retDeviceId(ret); }
static void __attribute__((stdcall)) ret_empty_string_pop1(char *ret) {
    if (!gnustl_make_string(ret, "")) {
        *(char **)ret = (char *)"";
    }
}

/* JavaEnv's constructor dereferences JavaUtil::getVM(), which is null because
   there is no JVM.  Rebuild the "no java" object it would have left behind. */
static void *modern_java_env_ctor(void *self) {
    *(void **)self = (void *)0;
    *((char *)self + 4) = 0;
    *((char *)self + 5) = 0;
    return self;
}

/* I18n::getLocaleFor(const std::string&) -> const std::string&
   The real one searches the list of locales parsed out of loc/languages.json.
   That list is filled by Android-side asset code, stays empty here, and the
   search walks off it.  The caller only uses the answer to pick a display
   name, so a fixed locale is enough. */
/* A hand-written COW header is not enough: the engine copies and disposes these
   strings with gnustl's own routines, and any mismatch ends up as a bogus
   operator delete (heap corruption far away from here).  Build real gnustl
   strings instead, using libgnustl_shared.so's own constructor. */
typedef void *(*gnustl_string_ctor_t)(void *self, const char *text, const void *alloc);
static gnustl_string_ctor_t gnustl_string_ctor;
static char gnustl_empty_alloc[8];

static void gnustl_init_ctor(void) {
    void *h;
    if (gnustl_string_ctor) return;
    h = android_dlopen("libgnustl_shared.so", ANDROID_RTLD_LAZY);
    if (!h) {
        printf("probe: gnustl handle failed: %s\n", android_dlerror());
    } else {
        gnustl_string_ctor = (gnustl_string_ctor_t)android_dlsym(h, "_ZNSsC1EPKcRKSaIcE");
    }
    if (!gnustl_string_ctor) puts("probe: gnustl string ctor not found");
}

/* Fails loudly rather than silently returning a broken string. */
static int gnustl_make_string(void *dst, const char *text) {
    gnustl_init_ctor();
    if (!gnustl_string_ctor) return 0;
    memset(dst, 0, 4);
    gnustl_string_ctor(dst, text, gnustl_empty_alloc);
    return 1;
}

static char locale_obj[32];

/* The engine hands getLocaleFor() the region string taken from options.txt, so
   the language setting has to be taken from that argument instead of a fixed
   "en_US" (which made the UI ignore game_language entirely).  gnustl strings are
   COW: the object is a single pointer to the character data. */
static const char *plausible_locale(const char *s) {
    int n = 0;
    if (!s) return NULL;
    while (n < 10) {
        unsigned char c = (unsigned char)s[n];
        if (c == 0) break;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-' ||
              c == ' ' || (c >= '0' && c <= '9')))
            return NULL;
        n++;
    }
    if (n < 2 || n > 9) return NULL;
    return s;
}

static unsigned int g_lang_base;

/* I18n's own list of loaded Localization objects ([ebx-0x1874] with ebx being
   the GOT base).  Returning a hand-made object works for the early call, but the
   engine then reads every other member of it as zero, so the UI keeps its
   English strings.  Handing back the *real* object for the requested language is
   what makes game_language actually stick (translated strings + CJK glyphs). */
static void *locale_find_real(const char *want) {
    unsigned int vec, begin, end, p;
    size_t n;
    if (!g_lang_base || !want) return NULL;
    vec = *(unsigned int *)(uintptr_t)(g_lang_base + 0xa78034);
    if (!vec) return NULL;
    begin = *(unsigned int *)(uintptr_t)vec;
    end = *(unsigned int *)(uintptr_t)(vec + 4);
    if (!begin || end <= begin || (end - begin) / 4 > 64) return NULL;
    n = strlen(want);
    for (p = begin; p + 4 <= end; p += 4) {
        void *loc = *(void **)(uintptr_t)p;
        const char *code;
        if (!loc) continue;
        /* Localization keeps its full language code as a gnustl std::string at
           this+8 (a single COW pointer to the characters). */
        code = *(const char *const *)((char *)loc + 8);
        if (!code || (uintptr_t)code < 0x10000) continue;
        if (strncmp(code, want, n) == 0) return loc;
    }
    return NULL;
}

static void *modern_get_locale_for(void *region) {
    const char *lang = NULL;
    static int logged = 0;
    if (region) {
        const char *s = *(const char *const *)region;
        lang = plausible_locale(s);
    }
    /* The very first call happens before the engine has parsed its options and
       passes an empty string; the language has to come from options.txt then,
       otherwise the session sticks to en_US no matter what the file says. */
    if (!lang) {
        static char file_lang[16];
        const char *cands[4];
        char p1[1024], p2[1024];
        int n = 0;
        if (game_parameters.game_path) {
            snprintf(p1, sizeof(p1), "%s/storage/minecraftpe/options.txt", game_parameters.game_path);
            cands[n++] = p1;
            snprintf(p2, sizeof(p2), "%s/options.txt", game_parameters.game_path);
            cands[n++] = p2;
        }
        if (game_parameters.home_path) {
            snprintf(p1, sizeof(p1), "%s/storage/minecraftpe/options.txt", game_parameters.home_path);
            cands[n++] = p1;
        }
        cands[n++] = "options.txt";
        for (int i = 0; i < n && !lang; i++) {
            FILE *f = fopen(cands[i], "rb");
            if (!f) continue;
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                if (strncmp(line, "game_language:", 14) == 0) {
                    char *v = line + 14;
                    size_t len = strcspn(v, "\r\n \t");
                    if (len > 0 && len < sizeof(file_lang)) {
                        memcpy(file_lang, v, len);
                        file_lang[len] = '\0';
                        if (plausible_locale(file_lang)) lang = file_lang;
                    }
                    break;
                }
            }
            fclose(f);
        }
    }
    if (logged < 4) {
        logged++;
        printf("probe: locale = %s\n", lang ? lang : "en_US");
        fflush(stdout);
    }
    if (lang) {
        void *real = locale_find_real(lang);
        if (real) return real;
    }
    /* The caller treats the result as a Localization*: it passes it straight to
       Localization::getFullLanguageCode, which copies the std::string living at
       this+8.  So hand back an object whose +8 field is a real gnustl string. */
    if (!gnustl_make_string(locale_obj + 8, lang ? lang : "en_US")) {
        static_cow_string(locale_string, locale_rep, locale_chars, "en_US");
        *(char **)(locale_obj + 8) = locale_chars;
    }
    return locale_obj;
}


/* No JVM at all: JavaEnv is a zeroed "no java" object, yet JVMAttacher is still
   constructed with a null _JavaVM and dereferences it. Keep the object sane. */
static void modern_jvm_attacher_ctor(void *self, void *vm) {
    *(void **)self = vm;
    *(void **)((char *)self + 4) = 0;
    *((char *)self + 8) = 0;
    *((char *)self + 9) = 0;
}

/* Redirect one call site (E8 rel32) to `impl`, leaving the rest of the caller
   untouched.  Used to observe / repair a specific call without changing the
   calling convention the caller expects. */
static void hook_call_site(unsigned int base, unsigned int off, void *impl) {
    unsigned char *at = (unsigned char *)(uintptr_t)(base + off);
    DWORD old_protect;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old_protect)) {
        printf("probe: hook call %08x failed\n", base + off);
        return;
    }
    at[0] = 0xe8;
    {
        int rel = (int)((unsigned char *)(uintptr_t)impl - (at + 5));
        at[1] = (unsigned char)(rel & 0xff);
        at[2] = (unsigned char)((rel >> 8) & 0xff);
        at[3] = (unsigned char)((rel >> 16) & 0xff);
        at[4] = (unsigned char)((rel >> 24) & 0xff);
    }
    VirtualProtect(at, 5, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    printf("probe: hooked call %08x\n", base + off);
}

static void replace_entry(unsigned int base, unsigned int off, void *impl) {    unsigned char *at = (unsigned char *)(uintptr_t)(base + off);
    DWORD old_protect;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old_protect)) {
        printf("probe: replace %08x failed\n", base + off);
        return;
    }
    write_jmp_rel32(at, impl);
    VirtualProtect(at, 5, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    printf("probe: replaced %08x\n", base + off);
}

/* ---- call-site result probes -------------------------------------------------
   Some paths fail silently because the callee returns an error that is checked
   in a branch we cannot instrument.  These wrappers keep the exact cdecl
   convention of the replaced call, run the original, and print the result. */
static int (*real_parse)(void *, void *, void *, int);
static int (*real_value_size)(void *);

static int probe_json_parse(void *self, void *str, void *val, int allow) {
    if (str) {
        char *data = *(char **)str;
        unsigned int len = data ? *(unsigned int *)(data - 12) : 0;
        printf("probe: parse str data=%p r-12=%u r-8=%u r-4=%u strlen=%u head='%.24s'\n",
               (void *)data,
               data ? *(unsigned int *)(data - 4) : 0,
               data ? *(unsigned int *)(data - 8) : 0,
               data ? *(unsigned int *)(data - 12) : 0,
               data ? (unsigned int)strlen(data) : 0,
               data ? data : "");
        fflush(stdout);
    }
    int r = real_parse(self, str, val, allow);
    printf("probe: Json::Reader::parse -> %d\n", r);
    fflush(stdout);
    return r;
}

static int probe_value_size(void *self) {
    int r = real_value_size(self);
    printf("probe: Json::Value::size -> %d\n", r);
    fflush(stdout);
    return r;
}

static void patch_call_rel32(unsigned int base, unsigned int off, void *impl) {
    unsigned char *at = (unsigned char *)(uintptr_t)(base + off);
    if (at[0] != 0xe8) {
        printf("probe: no e8 at %08x (%02x), skipped\n", base + off, at[0]);
        return;
    }
    DWORD old_protect;
    VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old_protect);
    *(int *)(at + 1) = (int)((unsigned char *)impl - (at + 5));
    VirtualProtect(at, 5, old_protect, &old_protect);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    printf("probe: result probe at %08x\n", base + off);
}

static int patch_one(unsigned int base, const probe_entry_t *probe) {
    unsigned char *target = (unsigned char *)base + probe->offset;
    unsigned int copy_len = probe->copy_len;

    /* trampoline: original bytes, then jump back past the patch */
    unsigned char *tramp = (unsigned char *)tiny_alloc(64);
    unsigned char *stub = (unsigned char *)tiny_alloc(64);
    if (!tramp || !stub) {
        return 0;
    }

    memcpy(tramp, target, copy_len);
    write_jmp_rel32(tramp + copy_len, target + copy_len);

    /* stub: pushad; push label; call print; add esp,4; popad; jmp trampoline */
    int off = 0;
    stub[off++] = 0x60;                                  /* pushad */
    stub[off++] = 0x68;                                  /* push imm32 */
    *(unsigned int *)(stub + off) = (unsigned int)(uintptr_t)probe->label;
    off += 4;
    stub[off++] = 0xe8;                                  /* call rel32 */
    *(int *)(stub + off) = (int)((unsigned char *)(uintptr_t)ninecraft_probe_print - (stub + off + 4));
    off += 4;
    stub[off++] = 0x83;                                  /* add esp, 4 */
    stub[off++] = 0xc4;
    stub[off++] = 0x04;
    stub[off++] = 0x61;                                  /* popad */
    write_jmp_rel32(stub + off, tramp);
    off += 5;

    DWORD old = 0;
    if (!VirtualProtect(target, copy_len, PAGE_EXECUTE_READWRITE, &old)) {
        printf("probe: VirtualProtect failed for %s\n", probe->label);
        return 0;
    }
    write_jmp_rel32(target, stub);
    for (unsigned int i = 5; i < copy_len; i++) {
        target[i] = 0x90;
    }
    VirtualProtect(target, copy_len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), target, copy_len);

    printf("probe: installed %s at %08x\n", probe->label, (unsigned int)(uintptr_t)target);
    return 1;
}


#if SKIP_I18N
/* Localization is cosmetic: jsoncpp's parse faults on this binary, so short
 * circuit I18n::loadLanguages and continue with the built-in string table. */
static int patch_skip_i18n(unsigned int base) {
    unsigned char *fn = (unsigned char *)base + OFF_LOAD_LANGUAGES;
    DWORD old = 0;
    if (!VirtualProtect(fn, 3, PAGE_EXECUTE_READWRITE, &old)) {
        return 0;
    }
    fn[0] = 0x31; /* xor eax,eax */
    fn[1] = 0xc0;
    fn[2] = 0xc3; /* ret */
    VirtualProtect(fn, 3, old, &old);
    FlushInstructionCache(GetCurrentProcess(), fn, 3);
    printf("probe: I18n::loadLanguages short-circuited at %08x\n", (unsigned int)(uintptr_t)fn);
    return 1;
}
#endif

/* Call-site probes: the instruction itself is a 5-byte "call rel32", exactly
 * the width of a jmp rel32, so the patch needs no trampoline. The stub prints,
 * then replays the original call and continues at the return address. */
typedef struct {
    unsigned int offset;   /* address of the "e8" call instruction */
    const char *label;
} callsite_entry_t;

static int patch_callsite(unsigned int base, const callsite_entry_t *entry) {
    unsigned char *site = (unsigned char *)base + entry->offset;
    if (site[0] != 0xe8) {
        printf("probe: no call at %08x (%02x), skipped\n", (unsigned int)(uintptr_t)site, site[0]);
        return 0;
    }
    unsigned char *orig = site + 5 + *(int *)(site + 1);

    unsigned char *stub = (unsigned char *)tiny_alloc(64);
    if (!stub) {
        return 0;
    }
    int off = 0;
    stub[off++] = 0x60;                                  /* pushad */
    stub[off++] = 0x68;                                  /* push imm32 */
    *(unsigned int *)(stub + off) = (unsigned int)(uintptr_t)entry->label;
    off += 4;
    stub[off++] = 0xe8;                                  /* call rel32 */
    *(int *)(stub + off) = (int)((unsigned char *)(uintptr_t)ninecraft_probe_print - (stub + off + 4));
    off += 4;
    stub[off++] = 0x83;                                  /* add esp, 4 */
    stub[off++] = 0xc4;
    stub[off++] = 0x04;
    stub[off++] = 0x61;                                  /* popad */
    stub[off++] = 0xe8;                                  /* call rel32 -> original target */
    *(int *)(stub + off) = (int)((unsigned char *)orig - (stub + off + 4));
    off += 4;
    write_jmp_rel32(stub + off, site + 5);
    off += 5;

    DWORD old = 0;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) {
        printf("probe: VirtualProtect failed for %s\n", entry->label);
        return 0;
    }
    write_jmp_rel32(site, stub);
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    printf("probe: hooked %s at %08x\n", entry->label, (unsigned int)(uintptr_t)site);
    return 1;
}

/* Everything BackgroundWorker::queue (0x57c440) does, step by step. */
static const callsite_entry_t callsites[] = {
    {0x57c484, "Q1 Job::Job(std::function,std::function,int)"},
    {0x57c493, "Q2 Job::getFuture"},
    {0x57c49e, "Q3 _workerThread"},
    {0x57c4c2, "Q4 Job::Job(Job&&)"},
    {0x57c4e2, "Q5 SPSCQueue::inner_enqueue"},
    {0x57c4f1, "Q6 Semaphore::notify"},
    {0x57c4f9, "Q7 ~Job"},
    {0x4757b0, "O1 Options string copy"},
    {0x4757ca, "O2 Options string append"},
    {0x47587e, "O3 Options::_initDefaultValues"},
    {0x3f6a94, "O5 Options assign(default string)"},
    {0x3f6ae8, "O6 Options::setMSAA"},
    {0x3f6b07, "O7 Options::_renderDistanceLevels"},
    {0x3f6b45, "O8 std::thread::hardware_concurrency"},
    {0x3f6b6b, "O9 Options assign(lang)"},
    {0x3f6be1, "O10 Options Ss::assign(cstr,len)"},
    {0x3f6d09, "O11 Options::setAutomationServerRetryTime"},
    {0x3f6d21, "O12 I18n::getLocaleFor"},
    {0x3f6d2d, "O13 Localization::getFullLanguageCode"},
    {0x475886, "O4 Options::load"},
    {0x38673b, "I1 std::string copy"},
    {0x38674a, "I2 std::string::append"},
    {0x386752, "I3 File::createFolder"},
    {0x38676a, "I4 DebugLog::createLog"},
    {0x38676f, "I5 I18n::loadLanguages"},
    {0x38677b, "I6 operator new(0x128)"},
    {0x38678d, "I7 Options::Options"},
    {0x3867fa, "I8 SoundEngine::SoundEngine"},
    {0x2cb931, "A1 App::init virtual [eax+0x5c]"},
    {0x2cb943, "A2 AppPlatformListener::initListener"},
    {0x59071a, "L1 Json::Value(type)"},
    {0x590728, "L2 Json::Reader()"},
    {0x590746, "L3 Reader::parse"},
    {0x59074f, "L4 I18n::_initFormatDictionary"},
    {0x59075d, "L5 ~Json::Reader"},
    {0x59076b, "L6 ~Json::Value"},
    {0x590786, "L7 string dispose"},
    {0x5907b1, "L8 Value::begin"},
    {0x5907c6, "L9 Value::end"},
    {0x575728, "S1 SoundSystemFMOD ctor"},
    {0x57576d, "S2 bucket count"},
    {0x575790, "S3 operator new(buckets)"},
    {0x5757f7, "S4 AppPlatform virtual [edx+0x8]"},
    {0x575812, "S5 std::string::append(path)"},
    {0x57583f, "S6 File::exists"},
    {0x575862, "S7 dispose(temp)"},
    {0x57587d, "S8 dispose(path)"},
    {0x5758b6, "S9 Ss::append(cstr)"},
    {0x5758de, "S10 setMusicBasePath"},
    {0x575945, "S11 Ss::append(cstr,len)"},
    {0x575970, "S12 setSoundBasePath"},
    {0x5759ae, "S13 SoundSystemFMOD::preinit"},
    {0x575a17, "S14 SoundSystemFMOD::init"},
    {0x575a73, "S15 read config path"},
    {0x575ad2, "S16 Json::Reader::parse(sounds)"},
    {0x575af0, "S17 operator new(observer)"},
    {0x575b2d, "S18 Options::registerFloatObserver"},
    {0x282efa, "R1 allocateRenderContextBuffer"},
    {0x282f27, "R2 getChipsetName"},
    {0x282f57, "R3 getChipsetVendorName"},
    {0x282f87, "R4 getGraphicsExtensions"},
    {0x282fb7, "R5 getNativeScreenWidth"},
    {0x282fe7, "R6 getNativeScreenHeight"},
    {0x283017, "R7 bindFrameBufferAttachment"},
    {0x283177, "R8 createWindowSizeDependentResources"},
    {0x38687a, "M1 Minecraft::Minecraft"},
    {0x3868a8, "M2 MinecraftClient::setupRenderer"},
};

/* ---- first-chance exception reporter --------------------------------------
   The library is built with -fstack-protector and android's abort path; when
   it dies inside crt the process disappears without a message.  A vectored
   handler that only reports the fault address makes the next step obvious. */
typedef struct { unsigned int off; unsigned char idx; unsigned char val; } sse_patch_t;
#include "sse_align_0143.inc"

/* The engine was compiled with the assumption that its 16-byte SSE accesses
   land on aligned memory.  Running it on Windows with our own frames around it
   breaks that assumption in places, and an unaligned movapd/movaps/movdqa
   raises #GP(0) which the OS reports as 0xC0000005 with ExceptionInformation[1]
   == 0xffffffff.  Swap every one of those instructions for its unaligned twin:
   same encoding length, same result, no alignment requirement. */
static int sse_relax(unsigned int base) {
    SIZE_T min_off = 0xffffffffu, max_off = 0;
    int i, patched = 0;
    for (i = 0; i < SSE_PATCH_COUNT_0143; i++) {
        unsigned int o = sse_patches_0143[i].off;
        if (o < min_off) min_off = o;
        if (o > max_off) max_off = o;
    }
    for (i = 0; i < (int)SSE_PATCH_COUNT_0143; i++) {
        unsigned char *at = (unsigned char *)(uintptr_t)(base + sse_patches_0143[i].off + sse_patches_0143[i].idx);
        DWORD old = 0;
        if (!VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old)) {
            continue;
        }
        *at = sse_patches_0143[i].val;
        VirtualProtect(at, 1, old, &old);
        patched++;
    }
    FlushInstructionCache(GetCurrentProcess(), (void *)(uintptr_t)(base + min_off),
                          (SIZE_T)(max_off - min_off + 8));
    return patched;
}

static unsigned int g_base = 0;
static int g_reports = 0;

/* Dimension::updateLightRamp is compiled with 16-byte aligned SSE on the stack
   (`movdqa/mulps (%esp)`).  It only works if the caller kept %esp 16-byte
   aligned at the call instruction, which the Windows-side frames in this host
   do not guarantee.  Re-align before entering the real body: reserve 32 bytes
   so the `call` happens with %esp % 16 == 0. */
static void *g_update_light_ramp;
static void update_light_ramp_shim(void) {
    asm volatile(
        "push %%ebp \n\t"
        "mov %%esp, %%ebp \n\t"
        "and $-16, %%esp \n\t"
        "sub $32, %%esp \n\t"
        "mov 8(%%ebp), %%eax \n\t"
        "mov %%eax, 0(%%esp) \n\t"
        "call *%[f] \n\t"
        "mov %%ebp, %%esp \n\t"
        "pop %%ebp \n\t"
        "ret \n\t"
        :
        : [f] "m"(g_update_light_ramp)
        : "eax", "memory");
}
/* Hardware execution breakpoints used by the diagnostic build (NINE_BP). */
static unsigned int g_bp_addr[4] = { 0, 0, 0, 0 };

void ninecraft_diag_set_bp(int slot, void *addr) {
    CONTEXT c;
    if (slot < 0 || slot > 3) return;
    g_bp_addr[slot] = (unsigned int)(uintptr_t)addr;
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (!GetThreadContext(GetCurrentThread(), &c)) return;
    if (slot == 0) c.Dr0 = (DWORD)(uintptr_t)addr;
    if (slot == 1) c.Dr1 = (DWORD)(uintptr_t)addr;
    if (slot == 2) c.Dr2 = (DWORD)(uintptr_t)addr;
    if (slot == 3) c.Dr3 = (DWORD)(uintptr_t)addr;
    c.Dr7 |= (1u << (slot * 2));            /* L<n> enable */
    c.Dr7 &= ~(3u << (16 + slot * 4));      /* RW<n> = 00 execute */
    c.Dr7 &= ~(3u << (18 + slot * 4));      /* LEN<n> = 00 */
    SetThreadContext(GetCurrentThread(), &c);
    printf("bp: slot %d -> %p (dr7=%08x)\n", slot, addr, (unsigned)c.Dr7);
    fflush(stdout);
}

/* stackdump: report which module owns an address and dump raw stack words so
   a crushed stack pointer chain can still be mapped back to code offsets. */
static void dump_module(unsigned int addr) {
    HANDLE snap;
    PROCESSENTRY32 pe; MODULEENTRY32 me;
    (void)pe;
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snap == INVALID_HANDLE_VALUE) return;
    me.dwSize = sizeof(me);
    if (Module32First(snap, &me)) {
        do {
            unsigned int b = (unsigned int)(uintptr_t)me.modBaseAddr;
            if (addr >= b && addr < b + me.modBaseSize) {
                printf("exception: fault in module %s base=%08x off=%08x\n",
                       me.szModule, b, addr - b);
                break;
            }
        } while (Module32Next(snap, &me));
    }
    CloseHandle(snap);
}

static void dump_stack(PEXCEPTION_POINTERS info) {
    unsigned int *sp = (unsigned int *)(uintptr_t)info->ContextRecord->Esp;
    unsigned int exe = (unsigned int)(uintptr_t)GetModuleHandleA(NULL);
    int i;
    if (!sp) return;
    printf("stackdump: exe=%08x so=%08x\n", exe, g_base);
    for (i = 0; i < 40; ++i) {
        unsigned int v = sp[i];
        if (v >= g_base && v < g_base + 0xc00000) {
            printf("  [%02d] %08x  so+%08x\n", i, v, v - g_base);
        } else if (v >= exe && v < exe + 0x400000) {
            printf("  [%02d] %08x  exe+%08x\n", i, v, v - exe);
        } else if (v >= 0x00400000 && v < 0x80000000) {
            /* Any other mapped module - name it so a foreign caller is
               identifiable instead of silently dropped. */
            HANDLE snap2 = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE,
                                                    GetCurrentProcessId());
            MODULEENTRY32 me2;
            int named = 0;
            if (snap2 != INVALID_HANDLE_VALUE) {
                me2.dwSize = sizeof(me2);
                if (Module32First(snap2, &me2)) {
                    do {
                        unsigned int b = (unsigned int)(uintptr_t)me2.modBaseAddr;
                        if (v >= b && v < b + me2.modBaseSize) {
                            printf("  [%02d] %08x  %s+%08x\n", i, v,
                                   me2.szModule, v - b);
                            named = 1;
                            break;
                        }
                    } while (Module32Next(snap2, &me2));
                }
                CloseHandle(snap2);
            }
            if (!named) {
                printf("  [%02d] %08x  ?\n", i, v);
            }
        } else {
            printf("  [%02d] %08x\n", i, v);
        }
    }
    fflush(stdout);
}


/* ---------------------------------------------------------------------------
 * Last-resort crash note.  Uses only kernel32 + hand-rolled hex formatting so
 * it still works when the CRT (heap locks, stdio buffers) is the thing that is
 * broken, and when the crashing thread's stack is already gone.
 * ------------------------------------------------------------------------- */
static void note_hex(char **out, unsigned int v) {
    char *p = *out;
    *p++ = '0'; *p++ = 'x';
    for (int i = 28; i >= 0; i -= 4) {
        unsigned int d = (v >> i) & 0xf;
        *p++ = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    *out = p;
}

void ninecraft_fatal_note(const char *why, unsigned int code, unsigned int addr,
                          unsigned int eip, unsigned int esp) {
    char buf[512];
    char *p = buf;
    const char *s = why;
    while (*s && p < buf + 96) *p++ = *s++;
    *p++ = ' ';
    const char *labels[3] = {0};
    unsigned int vals[3]; int n = 0;
    if (code) { labels[n] = " code=";  vals[n++] = code; }
    if (addr) { labels[n] = " addr=";  vals[n++] = addr; }
    if (eip)  { labels[n] = " eip=";   vals[n++] = eip; }
    for (int i = 0; i < n; i++) {
        const char *l = labels[i];
        while (*l) *p++ = *l++;
        note_hex(&p, vals[i]);
    }
    if (esp) { const char *l = " esp="; while (*l) *p++ = *l++; note_hex(&p, esp); }
    *p++ = '\r'; *p++ = '\n';
    HANDLE h = CreateFileA("crash_note.txt", FILE_APPEND_DATA,
                           FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD wrote = 0;
        WriteFile(h, buf, (DWORD)(p - buf), &wrote, NULL);
        CloseHandle(h);
    }
}


/* ---------------------------------------------------------------------------
 * Thread sampler: every 250 ms record the EIP of every thread into
 * samples.txt.  When the process dies silently we still learn what each
 * thread was doing at the last moment.
 * ------------------------------------------------------------------------- */
static void sample_hex(char **p, unsigned int v) {
    char *q = *p;
    for (int i = 28; i >= 0; i -= 4) {
        unsigned int d = (v >> i) & 0xf;
        *q++ = (char)(d < 10 ? ('0' + d) : ('a' + d - 10));
    }
    *p = q;
}

static void ninecraft_mem_report(void) {
    unsigned int total = 0, freem = 0, largest = 0, runs = 0, committed = 0;
    MEMORY_BASIC_INFORMATION mbi;
    unsigned char *p = NULL;
    while (VirtualQuery(p, &mbi, sizeof(mbi)) == sizeof(mbi)) {
        total += (unsigned int)mbi.RegionSize;
        if (mbi.State == MEM_FREE) {
            freem += (unsigned int)mbi.RegionSize;
            runs++;
            if ((unsigned int)mbi.RegionSize > largest) largest = (unsigned int)mbi.RegionSize;
        } else if (mbi.State == MEM_COMMIT) {
            committed += (unsigned int)mbi.RegionSize;
        }
        p = (unsigned char *)mbi.BaseAddress + mbi.RegionSize;
        if ((unsigned int)(uintptr_t)p <= (unsigned int)(uintptr_t)mbi.BaseAddress) break;
    }
    printf("mem: total=%uMB freeVA=%uMB largest=%uMB runs=%u committed=%uMB\n",
           total >> 20, freem >> 20, largest >> 20, runs, committed >> 20);
    fflush(stdout);
}

static DWORD WINAPI ninecraft_sampler_thread(LPVOID unused) {
    (void)unused;
    HANDLE out = CreateFileA("samples.txt", FILE_APPEND_DATA,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (out == INVALID_HANDLE_VALUE) return 0;
    DWORD self = GetCurrentThreadId();
    for (;;) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        char line[256];
        char *w = line;
        *w++ = 'S'; *w++ = ' ';
        sample_hex(&w, GetTickCount());
        *w++ = '\r'; *w++ = '\n';
        DWORD wrote = 0;
        WriteFile(out, line, (DWORD)(w - line), &wrote, NULL);
        ninecraft_mem_report();
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 te;
            te.dwSize = sizeof(te);
            DWORD pid = GetCurrentProcessId();
            if (Thread32First(snap, &te)) {
                int n = 0;
                do {
                    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
                    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT
                                           | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
                    if (!th) continue;
                    if (SuspendThread(th) != (DWORD)-1) {
                        CONTEXT c;
                        memset(&c, 0, sizeof(c));
                        c.ContextFlags = CONTEXT_CONTROL;
                        if (GetThreadContext(th, &c)) {
                            char buf[96];
                            char *q = buf;
                            *q++ = 'T'; *q++ = ' ';
                            sample_hex(&q, te.th32ThreadID);
                            *q++ = ' ';
                            sample_hex(&q, (unsigned int)c.Eip);
                            *q++ = ' ';
                            sample_hex(&q, (unsigned int)c.Ebp);
                            *q++ = ' ';
                            sample_hex(&q, (unsigned int)c.Esp);
                            *q++ = '\r'; *q++ = '\n';
                            WriteFile(out, buf, (DWORD)(q - buf), &wrote, NULL);
                            if (++n >= 16) { ResumeThread(th); CloseHandle(th); break; }
                        }
                        ResumeThread(th);
                    }
                    CloseHandle(th);
                } while (Thread32Next(snap, &te));
            }
            CloseHandle(snap);
        }
        Sleep(250);
    }
    return 0;
}

void ninecraft_sampler_start(void) {
    CreateThread(NULL, 1024 * 1024, ninecraft_sampler_thread, NULL, 0, NULL);
}

/* Unbuffered crash note.  By the time the process dies the allocator is often
   already wrecked, so printf() itself faults and nothing is ever printed.  This
   writes straight to a handle with WriteFile and no allocation at all. */
static void raw_crash_note(PEXCEPTION_POINTERS info) {
    static HANDLE out = NULL;
    char buf[1024];
    char *q = buf;
    CONTEXT *c = info->ContextRecord;
    unsigned int code = info->ExceptionRecord->ExceptionCode;
    unsigned int addr = (unsigned int)(uintptr_t)info->ExceptionRecord->ExceptionAddress;
    int i;
    if (!out) {
        char path[MAX_PATH];
        DWORD n = GetModuleFileNameA(NULL, path, MAX_PATH);
        while (n > 0 && path[n - 1] != '\\') n--;
        path[n] = 0;
        lstrcatA(path, "crash_raw.txt");
        out = CreateFileA(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                          NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        if (out == INVALID_HANDLE_VALUE) out = NULL;
    }
    if (!out) return;
    memcpy(q, "RAW code=", 9); q += 9;
    sample_hex(&q, code);
    memcpy(q, " addr=", 6); q += 6;
    sample_hex(&q, addr);
    memcpy(q, " eip=", 5); q += 5;
    sample_hex(&q, (unsigned int)(uintptr_t)c->Eip);
    memcpy(q, " esp=", 5); q += 5;
    sample_hex(&q, (unsigned int)(uintptr_t)c->Esp);
    memcpy(q, "\r\nRAW regs", 10); q += 10;
    {
        static const char *names[8] = { " eax=", " ebx=", " ecx=", " edx=",
                                        " esi=", " edi=", " ebp=", " esp2=" };
        unsigned int vals[8];
        vals[0] = (unsigned)c->Eax; vals[1] = (unsigned)c->Ebx;
        vals[2] = (unsigned)c->Ecx; vals[3] = (unsigned)c->Edx;
        vals[4] = (unsigned)c->Esi; vals[5] = (unsigned)c->Edi;
        vals[6] = (unsigned)c->Ebp; vals[7] = (unsigned)c->Esp;
        for (i = 0; i < 8; i++) {
            memcpy(q, names[i], 5); q += 5;
            sample_hex(&q, vals[i]);
        }
    }
    memcpy(q, "\r\nRAW stack", 11); q += 11;
    {
        unsigned int *sp = (unsigned int *)(uintptr_t)c->Esp;
        for (i = 0; i < 48; i++) {
            unsigned int v = 0;
            MEMORY_BASIC_INFORMATION mbi;
            if (!VirtualQuery((void *)(uintptr_t)(sp + i), &mbi, sizeof(mbi)) ||
                mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
                v = 0xeeeeeeeeu;
            } else {
                v = sp[i];
            }
            *q++ = ' ';
            sample_hex(&q, v);
        }
    }
    *q++ = '\r'; *q++ = '\n';
    {
        DWORD wrote = 0;
        WriteFile(out, buf, (DWORD)(q - buf), &wrote, NULL);
        FlushFileBuffers(out);
    }
}

static void *real_scroll_render;
__attribute__((force_align_arg_pointer))
static void nc_scroll_render_hook(void *self, int a, int b, float c, void *client) {
    unsigned e = (unsigned)(uintptr_t)__builtin_frame_address(0) + 4u;
    static int n = 0;
    n++;
    if (n < 30 || (e & 15u) != 12u) {
        printf("align: ScrollPane::render entry esp%%16=%u n=%d\n", e & 15u, n);
        fflush(stdout);
    }
    ((void (*)(void *, int, int, float, void *))real_scroll_render)(self, a, b, c, client);
}

/* Stack-alignment probe used by the platform getters.  `frame` is the caller's   EBP of a frame-pointer helper, so the ESP the engine had right after its
   `call` is frame+4; a well-behaved caller leaves that at 12 (mod 16). */
void ninecraft_align_probe(const void *frame) {
    static int checked = 0;
    unsigned at_entry = (unsigned)(uintptr_t)frame + 4u;
    unsigned off = at_entry & 15u;
    if (checked < 200) {
        checked++;
        if (checked <= 3 || off != 12u) {
            printf("align: getScreenWidth entry esp%%16=%u (frame=%p)\n", off, frame);
            fflush(stdout);
        }
    }
}

/* ---------------------------------------------------------------------------
   Software fixup for misaligned packed-SSE memory operands.

   The engine's x86 build assumes a 16-byte aligned stack, and several screens
   (Options, Play) reach their SSE-heavy code with ESP four bytes off.  movaps
   and movdqa were already relaxed to their unaligned twins, but the logic ops
   (andps/orps/xorps/...) and the add/mul family have no unaligned encoding, so
   they raise #GP.  Rather than chase every misaligned frame, emulate the single
   faulting instruction here - load the operand byte-wise, do the operation on a
   proper register, advance EIP - and let the engine continue.
--------------------------------------------------------------------------- */
static unsigned int *sse_xmm_reg(CONTEXT *c, int reg) {
    /* 32-bit CONTEXT keeps xmm0..xmm7 in the FXSAVE area; xmm0 starts at 160. */
    return (unsigned int *)(void *)(c->ExtendedRegisters + 160 + 16 * reg);
}

static int sse_align_fixup(CONTEXT *c) {
    unsigned char *code = (unsigned char *)(uintptr_t)c->Eip;
    int pfx = 0, has66 = 0;
    unsigned char op2, modrm;
    int mod, reg, rm, len;
    unsigned int ea;
    unsigned char mem[16];
    unsigned int *xmm;
    int i;

    while (pfx < 3) {
        if (code[pfx] == 0x66) { has66 = 1; pfx++; }
        else if (code[pfx] == 0xf2 || code[pfx] == 0xf3) pfx++;
        else break;
    }
    if (code[pfx] != 0x0f) return 0;
    op2 = code[pfx + 1];
    modrm = code[pfx + 2];
    mod = modrm >> 6;
    reg = (modrm >> 3) & 7;
    rm = modrm & 7;
    if (mod == 3) return 0;
    if (!((op2 >= 0x54 && op2 <= 0x59) || (op2 >= 0x5c && op2 <= 0x5f) ||
          op2 == 0x28 || op2 == 0x29 || (has66 && (op2 == 0x6f || op2 == 0x7f))))
        return 0;

    /* Effective address.  Only the forms GCC emits for frame slots and
       structures are handled; anything else is left to the original crash. */
    {
        unsigned int regs[8];
        int pos = pfx + 3;   /* first byte after modrm */
        int base = -1, index = -1, scale = 0;
        int disp = 0;
        regs[0] = c->Eax; regs[1] = c->Ecx; regs[2] = c->Edx; regs[3] = c->Ebx;
        regs[4] = c->Esp; regs[5] = c->Ebp; regs[6] = c->Esi; regs[7] = c->Edi;
        if (rm == 4) {
            unsigned char sib = code[pos++];
            scale = 1 << (sib >> 6);
            if (((sib >> 3) & 7) != 4) index = (sib >> 3) & 7;
            if ((sib & 7) == 5 && mod == 0) base = -1;
            else base = sib & 7;
            if (base < 0) { disp = (int)*(unsigned int *)(void *)(code + pos); pos += 4; }
        } else if (rm == 5 && mod == 0) {
            disp = (int)*(unsigned int *)(void *)(code + pos);
            pos += 4;
        } else {
            base = rm;
        }
        if (mod == 1) { disp = (int)(signed char)code[pos]; pos += 1; }
        else if (mod == 2) { disp = (int)*(unsigned int *)(void *)(code + pos); pos += 4; }
        len = pos;
        ea = (base >= 0 ? regs[base] : 0);
        if (index >= 0) ea += regs[index] * (unsigned int)scale;
        ea += (unsigned int)disp;
    }

    if (ea & 15u) {
        static int reported = 0;
        if (reported < 40) {
            reported++;
            printf("ssefix: %02x %02x at %08x ea=%08x misaligned\n",
                   op2, modrm, (unsigned)(uintptr_t)c->Eip, ea);
            fflush(stdout);
        }
    }
    if (IsBadReadPtr((void *)(uintptr_t)ea, 16) && IsBadWritePtr((void *)(uintptr_t)ea, 16))
        return 0;
    memcpy(mem, (void *)(uintptr_t)ea, 16);
    xmm = sse_xmm_reg(c, reg);

    if (op2 == 0x28 || (has66 && op2 == 0x6f)) {          /* movaps / movdqa load */
        memcpy(xmm, mem, 16);
    } else if (op2 == 0x29 || (has66 && op2 == 0x7f)) {   /* store */
        memcpy((void *)(uintptr_t)ea, xmm, 16);
    } else {
        unsigned int tmp[4];
        memcpy(tmp, xmm, 16);
        for (i = 0; i < 4; i++) {
            unsigned int a = tmp[i];
            unsigned int b = ((unsigned int *)mem)[i];
            switch (op2) {
            case 0x54: tmp[i] = a & b; break;              /* andps */
            case 0x55: tmp[i] = (~a) & b; break;           /* andnps */
            case 0x56: tmp[i] = a | b; break;              /* orps */
            case 0x57: tmp[i] = a ^ b; break;              /* xorps */
            case 0x58: { float r; float fa, fb;
                         memcpy(&fa, &a, 4); memcpy(&fb, &b, 4); r = fa + fb;
                         memcpy(&tmp[i], &r, 4); } break;
            case 0x59: { float r; float fa, fb;
                         memcpy(&fa, &a, 4); memcpy(&fb, &b, 4); r = fa * fb;
                         memcpy(&tmp[i], &r, 4); } break;
            case 0x5c: { float r; float fa, fb;
                         memcpy(&fa, &a, 4); memcpy(&fb, &b, 4); r = fa - fb;
                         memcpy(&tmp[i], &r, 4); } break;
            case 0x5d: { float r; float fa, fb;
                         memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                         r = (fa < fb) ? fa : fb; memcpy(&tmp[i], &r, 4); } break;
            case 0x5e: { float r; float fa, fb;
                         memcpy(&fa, &a, 4); memcpy(&fb, &b, 4); r = fa / fb;
                         memcpy(&tmp[i], &r, 4); } break;
            case 0x5f: { float r; float fa, fb;
                         memcpy(&fa, &a, 4); memcpy(&fb, &b, 4);
                         r = (fa > fb) ? fa : fb; memcpy(&tmp[i], &r, 4); } break;
            default: return 0;
            }
        }
        memcpy(xmm, tmp, 16);
    }
    c->Eip += len;
    return 1;
}

static LONG __stdcall ninecraft_probe_veh(PEXCEPTION_POINTERS info) {
    if (info->ExceptionRecord->ExceptionCode == 0xc0000005 && !getenv("NINE_NO_SSEFIX")) {
        CONTEXT *c = info->ContextRecord;
        if ((unsigned int)(uintptr_t)c->Eip >= g_base &&
            (unsigned int)(uintptr_t)c->Eip < g_base + 0xc00000u &&
            sse_align_fixup(c)) {
            static int fixcount = 0;
            fixcount++;
            if (fixcount % 2000 == 0) {
                printf("ssefix: %d fixups so far\n", fixcount);
                fflush(stdout);
            }
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    if (info->ExceptionRecord->ExceptionCode != 0x80000004) raw_crash_note(info);
    if (info->ExceptionRecord->ExceptionCode == 0x80000004) {
        unsigned int dr6 = info->ContextRecord->Dr6;
        int i;
        for (i = 0; i < 4; i++) {
            if ((dr6 & (1u << i)) && g_bp_addr[i] == (unsigned int)(uintptr_t)info->ContextRecord->Eip) {
                printf("bp[%d]: hit at %08x eax=%08x ebx=%08x ecx=%08x edx=%08x\n",
                       i, (unsigned)(uintptr_t)info->ContextRecord->Eip,
                       (unsigned)info->ContextRecord->Eax, (unsigned)info->ContextRecord->Ebx,
                       (unsigned)info->ContextRecord->Ecx, (unsigned)info->ContextRecord->Edx);
                {
                    unsigned int *sp = (unsigned int *)(uintptr_t)info->ContextRecord->Esp;
                    if (!IsBadReadPtr(sp, 32))
                        printf("bp[%d]: args ret=%08x a1=%08x a2=%08x a3=%08x a4=%08x\n",
                               i, sp[0], sp[1], sp[2], sp[3], sp[4]);
                }
                if (i == 0) {
                    unsigned int sc = 0;
                    unsigned int *sp = (unsigned int *)(uintptr_t)info->ContextRecord->Esp;
                    if (!IsBadReadPtr(sp, 16)) sc = sp[1];
                    if (sc && !IsBadReadPtr((void *)(uintptr_t)sc, 0xa0)) {
                        unsigned int *q = (unsigned int *)(uintptr_t)sc;
                        printf("bp[0]: screen=%08x vt=%08x el_begin=%08x el_end=%08x btns=%08x..%08x\n",
                               sc, q[0], q[0x80 / 4], q[0x84 / 4], q[0x50 / 4], q[0x54 / 4]);
                        /* The Win32 host never runs the engine's screen setup,
                           but the stock layout works as long as we do not
                           re-init an already initialised screen.  Kept as a
                           diagnostic only. */
                        if (0 && q[0x40 / 4] == 0) {
                            unsigned int base = q[0] - 0x60c468u;
                            unsigned int client = q[0x4c / 4];
                            if ((base & 0xfffff) == 0 && client &&
                                !IsBadReadPtr((void *)(uintptr_t)client, 0xe8)) {
                                int gw = *(int *)(uintptr_t)(client + 0xc8);
                                int gh = *(int *)(uintptr_t)(client + 0xcc);
                                void (*sinit)(void *, void *, int, int) =
                                    (void (*)(void *, void *, int, int))(uintptr_t)(base + 0x3d3770u);
                                printf("screenfix: _init scr=%08x client=%08x size=%dx%d\n",
                                       sc, client, gw, gh);
                                fflush(stdout);
                                sinit((void *)(uintptr_t)sc, (void *)(uintptr_t)client, gw, gh);
                                printf("screenfix: after wh=%dx%d btns=%08x..%08x\n",
                                       q[0x40 / 4], q[0x44 / 4], q[0x50 / 4], q[0x54 / 4]);
                            }
                        }
                        {
                            unsigned int b0 = q[0x50 / 4], e0 = q[0x54 / 4];
                            unsigned int k, n = (e0 - b0) / 4;
                            if (b0 && e0 > b0 && n <= 8)
                                for (k = 0; k < n; ++k) {
                                    unsigned int bn = ((unsigned int *)b0)[k];
                                    printf("  btn %08x vt %08x flag40=%02x\n", bn,
                                           bn ? *(unsigned int *)bn : 0,
                                           bn ? *(unsigned char *)(bn + 0x40) : 0);
                                }
                        }
                        fflush(stdout);
                    }
                }
                if (i == 3) {
                    unsigned int el = (unsigned)info->ContextRecord->Eax;
                    unsigned int j;
                    printf("bp[3]: element=%08x vtable=%08x\n", el,
                           el && !IsBadReadPtr((void *)(uintptr_t)el, 4) ? *(unsigned int *)(uintptr_t)el : 0);
                    for (j = 0; j < 22 && el; j += 2) {
                        if (IsBadReadPtr((void *)(uintptr_t)(el + j * 4), 8)) break;
                        printf("bp[3]: %02x: %08x %08x\n", j * 4,
                               *(unsigned int *)(uintptr_t)(el + j * 4),
                               *(unsigned int *)(uintptr_t)(el + j * 4 + 4));
                    }
                    fflush(stdout);
                }
                fflush(stdout);
            }
        }
        info->ContextRecord->Dr6 = 0;
        info->ContextRecord->EFlags |= 0x10000; /* resume flag: no re-trigger */
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (g_reports < 16) {
        unsigned int code = info->ExceptionRecord->ExceptionCode;
        unsigned int addr = (unsigned int)(uintptr_t)
            info->ExceptionRecord->ExceptionAddress;
        ninecraft_fatal_note("veh", code, addr,
                             (unsigned int)(uintptr_t)info->ContextRecord->Eip,
                             (unsigned int)(uintptr_t)info->ContextRecord->Esp);
        printf("exception: code=%08x addr=%08x (base+%08x)\n",
               code, addr, addr - g_base);
        {
            /* Version independent: ask the loader which image this is, so the
               same reporting works for 0.1x libraries that have no offsets
               table here. */
            android_Dl_info dl;
            if (android_dladdr((const void *)(uintptr_t)addr, &dl)) {
                printf("exception: image=%s base=%p sym=%s +0x%x\n",
                       dl.dli_fname ? dl.dli_fname : "?",
                       dl.dli_fbase,
                       dl.dli_sname ? dl.dli_sname : "?",
                       (unsigned)((uintptr_t)addr - (uintptr_t)dl.dli_saddr));
            }
            fflush(stdout);
        }
        if (info->ExceptionRecord->NumberParameters >= 2) {
            printf("exception: info0=%08x info1=%08x\n",
                   (unsigned int)info->ExceptionRecord->ExceptionInformation[0],
                   (unsigned int)info->ExceptionRecord->ExceptionInformation[1]);
        }
        if (code != 0xc0000029) {
            printf("exception: base=%08x eip=%08x esp=%08x\n",
                   g_base,
                   (unsigned int)(uintptr_t)info->ContextRecord->Eip,
                   (unsigned int)(uintptr_t)info->ContextRecord->Esp);
            /* Cheap traceback: the engine keeps return addresses on the stack;
               print the ones that point into the engine image so the caller
               chain (and where the stack alignment drifted) can be recovered
               offline with nm. */
            {
                unsigned int sp = (unsigned int)(uintptr_t)info->ContextRecord->Esp;
                unsigned int img = g_base;
                unsigned int img_end = g_base + 0xc00000;
                int k, shown = 0;
                printf("stack: img=%08x+%08x\n", img, img_end - img);
                for (k = 0; k < 640 && shown < 24; k += 4) {
                    unsigned int v = *(unsigned int *)(uintptr_t)(sp + k);
                    if (v > img + 0x1000 && v < img_end) {
                        printf("stack: +%03x -> img+%08x\n", k, v - img);
                        shown++;
                    }
                }
                fflush(stdout);
            }
            fflush(stdout);
            {
                /* Where does the faulting access land, and is the faulting
                   thread's stack actually committed? */
                void *victim = info->ExceptionRecord->NumberParameters >= 2 ?
                    (void *)(uintptr_t)info->ExceptionRecord->ExceptionInformation[1] : NULL;
                MEMORY_BASIC_INFORMATION mbi;
                unsigned int stack_base = 0, stack_limit = 0, teb = 0;
                __asm__ __volatile__("movl %%fs:0x04, %0" : "=r"(stack_base));
                __asm__ __volatile__("movl %%fs:0x08, %0" : "=r"(stack_limit));
                __asm__ __volatile__("movl %%fs:0x18, %0" : "=r"(teb));
                {
                    CONTEXT *cr = info->ContextRecord;
                    unsigned char *ip = (unsigned char *)(uintptr_t)cr->Eip;
                    printf("probe: regs eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x\n",
                           (unsigned)cr->Eax, (unsigned)cr->Ebx, (unsigned)cr->Ecx,
                           (unsigned)cr->Edx, (unsigned)cr->Esi, (unsigned)cr->Edi,
                           (unsigned)cr->Ebp);
                    printf("probe: bytes %02x %02x %02x %02x %02x %02x%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                           ip[0],ip[1],ip[2],ip[3],ip[4],ip[5],ip[6],ip[7],
                           ip[8],ip[9],ip[10],ip[11],ip[12],ip[13],ip[14],ip[15]);
                    /* Object dumps: the crash usually lives inside a struct whose
                       pointer is still in a register.  Reading is best effort. */
                    {
                        unsigned int ptrs[2]; int k;
                        ptrs[0] = (unsigned)cr->Esi;
                        ptrs[1] = (unsigned)cr->Edi;
                        for (k = 0; k < 2; ++k) {
                            unsigned int p = ptrs[k], j;
                            if (p < 0x10000u) continue;
                            printf("probe: obj[%s]=%08x:", k ? "edi" : "esi", p);
                            for (j = 0; j < 16; ++j) {
                                unsigned int v;
                                if (!VirtualQuery((void *)(uintptr_t)(p + j * 4), &mbi, sizeof(mbi)) ||
                                    mbi.State != MEM_COMMIT ||
                                    (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
                                    printf(" xx"); continue;
                                }
                                v = *(unsigned int *)(uintptr_t)(p + j * 4);
                                printf(" %08x", v);
                            }
                            printf("\n");
                        }
                    }
                    fflush(stdout);
                }                printf("probe: tid=%lu victim=%08x esp=%08x stack=[%08x,%08x)\n",
                       GetCurrentThreadId(), (unsigned int)(uintptr_t)victim,
                       (unsigned int)(uintptr_t)info->ContextRecord->Esp,
                       stack_limit, stack_base);
                if (VirtualQuery(info->ContextRecord->Esp ? (void *)(uintptr_t)info->ContextRecord->Esp
                                                          : (void *)1, &mbi, sizeof(mbi))) {
                    printf("probe: esp page state=%x type=%x protect=%x base=%08x size=%x\n",
                           (unsigned)mbi.State, (unsigned)mbi.Type, (unsigned)mbi.Protect,
                           (unsigned)(uintptr_t)mbi.BaseAddress, (unsigned)mbi.RegionSize);
                }
                {
                    extern volatile unsigned int g_stack_low, g_stack_high;
                    MEMORY_BASIC_INFORMATION sm;
                    if (VirtualQuery(info->ContextRecord->Esp, &sm, sizeof(sm))) {
                        unsigned int ab = (unsigned int)(uintptr_t)sm.AllocationBase;
                        unsigned int esp = (unsigned int)(uintptr_t)info->ContextRecord->Esp;
                        printf("probe: espalloc=%08x used=%u KB type=%x  guard=[%08x,%08x)\n",
                               ab, (esp - ab) / 1024, (unsigned)sm.Type,
                               g_stack_low, g_stack_high);
                        if (esp - ab < 0x2000u) {
                            printf("probe: >>> STACK EXHAUSTION on this thread <<<\n");
                        }
                    }
                    fflush(stdout);
                }
                if (victim && VirtualQuery(victim, &mbi, sizeof(mbi))) {
                    printf("probe: victim page state=%x type=%x protect=%x base=%08x size=%x\n",
                           (unsigned)mbi.State, (unsigned)mbi.Type, (unsigned)mbi.Protect,
                           (unsigned)(uintptr_t)mbi.BaseAddress, (unsigned)mbi.RegionSize);
                }
                fflush(stdout);
            }
            { extern void gl_guard_dump(void); gl_guard_dump(); }
            dump_module(addr);
            fflush(stdout);
            /* Never let the reporter itself fault: a crashing thread's stack
               may be the very thing that is gone. */
            if (info->ContextRecord &&
                !IsBadReadPtr((void *)(uintptr_t)info->ContextRecord->Esp, 64 * 4)) {
                dump_stack(info);
            } else {
                printf("stackdump: unreadable esp %08x\n",
                       (unsigned int)(uintptr_t)(info->ContextRecord ? info->ContextRecord->Esp : 0));
                fflush(stdout);
            }
        }
        fflush(stdout);
        g_reports++;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Localization::get spins on a "language table ready" pointer with
   sched_yield() until a background loader fills it.  If the loader never runs
   the whole UI deadlocks, so turn the guard into an unconditional forward
   jump: a missing table then simply resolves the key to itself. */
static void patch_language_guard(unsigned int base) {
    unsigned char *p = (unsigned char *)(uintptr_t)(base + 0x56d202u);
    DWORD old;
    if (VirtualProtect(p, 2, PAGE_EXECUTE_READWRITE, &old)) {
        if (p[0] == 0x75) {
            p[0] = 0xeb;  /* jne -> jmp over the sched_yield() wait loop */
        }
        VirtualProtect(p, 2, old, &old);
        FlushInstructionCache(GetCurrentProcess(), p, 2);
        printf("probe: language guard patched at %08x\n",
               (unsigned)(base + 0x56d202u));
    }
}

/* The Android build hard-hides the "play with touch screen" toggle: the very
   first thing Options::hideOption() does is compare the requested option with
   Options::Option::USE_TOUCHSCREEN and report it as hidden.  Dropping that
   early-out leaves only the ordinary "hidden by the current screen" list, so
   the row shows up again and its observer (MinecraftClient, registered in
   initOptionObservers) can switch the input mode. */
static void patch_touch_option_guard(unsigned int base) {
    unsigned char *p = (unsigned char *)(uintptr_t)(base + 0x3f657bu);
    DWORD old;
    if (!VirtualProtect(p, 2, PAGE_EXECUTE_READWRITE, &old))
        return;
    if (p[0] == 0x74) {
        p[0] = 0x90;  /* je -> nop (the two-byte branch becomes a no-op) */
        p[1] = 0x90;
    }
    VirtualProtect(p, 2, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 2);
    printf("probe: touch option guard patched at %08x\n",
           (unsigned)(base + 0x3f657bu));
}

/* The engine ships both interfaces: ScreenChooser asks
   AppPlatform::getEdition() which one to build, and that function is nothing
   but "construct a std::string from this literal".  In 0.14.3 the literal for
   the pocket UI lives at base+0x88d2fe and the win10 one at base+0x88d2d8, so
   rewriting the five characters in place (NUL-padded to the same size) flips
   the whole game to the Windows 10 JSON UI without touching a single
   instruction. */
/* Edition string flipper used by the "以轻触方式游戏" switch: desktop mode makes
   the client report itself as the Windows 10 edition, touch mode puts the
   pocket edition string back.  The literal lives in the .so's rodata, so this
   is a plain in-place write behind VirtualProtect both ways round. */
/* The "pocket" edition literal is an ordinary rodata string, but the offset
   that holds it moves between releases (0.14.3: 0x88d2fe) and 0.13.2 has no
   such literal at all - its edition is an enum, and 0x88d2fe lands inside
   .eh_frame there.  Writing or comparing that address unchecked is what killed
   the 0.13.2 build right after "entering main loop" (strcmp reading
   0x0088d2fe when the library base had not been recorded yet).  So probe the
   known offsets and accept only one whose bytes really read "pocket"; when no
   candidate matches, the edition switch becomes a no-op instead of guessing. */
static char *g_edition_lit;
static int g_edition_probe_done;

static int nc_range_readable(unsigned int addr, unsigned len) {
    MEMORY_BASIC_INFORMATION mbi;
    if (!addr) return 0;
    if (!VirtualQuery((LPCVOID)(uintptr_t)addr, &mbi, sizeof(mbi))) return 0;
    if (mbi.State != MEM_COMMIT) return 0;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return 0;
    return ((unsigned)(uintptr_t)mbi.BaseAddress) + (unsigned)mbi.RegionSize >= addr + len;
}

static char *nc_edition_literal(unsigned int base) {
    static const unsigned offs[] = {
        0x88d2feu, 0x82f84cu, 0x838759u, 0x83f522u, 0x174366bu, 0x17463ebu
    };
    if (g_edition_probe_done) return g_edition_lit;
    if (!base) return NULL;
    g_edition_probe_done = 1;
    for (unsigned i = 0; i < sizeof(offs) / sizeof(offs[0]); i++) {
        unsigned a = base + offs[i];
        if (!nc_range_readable(a, 8)) continue;
        if (!memcmp((void *)(uintptr_t)a, "pocket", 6) && ((char *)(uintptr_t)a)[6] == 0) {
            g_edition_lit = (char *)(uintptr_t)a;
            return g_edition_lit;
        }
    }
    printf("probe: edition literal not found (this build has no pocket string)\n");
    return NULL;
}

void ninecraft_set_edition(int win10) {
    const char *want = win10 ? "win10" : "pocket";
    char *p = nc_edition_literal(g_lang_base);
    DWORD old;
    if (!p) return;
    if (!strcmp(p, want)) return;
    if (!VirtualProtect(p, 7, PAGE_EXECUTE_READWRITE, &old)) return;
    memset(p, 0, 7);
    memcpy(p, want, strlen(want));
    VirtualProtect(p, 7, old, &old);
    printf("probe: edition -> %s\n", p);
    fflush(stdout);
}

static void patch_edition_win10(unsigned int base) {
    char *p = nc_edition_literal(base);
    DWORD old;
    if (!p) return;
    if (!strcmp(p, "win10")) return;
    if (!VirtualProtect(p, 7, PAGE_EXECUTE_READWRITE, &old))
        return;
    memcpy(p, "win10\0\0", 7);
    VirtualProtect(p, 7, old, &old);
    printf("probe: edition -> %s\n", p);
}

/* AppPlatform::getPlatformType() @0x4e1830 is just `mov $1,%eax; ret` on this
   0.14.3 build - "1" means the pocket screen type, and every UI decision
   (ScreenChooser's screen type, whether the metadata driven JSON screens are
   used at all) keys off it.  getEdition() alone only renames the platform, so
   the start screen looked like Win10 while every other screen stayed pocket:
   this constant is the second half of the recipe.  Returning 0 selects the
   Win10 screen type. */
static void patch_platform_type_win10(unsigned int base) {
    unsigned char *p = (unsigned char *)(uintptr_t)(base + 0x4e1830u);
    DWORD old;
    if (p[0] != 0xb8 || p[1] != 0x01 || p[5] != 0xc3) {
        printf("probe: platform type prologue unexpected (%02x %02x .. %02x)\n",
               p[0], p[1], p[5]);
        return;
    }
    if (!VirtualProtect(p, 6, PAGE_EXECUTE_READWRITE, &old))
        return;
    p[1] = 0x00;  /* mov $1,%eax -> mov $0,%eax */
    VirtualProtect(p, 6, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, 6);
    printf("probe: platform type -> win10 (0)\n");
}

/* The recipe from the Bilibili write-up (MCPE 0.14, "修改so文件实现win10UI"):
   1. AppPlatform::getEdition() must say "win10"  -> the title screen.
   2. AppPlatform_android::getScreenType() must return 0 (Win10) instead of 1
      (pocket).  Renaming the edition alone only changes the start screen.
   3. AppPlatform::useMetadataDrivenScreens() must return true, otherwise the
      engine keeps drawing the hand-rolled pocket screens and the ui/*.json set
      that ships next to the .so is never read.

   (2) alone is what earlier attempts got wrong: patching getPlatformType()
   instead also flips resource paths and input plumbing, which is why that
   experiment produced a black window.  These two patches only touch the screen
   selector and the UI backend switch. */
static void dump_vt_slots(unsigned int base, unsigned int want, const char *tag) {
    unsigned int off;
    for (off = 0x1000u; off + 4 < 0xb00000u; off += 4) {
        if (IsBadReadPtr((const void *)(uintptr_t)(base + off), 4)) continue;
        unsigned int v = *(unsigned int *)(uintptr_t)(base + off);
        if (v == base + want) {
            printf("probe: vt %s slot at +0x%x  [%08x %08x %08x >%08x< %08x %08x %08x]\n",
                   tag, off,
                   *(unsigned int *)(uintptr_t)(base + off - 16),
                   *(unsigned int *)(uintptr_t)(base + off - 12),
                   *(unsigned int *)(uintptr_t)(base + off - 8),
                   v,
                   *(unsigned int *)(uintptr_t)(base + off + 4),
                   *(unsigned int *)(uintptr_t)(base + off + 8),
                   *(unsigned int *)(uintptr_t)(base + off + 12));
            break;
        }
    }
    printf("probe: vt %s scan done (last off +0x%x)\n", tag, off);
}

static void patch_win10_ui(unsigned int base) {
    unsigned char *st = (unsigned char *)(uintptr_t)(base + 0x2a2f40u); /* android::getScreenType */
    unsigned char *bs = (unsigned char *)(uintptr_t)(base + 0x4e1840u); /* AppPlatform::getScreenType */
    unsigned char *sc = (unsigned char *)(uintptr_t)(base + 0x3c9460u); /* ScreenChooser::getScreenType */
    unsigned char *md = (unsigned char *)(uintptr_t)(base + 0x4e1800u); /* useMetadataDrivenScreens */
    DWORD old;
    if (st[0] == 0xb8 && st[1] == 0x01 && st[5] == 0xc3) {
        if (VirtualProtect(st, 6, PAGE_EXECUTE_READWRITE, &old)) {
            st[0] = 0x31; st[1] = 0xc0; st[2] = 0xc3;   /* xor eax,eax ; ret */
            VirtualProtect(st, 6, old, &old);
            FlushInstructionCache(GetCurrentProcess(), st, 6);
            printf("probe: screen type -> win10 (0)\n");
        }
    } else {
        printf("probe: screen type prologue unexpected (%02x %02x .. %02x)\n",
               st[0], st[1], st[5]);
    }
    /* Some call sites (MinecraftClient::init building the ScreenChooser, for
       instance) go through the base implementation or read the cached member
       back out of the chooser, so cover all three. */
    if (bs[0] != 0x31) {
        if (VirtualProtect(bs, 3, PAGE_EXECUTE_READWRITE, &old)) {
            bs[0] = 0x31; bs[1] = 0xc0; bs[2] = 0xc3;
            VirtualProtect(bs, 3, old, &old);
            FlushInstructionCache(GetCurrentProcess(), bs, 3);
            printf("probe: base screen type -> win10 (0)\n");
        }
    }
    if (sc[0] != 0x31) {
        if (VirtualProtect(sc, 3, PAGE_EXECUTE_READWRITE, &old)) {
            sc[0] = 0x31; sc[1] = 0xc0; sc[2] = 0xc3;
            VirtualProtect(sc, 3, old, &old);
            FlushInstructionCache(GetCurrentProcess(), sc, 3);
            printf("probe: chooser screen type -> win10 (0)\n");
        }
    }
    if (md[0] == 0x31 && md[1] == 0xc0 && md[2] == 0xc3) {
        if (VirtualProtect(md, 6, PAGE_EXECUTE_READWRITE, &old)) {
            md[0] = 0xb8; md[1] = 0x01; md[2] = 0x00; md[3] = 0x00; md[4] = 0x00;
            md[5] = 0xc3;                 /* mov $1,%eax ; ret */
            VirtualProtect(md, 6, old, &old);
            FlushInstructionCache(GetCurrentProcess(), md, 6);
            printf("probe: metadata driven screens -> on\n");
        }
    } else {
        printf("probe: useMetadataDrivenScreens prologue unexpected (%02x %02x %02x)\n",
               md[0], md[1], md[2]);
    }
    fflush(stdout);
}

void ninecraft_install_diag_veh(void) {
    static int done;
    if (done) return;
    done = 1;
    AddVectoredExceptionHandler(1, ninecraft_probe_veh);
    puts("probe: diag veh installed");
}

void ninecraft_probe_patch_all(void *handle) {
    void *anchor = android_dlsym(handle, "_ZN4I18n13loadLanguagesEv");
    if (getenv("NINE_NOPATCH")) {
        puts("probe: all 0.14.x patches disabled (NINE_NOPATCH)");
        return;
    }
    if (!anchor) {
        puts("probe: anchor symbol missing, skipping patching");
        return;
    }
    unsigned int base = (unsigned int)(uintptr_t)anchor - OFF_LOAD_LANGUAGES;
    printf("probe: libminecraftpe base = %08x\n", base);
    g_base = base;
    printf("probe: sse alignment relax patched %d sites\n", getenv("NINE_SKIP_SSE") ? 0 : sse_relax(base));
    if (getenv("NINE_PANEFIX")) {
        /* Diagnostic: force-align the ScrollingPane::render call sites.  Not
           needed now that misaligned SSE is emulated in the VEH, but handy
           when comparing behaviour. */
        static const unsigned int pane_sites[] = {
            0x32a826u, 0x32a990u, 0x32aa20u, 0x32aab0u, 0x32ab45u
        };
        unsigned int i;
        real_scroll_render = (void *)(uintptr_t)(base + 0x329e80u);
        for (i = 0; i < sizeof(pane_sites) / sizeof(pane_sites[0]); i++)
            hook_call_site(base, pane_sites[i], (void *)nc_scroll_render_hook);
    }
    AddVectoredExceptionHandler(1, ninecraft_probe_veh);
    if (getenv("NINE_SAMPLE")) ninecraft_sampler_start();
    {
        unsigned int gp = *(unsigned int *)(uintptr_t)(base + 0xa7e27c);
        printf("diag: global string data ptr = %08x\n", gp);
        if (gp) {
            unsigned int rep = *(unsigned int *)(uintptr_t)(gp - 12);
            unsigned int len = *(unsigned int *)(uintptr_t)(gp - 8);
            printf("diag: rep len=%u cap=%u\n", len, rep);
        }
    }

    {
        /* I18n keeps its loaded localizations in a std::vector reached through
           [ebx-0x1874]; ebx is the GOT base (base+0xa798a8). */
        unsigned int vec = *(unsigned int *)(uintptr_t)(base + 0xa78034);
        printf("diag: i18n vector obj = %08x\n", vec);
        if (vec) {
            printf("diag: i18n begin=%08x end=%08x count=%d\n",
                   *(unsigned int *)(uintptr_t)vec,
                   *(unsigned int *)(uintptr_t)(vec + 4),
                   (int)((*(unsigned int *)(uintptr_t)(vec + 4) -
                          *(unsigned int *)(uintptr_t)vec) / 4));
        }
    }

    real_parse = (int (*)(void *, void *, void *, int))(uintptr_t)(base + 0x355b30);
    real_value_size = (int (*)(void *))(uintptr_t)(base + 0x2c1040);
    if (!getenv("NINE_SKIP_JSONPROBE")) {
        patch_call_rel32(base, 0x2a027c, (void *)probe_json_parse);
        patch_call_rel32(base, 0x2a0284, (void *)probe_value_size);
    }

    /* Realign the stack for the one SSE-on-stack heavy routine in world load. */
    g_update_light_ramp = (void *)(uintptr_t)(base + 0x776db0);
    /* No entry shim: patch_entry + call-into-itself recursed forever (the
       original entry was replaced by the jump, so the shim called itself until
       the stack died).  Misaligned SSE inside the function is handled by the
       instruction emulation in the vectored handler instead. */
    if (getenv("NINE_LIGHTRAMP_SHIM"))
        replace_entry(base, 0x776db0, (void *)update_light_ramp_shim);
    g_lang_base = base;
    patch_keyboard_height(base);
    replace_entry(base, 0x5310d0, (void *)modern_get_locale_for);
    patch_language_guard(base);
    patch_touch_option_guard(base);
    if (!getenv("NINE_NO_WIN10UI"))
        patch_edition_win10(base);
    /* Screen-type switch: verified harmful on this build.  With any of the
       three screen type functions forced to Win10 the menus still draw the
       exact same pocket layout, but pointer clicks stop being routed to the
       buttons at all, so it stays behind an explicit opt-in for experiments.
       The visible UI comes from assets/ui/*.json, not from this switch. */
    if (getenv("NINE_WIN10SCREEN")) {
        patch_win10_ui(base);
        if (getenv("NINE_VTDUMP")) {
            dump_vt_slots(base, 0x4e1840u, "getScreenType(base)");
            dump_vt_slots(base, 0x2a2f40u, "getScreenType(android)");
            dump_vt_slots(base, 0x4e1830u, "getPlatformType");
            dump_vt_slots(base, 0x4e1800u, "useMetadataDriven");
            dump_vt_slots(base, 0x4e3220u, "getEdition");
        }
    }
    /* Make the "play with touch" switch mean something (see input_mode_shim). */
    if (!getenv("NINE_NOIMSHIM")) replace_entry(base, 0x27a680, (void *)input_mode_shim);
    if (getenv("NINE_NOTOUCH"))
        replace_entry(base, 0x2a2e10, (void *)app_use_touchscreen_shim);
    /* Sound: 0.14's SoundSystemFMOD talks to libfmod.so, which runs on our
       OpenSL ES shim (sles.c) and ends up in the SDL audio engine.  Only fall
       back to the "pretend it worked" no-ops when that path is disabled. */
    if (getenv("NINE_NOSOUND")) {
        replace_entry(base, 0x275a60, (void *)modern_noop_true);
        replace_entry(base, 0x275880, (void *)modern_noop_true);
    }
    /* The store stack talks to a JVM that does not exist here: JavaEnv's
       constructor dereferences a null JavaVM.  Nothing in the single player
       flow needs the store, so the initialisers become no-ops. */
    replace_entry(base, 0x2c7730, (void *)modern_java_env_ctor);
    /* Telemetry builds an HTTPRequest, which needs JNI class handles. */
    replace_entry(base, 0x574c70, (void *)modern_noop_zero);
    /* GameStore is built on top of the (missing) store stack; every entry
       point that walks the store list now reports "no store". */
    replace_entry(base, 0x546450, (void *)modern_noop_zero);  /* isAvailable */
    replace_entry(base, 0x546460, (void *)modern_noop_true);  /* isGameLicensed */
    replace_entry(base, 0x5464b0, (void *)ret_empty_string_pop1);  /* getStoreId (ret 4) */
    replace_entry(base, 0x5464e0, (void *)modern_noop_zero);  /* queryProducts */
    replace_entry(base, 0x546620, (void *)modern_noop_zero);  /* purchase */
    replace_entry(base, 0x546750, (void *)modern_noop_zero);  /* purchaseGame */
    replace_entry(base, 0x546860, (void *)modern_noop_zero);  /* allowsQueryPurchasesOnStartup */
    replace_entry(base, 0x5468b0, (void *)modern_noop_zero);  /* isTrial */
    replace_entry(base, 0x4e1940, (void *)modern_noop_zero);  /* onStoreInitialized */
    replace_entry(base, 0x57f2b0, (void *)modern_noop_zero);  /* queryPurchases */
    replace_entry(base, 0x5461a0, (void *)modern_noop_zero);  /* registerListener */
    replace_entry(base, 0x5468d0, (void *)modern_noop_zero);   /* registerLicenseChangeCallback */
    replace_entry(base, 0x53f070, (void *)AppPlatform_linux$loadImage);
    replace_entry(base, 0x593940, (void *)AppPlatform_linux$emptyString);  /* NetworkStatistics::getVerboseInfo */
    /* RakNet is deliberately never started on this platform (see the
       _startupIfNeeded stub below), so RakPeer has an empty socket list and
       RakPeer::Ping() would index socketList[-1] and fault.  Refuse the ping
       instead: callers treat a false result as "no reply". */
    replace_entry(base, 0x833430, (void *)modern_noop_zero);             /* RakNet::RakPeer::Ping */
    replace_entry(base, 0x57a0d0, (void *)modern_noop_zero);            /* RakNetInstance::runEvents */
    replace_entry(base, 0x57aa60, (void *)modern_noop_zero);            /* NetworkHandler::runEvents */
    replace_entry(base, 0x537920, (void *)modern_noop_zero);            /* RakNetInstance::_startupIfNeeded */
    replace_entry(base, 0x2c67d0, (void *)ret_app_id_pop1);  /* getApplicationId (ret 4) */
    replace_entry(base, 0x2c5a50, (void *)ret_device_id_pop1);        /* getDeviceId (ret 4) */
    replace_entry(base, 0x2c41d0, (void *)modern_jvm_attacher_ctor);  /* JVMAttacher::JVMAttacher */
    replace_entry(base, 0x2c4140, (void *)modern_noop_zero);            /* JVMAttacher::forceDetach */  /* non-virtual AppPlatform::loadImage */
    replace_entry(base, 0x2cb080, (void *)modern_noop_zero_pop1);   /* StoreFactory::createStores (ret 4) */
    replace_entry(base, 0x2c95f0, (void *)modern_noop_zero);
    replace_entry(base, 0x2c9810, (void *)modern_noop_zero);

    int installed = 0;
    for (unsigned int i = 0; INSTALL_PROBES && i < sizeof(probes) / sizeof(probes[0]); i++) {
#if SKIP_I18N
        if (probes[i].offset == OFF_LOAD_LANGUAGES) continue;
#endif
        installed += patch_one(base, &probes[i]);
    }
    printf("probe: %d/%d patches installed\n", installed, (int)(sizeof(probes) / sizeof(probes[0])));
#if SKIP_I18N
    installed += patch_skip_i18n(base);
#endif
    /* Call-site instrumentation rewrites real call instructions and the string
       assign shim intercepts every std::string assignment in the engine. Both
       are diagnostics only: they cost a lot and can corrupt argument registers
       on hot paths (job queue, terrain generation). Off unless NINE_DIAG=1. */
    if (getenv("NINE_DIAG")) {
        int hooked = 0;
        for (unsigned int i = 0; i < sizeof(callsites) / sizeof(callsites[0]); i++) {
            hooked += patch_callsite(base, &callsites[i]);
        }
        printf("probe: %d/%d call sites hooked\n", hooked, (int)(sizeof(callsites) / sizeof(callsites[0])));
        ninecraft_probe_install_string_hook();
        printf("probe: string assign hook installed\n");
    } else {
        printf("probe: call-site instrumentation disabled (set NINE_DIAG=1 to enable)\n");
    }
    fflush(stdout);
}

/* ---- diagnostic: replace gnustl _ZNSs6assignERKSs with a logging shim ---- */
typedef struct { unsigned int length; unsigned int capacity; int refcount; } srep_t;

static int ss_assign_calls = 0;

static void ninecraft_ss_assign_shim(void **this_, void **src) {
    ss_assign_calls++;
    char *sd = (char *)(uintptr_t)*src;
    char *td = (char *)(uintptr_t)*this_;
    if (ss_assign_calls <= 4) {
        printf("hook assign[%d] this=%08x srcdata=%08x td=%08x\n",
               ss_assign_calls, (unsigned)(uintptr_t)this_, (unsigned)(uintptr_t)sd,
               (unsigned)(uintptr_t)td);
        fflush(stdout);
    }
    if (!sd) {
        return;
    }
    if (td == sd) {
        return;
    }
    srep_t *rep = (srep_t *)(uintptr_t)(sd - sizeof(srep_t));
    rep->refcount++;
    *this_ = (void *)(uintptr_t)sd;
}

void ninecraft_probe_install_string_hook(void) {
    add_custom_hook((char *)"_ZNSs6assignERKSs", (void *)ninecraft_ss_assign_shim);
}

/* Print a live stack window with module attribution, for call sites that
   detect a bad pointer before it faults. */
void ninecraft_debug_stack(const char *tag);

void ninecraft_debug_stack(const char *tag) {
    unsigned int *sp;
    unsigned int exe = (unsigned int)(uintptr_t)GetModuleHandleA(NULL);
    int i;
    __asm__ volatile("mov %%esp, %0" : "=r"(sp));
    printf("stack(%s): esp=%08x exe=%08x so=%08x\n", tag ? tag : "?",
           (unsigned int)(uintptr_t)sp, exe, g_base);
    for (i = 2; i < 40; ++i) {
        unsigned int v = sp[i];
        if (v >= g_base && v < g_base + 0xc00000) {
            printf("  [%02d] %08x  so+%08x\n", i, v, v - g_base);
        } else if (v >= exe && v < exe + 0x400000) {
            printf("  [%02d] %08x  exe+%08x\n", i, v, v - exe);
        }
    }
    fflush(stdout);
}

/* ---------------------------------------------------------------------------
   Diagnose (and survive) a stack protector trip.  mingw-w64's runtime raises a
   security fast-fail here, which is invisible to a vectored handler and kills
   the process with STATUS_STACK_BUFFER_OVERRUN.  Report the caller and the
   engine return addresses instead so the overflowing frame can be identified.
--------------------------------------------------------------------------- */
void __stack_chk_fail(void) {
    void *r0 = __builtin_return_address(0);
    unsigned int sp;
    int k;
    printf("stackprot: canary failure, caller=%p (so+%x)\n", r0,
           r0 ? (unsigned)((uintptr_t)r0 - (uintptr_t)g_base) : 0u);
    __asm__ __volatile__("movl %%esp, %0" : "=r"(sp));
    for (k = 0; k < 160; k++) {
        unsigned int v;
        if (IsBadReadPtr((void *)(uintptr_t)(sp + k * 4), 4)) break;
        v = *(unsigned int *)(uintptr_t)(sp + k * 4);
        if (v >= g_base && v < g_base + 0xc00000u)
            printf("stackprot: +%03x -> so+%06x\n", k * 4, v - g_base);
    }
    fflush(stdout);
    ExitProcess(0xC0000409u);
}




/* Exposed so main.c can reach the current client without duplicating the lookup. */
void *ninecraft_client(void) { return g_client_for_query; }


/* Jump the way the touch layout does: the engine's MoveInput holds the jumping
   flag the player's own tick reads, so setting it every frame while the key is
   down is exactly a held jump button.  (Player::jumpFromGround only acts on a
   fresh press and is reset inside the same tick.) */
int ninecraft_set_jumping(int on) {
    void *client = g_client_for_query, *inp, *mv;
    if (!client || !g_lang_base) return -1;
    inp = *(void **)((char *)client + 0x124);
    if (!inp) return -2;
    mv = *(void **)((char *)inp + 0x14);
    if (!mv) return -3;
    ((void (*)(void *, int))(uintptr_t)(g_lang_base + 0x38ed00))(mv, on ? 1 : 0);
    return 0;
}