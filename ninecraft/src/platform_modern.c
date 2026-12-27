/*
    Modern (0.13+) AppPlatform binding.

    From 0.13 on the game reaches its platform through AppPlatform::getInstance()
    and MinecraftClient::init() calls several of its virtual methods before any
    Ninecraft-written vtable could be installed.  Instead of hand-writing a
    vtable table per version (the layout changes every release), we clone the
    library's own AppPlatform_android vtable at runtime and then swap the slots
    that the Android build implements through JNI with Ninecraft's Linux
    implementations.  Slot identification is by function symbol, not by index,
    so it keeps working across 0.13 - 0.16.
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <windows.h>

#include <ancmp/android_dlfcn.h>
#include <ninecraft/AppPlatform_linux.h>
#include <ninecraft/platform_modern.h>
#include <ninecraft/version_ids.h>

extern int version_id;

#define PLATFORM_VTABLE_SLOTS 128

void nc_hook(void *handle, const char *name, void *impl, int argc);

/* callee-pop thunks for every slot we install (see abi_fix.h) */


void **ninecraft_mSingleton_slot = NULL;
void *ninecraft_modern_vtable = NULL;
static void *modern_vtable_store[PLATFORM_VTABLE_SLOTS];
/* Normally a private copy, so a slot can be redirected without touching the
   library's read-only data.  0.16 is patched in place instead: its vtable is
   indexed by the engine itself in places we do not control (AppPlatform::
   singleton() hands out the same class), and a copy that stops early at a
   pure slot silently turns every later slot into a stub. */
static void **modern_vtable = modern_vtable_store;

static int ninecraft_null_virtual(void) {
    static int warned = 0;
    if (!warned) {
        warned = 1;
        puts("platform: NULL virtual slot called by the engine");
        fflush(stdout);
    }
    return 0;
}

/* ---- telemetry HTTP (0.12 - 0.13 line) --------------------------------
   Starting a level posts a "user started a game" analytics event.  The request
   object HTTPRequestInternalAndroid is built on JNI: its constructor takes a
   JVMAttacher, reads JVMAttacher::getEnv() and immediately dereferences it
   (`mov (%esi),%edx`).  There is no VM here, so getEnv answered NULL and the
   process died inside the constructor (0.13.2: fault at so+0x22d98c reached
   from so+0x35a1dc, caller Social::Telemetry::HttpEventLogger::sendEvent).
   The event is pure analytics, so the transport is left inert: the impl object
   is zeroed, keeps the owning request, and send/abort do nothing.  The only
   virtual call left on it is the destructor, whose slot is a `ret $4` stub. */
static void __attribute__((naked)) nc_inert_pop4(void) {
    __asm__ __volatile__("ret $4");
}
static void *nc_inert_vtbl[8] = {
    (void *)nc_inert_pop4, (void *)nc_inert_pop4, (void *)nc_inert_pop4, (void *)nc_inert_pop4,
    (void *)nc_inert_pop4, (void *)nc_inert_pop4, (void *)nc_inert_pop4, (void *)nc_inert_pop4
};

static void *nc_http_internal_ctor(void *self, void *owner) {
    memset(self, 0, 12);
    *(void **)((char *)self + 8) = owner;
    *(void **)self = (void *)nc_inert_vtbl;
    return self;
}
static void *nc_http_internal_send(void *self) { (void)self; return NULL; }
static void *nc_http_internal_abort(void *self) { (void)self; return NULL; }

typedef struct {
    const char *android_symbol;
    void *linux_impl;
} slot_override_t;

/* getSystemRegion() in AppPlatform_android is a one-liner returning a member
   std::string at this+0x98.  Our fake platform object has no such member, so the
   slot has to be redirected at a string we own.  The object is laid out the way
   gnustl lays out a COW std::string: a single pointer to the character data, and
   the bookkeeping lives 12 bytes before it (length, capacity, refcount).  The
   refcount starts huge so no dispose path ever frees this static buffer. */
/* The rep header MUST sit immediately before the character data: gnustl reads
   length/capacity/refcount at data-12.  Keeping the header in a separate static
   array (as this used to) meant the engine read whatever unrelated .bss global
   happened to precede the characters, turned that garbage into a length, and
   memcpy'd megabytes out of .bss inside Json::Value::Value(std::string const&).
   One structure keeps the three header words physically in front of the text. */
static struct {
    unsigned length;
    unsigned capacity;
    unsigned refcount;
    char data[8];
} region_str;

static void region_string_init(void) {
    if (*(char **)&region_str == NULL) {
        return;
    }
    region_str.length = 2;          /* "US" */
    region_str.capacity = 2;
    region_str.refcount = 0xffffffffu;  /* libstdc++ "leaked forever" sentinel */
    region_str.data[0] = 'U';
    region_str.data[1] = 'S';
    region_str.data[2] = '\0';
}

static char **region_string_slot(void) {
    /* the slot is a static holder for the std::string's single pointer */
    static char *slot;
    return &slot;
}

/* Returns a pointer to a gnustl string holding the region.  The real body pops
   its `this`, so the replacement must too; see ninecraft_dummy_region(). */
extern void *ninecraft_dummy_region(void *self);

static void *modern_get_system_region(void *self) {
    return ninecraft_dummy_region(self);
}

/* Some getters are not exported, so they cannot be found by symbol.  They are
   one-instruction stubs of the shape "mov eax,[esp+4]; add eax,<off>; ret";
   we identify them by the constant they add, which keeps this stable across
   0.13 - 0.16. */
static int patch_member_getter(int member_off, void *impl) {
    unsigned char *code;
    int patched = 0;
    for (int i = 0; i < PLATFORM_VTABLE_SLOTS; i++) {
        if (!modern_vtable[i]) {
            continue;
        }
        code = (unsigned char *)(uintptr_t)modern_vtable[i];
        if (code[0] == 0x8b && code[1] == 0x44 && code[2] == 0x24 && code[3] == 0x04 &&
            code[4] == 0x05 && *(int *)(uintptr_t)(code + 5) == member_off &&
            code[9] == 0xc3) {
            modern_vtable[i] = impl;
            patched++;
        }
    }
    printf("  platform: member+0x%x getter -> %d slot(s)\n", member_off, patched);
    return patched;
}

extern void *nc_thunk_make_named(void *impl, int argc, unsigned pop, const char *name);
extern unsigned nc_pop_for(const char *sym);

/* Replace one virtual slot.  The installed pointer must return to the engine
   having removed as many argument bytes as the real body did, and 0.12-0.16 mix
   `ret $4` with plain `ret`, so route it through a generated trampoline. */
static void patch_slot(void *handle, const char *sym, void *impl, int argc) {
    void *target = android_dlsym(handle, sym);
    void *thunk;
    int patched = 0;
    if (!target) {
        printf("  platform: no %s in library\n", sym);
        return;
    }
    thunk = nc_thunk_make_named(impl, argc, nc_pop_for(sym), sym);
    if (!thunk) {
        printf("  platform: no thunk for %s\n", sym);
        return;
    }
    for (int i = 0; i < PLATFORM_VTABLE_SLOTS; i++) {
        if (modern_vtable[i] == target) {
            modern_vtable[i] = thunk;
            patched++;
        }
    }
    if (!patched) {
        printf("  platform: %s not found in vtable\n", sym);
    }
}

/* 0.16 ships two platform classes side by side - AppPlatform_android and the
   JNI bridge "AppPlatform_android2" that the engine actually instantiates - and
   their tables are only partly compatible.  Adopting the wrong one makes every
   virtual call land one class-layer off: the first symptom is a jump into heap
   from Options::_initDefaultValues (MinecraftOptionValue::getRenderDistanceLevels
   calls the memory slot, which is a *different* method in the other table).
   Pick the table that actually holds the JNI class's own methods. */
static void **platform_vtable_pick(void *handle) {
    static const char *candidates[] = {
        "_ZTV21AppPlatform_android23",
        "_ZTV21AppPlatform_android2",
        "_ZTV19AppPlatform_android",
        "_ZTV11AppPlatform_android",
        "_ZTV11AppPlatform",
        NULL
    };
    static const char *probe[] = {
        "_ZN21AppPlatform_android2315getAssetManagerEv",
        "_ZN21AppPlatform_android2313readAssetFileERKSs",
        "_ZN19AppPlatform_android22getExternalStoragePathEv",
        "_ZN19AppPlatform_android14getScreenWidthEv",
        "_ZN19AppPlatform_android18getAvailableMemoryEv",
        NULL
    };
    void **best = NULL;
    int best_score = 0;
    for (int c = 0; candidates[c]; c++) {
        void **vt = (void **)android_dlsym(handle, candidates[c]);
        int score = 0;
        if (!vt) continue;
        for (int p = 0; probe[p]; p++) {
            void *fn = android_dlsym(handle, probe[p]);
            if (!fn) continue;
            for (int i = 0; i < PLATFORM_VTABLE_SLOTS; i++) {
                if (vt[2 + i] == fn) { score++; break; }
            }
        }
        if (!best) { best = vt; best_score = score; }
        else if (score > best_score) { best = vt; best_score = score; }
        if (score) printf("  platform: %s holds %d known methods\n", candidates[c], score);
    }
    if (best) printf("  platform: adopting %p (%d methods)\n", (void *)best, best_score);
    return best;
}

/* Returns the number of slots taken from the library vtable, 0 on failure. */
int ninecraft_platform_modern_install(void *handle, void *app_platform) {
    void **src = platform_vtable_pick(handle);
    if (!src) {
        puts("  platform: no AppPlatform vtable in library");
        return 0;
    }

    /* A vtable pointer addresses the first *function* entry, i.e. the location
       after the two RTTI words (offset-to-top and type_info).  Copying from
       src[0] would shift every virtual call by two slots. */
    void *pure = android_dlsym(handle, "__cxa_pure_virtual");
    if (!pure) {
        pure = android_dlsym(handle, "_ZSt17__throw_bad_function_callv");
    }
    if (!pure) {
        /* Never leave a NULL slot behind: the engine would jump straight to
           address 0 from a background thread. */
        pure = (void *)ninecraft_null_virtual;
        puts("  platform: pure-virtual stub unavailable, using local stub");
    }
    /* 0.16: adopt the library's own table.  Its vtable has holes (pure virtual
       entries) in the middle, so a copy that walks until the first non-executable
       word truncates the real slots behind the hole and every one of them then
       answers with the pure stub - Options::_initDefaultValues walks into that
       through MinecraftOptionValue::getRenderDistanceLevels.  Patching the
       library table in place keeps every index exactly where the engine expects
       it, for our fake object and for any real AppPlatform the engine builds. */
    if (version_id >= version_id_0_16_0 || getenv("NINE_PLATINPLACE")) {
        DWORD old_prot = 0;
        modern_vtable = src + 2;
        VirtualProtect((void *)(src + 2), PLATFORM_VTABLE_SLOTS * sizeof(void *),
                       PAGE_EXECUTE_READWRITE, &old_prot);
        printf("  platform: table patched in place at %p\n", (void *)modern_vtable);
        fflush(stdout);
    } else {
    memset(modern_vtable, 0, sizeof(modern_vtable_store));
    /* The table grew across versions (0.13/0.14: 86 entries, 0.15/0.16: 102).
       Copying a fixed count leaves real slots pointing at the pure-virtual
       stub, and the first caller of one of them jumps into nothing.  Walk the
       library's own table instead and stop at the first word that is not an
       executable address. */
    int nsym = 0;
    for (int i = 0; i < PLATFORM_VTABLE_SLOTS; i++) {
        void *fn = src[2 + i];
        MEMORY_BASIC_INFORMATION mbi;
        DWORD prot;
        if (!fn) break;
        if (VirtualQuery(fn, &mbi, sizeof(mbi)) != sizeof(mbi)) break;
        if (mbi.State != MEM_COMMIT) break;
        prot = mbi.Protect & 0xff;
        if (prot != PAGE_EXECUTE && prot != PAGE_EXECUTE_READ &&
            prot != PAGE_EXECUTE_READWRITE && prot != PAGE_EXECUTE_WRITECOPY) {
            break;
        }
        nsym++;
    }
    if (nsym < 40) nsym = 86;   /* unexpected layout: keep the old estimate */
    printf("  platform: vtable %d slots\n", nsym);
    for (int i = 0; i < PLATFORM_VTABLE_SLOTS; i++) {
        modern_vtable[i] = (i < nsym) ? src[2 + i] : pure;
    }
    }

    patch_member_getter(0x98, (void *)modern_get_system_region);
    /* 0.12 exports the getter by name (its member offset differs), so patch it
       directly instead of relying on the byte pattern above.  Options::Options
       calls this slot to pick the default language: left alone it returns the
       fake object's NULL string and everything downstream dereferences 0. */
    patch_slot(handle, "_ZNK19AppPlatform_android15getSystemRegionEv", (void *)modern_get_system_region, 1);
    patch_slot(handle, "_ZN19AppPlatform_android12getImagePathERKSs15TextureLocation", (void *)AppPlatform_linux$getImagePath, 4);
    patch_slot(handle, "_ZN19AppPlatform_android7loadPNGER9ImageDataRKSs15TextureLocation", (void *)AppPlatform_linux$loadPNG_0_9_0, 4);
    patch_slot(handle, "_ZN19AppPlatform_android7loadTGAER9ImageDataRKSs15TextureLocation", (void *)AppPlatform_linux$loadTGA_0_9_0, 4);
    /* 0.12 - 0.14.1 spell the texture location as a plain `bool` instead of the
       TextureLocation enum, so the slots above do not match those libraries and
       the engine kept its JNI bodies: getImagePath answered with an empty path,
       every texture load failed, and TextureGroup::loadTexture retried forever
       (the "spins at 100% CPU after GL init" stall).  Hook the bool overloads by
       symbol too, they are not virtual there. */
    nc_hook(handle, "_ZN19AppPlatform_android12getImagePathERKSsb", (void *)AppPlatform_linux$getImagePath, 4);
    nc_hook(handle, "_ZN19AppPlatform_android7loadPNGER9ImageDataRKSsb", (void *)AppPlatform_linux$loadPNG_0_9_0, 4);
    nc_hook(handle, "_ZN19AppPlatform_android7loadTGAER9ImageDataRKSsb", (void *)AppPlatform_linux$loadTGA_0_9_0, 4);
    nc_hook(handle, "_ZN19AppPlatform_android7loadTGAER9ImageDataRKSs", (void *)AppPlatform_linux$loadTGA_0_13_0, 4);
    /* 0.15/0.16 renamed ImageData to TextureData and dropped the `bool`; the
       engine bodies behind these names only forward the file bytes to
       ImageUtils::loadImageFromMemory, so read them here instead. */
    nc_hook(handle, "_ZN19AppPlatform_android7loadPNGER11TextureDataRKSs", (void *)AppPlatform_linux$loadTextureFile, 3);
    nc_hook(handle, "_ZN19AppPlatform_android7loadTGAER11TextureDataRKSs", (void *)AppPlatform_linux$loadTextureFile, 3);
    nc_hook(handle, "_ZN19AppPlatform_android8loadJPEGER11TextureDataRKSs", (void *)AppPlatform_linux$loadTextureFile, 3);
    /* 0.16 routes every texture through ImageUtils::loadImageFromFile with a
       bare ResourceLocation; resolve that here, since the engine's own reader
       expects a real path. */
    nc_hook(handle, "_ZN10ImageUtils17loadImageFromFileER11TextureDataRKSs", (void *)AppPlatform_linux$loadImageFromFile, 3);
    if (!getenv("NINE_NO_HTTP")) {
        nc_hook(handle, "_ZN26HTTPRequestInternalAndroidC1ER11HTTPRequest", (void *)nc_http_internal_ctor, 3);
        nc_hook(handle, "_ZN26HTTPRequestInternalAndroidC2ER11HTTPRequest", (void *)nc_http_internal_ctor, 3);
        nc_hook(handle, "_ZN26HTTPRequestInternalAndroid4sendEv", (void *)nc_http_internal_send, 2);
        nc_hook(handle, "_ZN26HTTPRequestInternalAndroid5abortEv", (void *)nc_http_internal_abort, 2);
    }
    nc_hook(handle, "_ZN19AppPlatform_android12getImagePathERKSs", (void *)AppPlatform_linux$getImagePath, 3);
    nc_hook(handle, "_ZN19AppPlatform_android16getApplicationIdEv", (void *)AppPlatform_linux$getApplicationId, 2);
    patch_slot(handle, "_ZN19AppPlatform_android12hideKeyboardEv", (void *)AppPlatform_linux$hideKeyboard, 1);
    patch_slot(handle, "_ZN19AppPlatform_android11swapBuffersEv", (void *)AppPlatform_linux$swapBuffers, 1);
    patch_slot(handle, "_ZN19AppPlatform_android22getExternalStoragePathEv", (void *)AppPlatform_linux$getExternalStoragePath, 1);
    patch_slot(handle, "_ZN19AppPlatform_android22getInternalStoragePathEv", (void *)AppPlatform_linux$getInternalStoragePath, 1);
    patch_slot(handle, "_ZN19AppPlatform_android15getUserdataPathEv", (void *)AppPlatform_linux$getExternalStoragePath, 1);
    patch_slot(handle, "_ZN19AppPlatform_android24getUserdataPathForLevelsEv", (void *)AppPlatform_linux$getExternalStoragePath, 1);
    patch_slot(handle, "_ZN19AppPlatform_android19getPlatformTempPathEv", (void *)AppPlatform_linux$getExternalStoragePath, 1);
    patch_slot(handle, "_ZN19AppPlatform_android14getScreenWidthEv", (void *)AppPlatform_linux$getScreenWidth, 1);
    patch_slot(handle, "_ZN19AppPlatform_android15getScreenHeightEv", (void *)AppPlatform_linux$getScreenHeight, 1);
    patch_slot(handle, "_ZN19AppPlatform_android22getPixelsPerMillimeterEv", (void *)AppPlatform_linux$getPixelsPerMillimeter, 1);
    /* 0.13+ readAssetFile returns std::string by sret, not an asset_file. */
    patch_slot(handle, "_ZN19AppPlatform_android13readAssetFileERKSs", (void *)AppPlatform_linux$readAssetFileString, 3);
    /* 0.14.0/0.14.1 ship a second platform class; every asset read goes
       through it, so without this the UI JSON comes back empty and the
       control tree is built from nothing. */
    patch_slot(handle, "_ZN21AppPlatform_android2313readAssetFileERKSs", (void *)AppPlatform_linux$readAssetFileString, 3);
    patch_slot(handle, "_ZN11AppPlatform13readAssetFileERKSs", (void *)AppPlatform_linux$readAssetFileString, 3);
    patch_slot(handle, "_ZN19AppPlatform_android13getDateStringEi", (void *)AppPlatform_linux$getDateString, 3);
    patch_slot(handle, "_ZN19AppPlatform_android16isNetworkEnabledEb", (void *)AppPlatform_linux$isNetworkEnabled, 1);
    patch_slot(handle, "_ZN19AppPlatform_android20getPlatformStringVarEi", (void *)AppPlatform_linux$getPlatformStringVar, 3);
    patch_slot(handle, "_ZN19AppPlatform_android18getAvailableMemoryEv", (void *)AppPlatform_linux$getAvailableMemory, 1);
    patch_slot(handle, "_ZN19AppPlatform_android21getBroadcastAddressesEv", (void *)AppPlatform_linux$getBroadcastAddresses, 2);
    patch_slot(handle, "_ZN19AppPlatform_android12getModelNameEv", (void *)AppPlatform_linux$getModelName, 2);
    patch_slot(handle, "_ZN19AppPlatform_android11getDeviceIdEv", (void *)AppPlatform_linux$getDeviceId, 2);
    patch_slot(handle, "_ZN19AppPlatform_android10createUUIDEv", (void *)AppPlatform_linux$createUUID, 2);

    if (getenv("NINE_SLOT2")) {
        extern void AppPlatform_linux$getAssetRoot(char *ret);
        void *thunk = nc_thunk_make_named((void *)AppPlatform_linux$getAssetRoot, 1, 4, "slot2");
        if (thunk) modern_vtable[2] = thunk;
    }
    *(void ***)app_platform = modern_vtable;    printf("  vtdump: [0]=%p [30]=%p [32]=%p [39]=%p pure=%p\n",
           modern_vtable[0], modern_vtable[30], modern_vtable[32],
           modern_vtable[39], pure);
    printf("  vtdump: getExt=%p getUdata=%p\n",
           android_dlsym(handle, "_ZN19AppPlatform_android22getExternalStoragePathEv"),
           android_dlsym(handle, "_ZN19AppPlatform_android15getUserdataPathEv"));

    /* AppPlatform::getInstance() hands out mSingleton; make sure it is us.
       0.12 and older name the static "_singleton" instead. */
    void **singleton = (void **)android_dlsym(handle, "_ZN11AppPlatform10mSingletonE");
    if (!singleton) {
        singleton = (void **)android_dlsym(handle, "_ZN11AppPlatform10_singletonE");
    }
    ninecraft_mSingleton_slot = singleton;
    ninecraft_modern_vtable = modern_vtable;
    if (singleton) {
        *singleton = app_platform;
        printf("  platform: mSingleton @%p -> %p (expected %p), vtable %p\n",
               (void *)singleton, *singleton, app_platform, (void *)modern_vtable);
    } else {
        puts("  platform: mSingleton symbol missing");
    }
    return 1;
}
