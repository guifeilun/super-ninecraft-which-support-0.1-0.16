#include <ninecraft/gfx/egl_compat.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

// Provided by ancmp/ancmp/hooks.c
extern void add_custom_hook(char *name, void *addr);
extern void *get_hooked_symbol(char *name);

void (*ninecraft_egl_swap_window)(void) = 0;
int (*ninecraft_egl_window_size)(int *width, int *height) = 0;

#define EGL_TRUE 1
#define EGL_FALSE 0
#define EGL_SUCCESS 0x3000
#define EGL_NOT_INITIALIZED 0x3001
#define EGL_BAD_PARAMETER 0x300C
#define EGL_NONE 0x3038
#define EGL_OPENGL_ES_API 0x30A0

#define EGL_ALPHA_SIZE 0x3021
#define EGL_BLUE_SIZE 0x3022
#define EGL_GREEN_SIZE 0x3023
#define EGL_RED_SIZE 0x3024
#define EGL_DEPTH_SIZE 0x3025
#define EGL_STENCIL_SIZE 0x3026
#define EGL_BUFFER_SIZE 0x3020
#define EGL_SURFACE_TYPE 0x3033
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056

// MCPE (0.13+) builds and owns its own "EGL" object graph. Ninecraft already
// has a live SDL OpenGL context, so every object here is a non-NULL sentinel
// and every state transition is a no-op that reports success.
#define EGL_SHIM_DISPLAY ((void *)1)
#define EGL_SHIM_CONFIG ((void *)2)
#define EGL_SHIM_CONTEXT ((void *)3)
#define EGL_SHIM_SURFACE ((void *)4)

static int egl_shim_initialized = 0;

static void *egl_shim_get_display(void *display_id) {
    (void)display_id;
    return EGL_SHIM_DISPLAY;
}

static int egl_shim_initialize(void *dpy, int *major, int *minor) {
    if (!dpy) {
        return EGL_FALSE;
    }
    if (major) {
        *major = 2;
    }
    if (minor) {
        *minor = 0;
    }
    egl_shim_initialized = 1;
    return EGL_TRUE;
}

static int egl_shim_terminate(void *dpy) {
    (void)dpy;
    egl_shim_initialized = 0;
    return EGL_TRUE;
}

static int egl_shim_choose_config(void *dpy, const int *attrib_list, void **configs, int config_size, int *num_config) {
    (void)dpy;
    (void)attrib_list;
    if (!num_config) {
        return EGL_FALSE;
    }
    if (configs && config_size > 0) {
        configs[0] = EGL_SHIM_CONFIG;
    }
    *num_config = 1;
    return EGL_TRUE;
}

static int egl_shim_get_config_attrib(void *dpy, void *config, int attribute, int *value) {
    (void)dpy;
    (void)config;
    if (!value) {
        return EGL_FALSE;
    }
    switch (attribute) {
        case EGL_ALPHA_SIZE:
        case EGL_STENCIL_SIZE:
            *value = 8;
            break;
        case EGL_BLUE_SIZE:
        case EGL_GREEN_SIZE:
        case EGL_RED_SIZE:
        case EGL_DEPTH_SIZE:
            *value = 8;
            break;
        case EGL_BUFFER_SIZE:
            *value = 32;
            break;
        case EGL_SURFACE_TYPE:
            *value = 0x0004; // EGL_WINDOW_BIT
            break;
        case EGL_RENDERABLE_TYPE:
            *value = 0x0004; // EGL_OPENGL_ES2_BIT
            break;
        default:
            *value = 0;
            break;
    }
    return EGL_TRUE;
}

static void *egl_shim_create_context(void *dpy, void *config, void *share_context, const int *attrib_list) {
    (void)dpy;
    (void)config;
    (void)share_context;
    (void)attrib_list;
    return EGL_SHIM_CONTEXT;
}

static int egl_shim_destroy_context(void *dpy, void *context) {
    (void)dpy;
    (void)context;
    return EGL_TRUE;
}

static void *egl_shim_create_window_surface(void *dpy, void *config, void *native_window, const int *attrib_list) {
    (void)dpy;
    (void)config;
    (void)native_window;
    (void)attrib_list;
    return EGL_SHIM_SURFACE;
}

static void *egl_shim_create_pbuffer_surface(void *dpy, void *config, const int *attrib_list) {
    (void)dpy;
    (void)config;
    (void)attrib_list;
    return EGL_SHIM_SURFACE;
}

static int egl_shim_destroy_surface(void *dpy, void *surface) {
    (void)dpy;
    (void)surface;
    return EGL_TRUE;
}

static int egl_shim_make_current(void *dpy, void *draw, void *read, void *context) {
    (void)dpy;
    (void)draw;
    (void)read;
    (void)context;
    // Ninecraft's SDL context is already current; nothing to rebind.
    return EGL_TRUE;
}

static int egl_shim_query_surface(void *dpy, void *surface, int attribute, int *value) {
    int width = 0;
    int height = 0;
    (void)dpy;
    (void)surface;
    if (!value) {
        return EGL_FALSE;
    }
    if (ninecraft_egl_window_size) {
        ninecraft_egl_window_size(&width, &height);
    }
    if (attribute == EGL_WIDTH) {
        *value = width;
    } else if (attribute == EGL_HEIGHT) {
        *value = height;
    } else {
        *value = 0;
    }
    return EGL_TRUE;
}

static int egl_shim_swap_buffers(void *dpy, void *surface) {
    (void)dpy;
    (void)surface;
    /* The 0.13+ client endFrame() calls eglSwapBuffers itself, and the host
       loop swaps once more after update() -- two buffer flips per frame.  The
       second one blocks on the driver's present queue and adds a full frame of
       latency on top of the work, which is the "slow, mushy" feel; the original
       (0.11 and older) client never called this at all and simply had the host
       present once.  Keep the shim silent so there is exactly one flip per
       frame, driven by the host loop.  NINE_EGLSWAP=1 restores the old
       behaviour for debugging. */
    if (getenv("NINE_EGLSWAP") && ninecraft_egl_swap_window) {
        ninecraft_egl_swap_window();
    }
    return EGL_TRUE;
}

static int egl_shim_swap_interval(void *dpy, int interval) {
    (void)dpy;
    (void)interval;
    return EGL_TRUE;
}

static int egl_shim_get_error(void) {
    return EGL_SUCCESS;
}

static char *egl_shim_query_string(void *dpy, int name) {
    (void)dpy;
    (void)name;
    return (char *)"Android";
}

static void *egl_shim_get_current_context(void) {
    return EGL_SHIM_CONTEXT;
}

static void *egl_shim_get_current_surface(void) {
    return EGL_SHIM_SURFACE;
}

static void *egl_shim_get_current_display(void) {
    return EGL_SHIM_DISPLAY;
}

static int egl_shim_bind_api(int api) {
    (void)api;
    return EGL_TRUE;
}

static int egl_shim_release_thread(void) {
    return EGL_TRUE;
}

static int egl_shim_wait_client(void) {
    return EGL_TRUE;
}

static int egl_shim_wait_gl(void) {
    return EGL_TRUE;
}

// 0.16.0 fetches every GL entry point through eglGetProcAddress, so this has
// to hand back Ninecraft's own hooked implementations rather than NULL.
static void *egl_shim_get_proc_address(const char *name) {
    if (!name) {
        return 0;
    }
    return get_hooked_symbol((char *)name);
}

static void egl_shim_register(const char *name, void *addr) {
    add_custom_hook((char *)name, addr);
}

void ninecraft_egl_setup_hooks(void) {
    egl_shim_register("eglGetDisplay", (void *)egl_shim_get_display);
    egl_shim_register("eglInitialize", (void *)egl_shim_initialize);
    egl_shim_register("eglTerminate", (void *)egl_shim_terminate);
    egl_shim_register("eglChooseConfig", (void *)egl_shim_choose_config);
    egl_shim_register("eglGetConfigAttrib", (void *)egl_shim_get_config_attrib);
    egl_shim_register("eglCreateContext", (void *)egl_shim_create_context);
    egl_shim_register("eglDestroyContext", (void *)egl_shim_destroy_context);
    egl_shim_register("eglCreateWindowSurface", (void *)egl_shim_create_window_surface);
    egl_shim_register("eglCreatePbufferSurface", (void *)egl_shim_create_pbuffer_surface);
    egl_shim_register("eglDestroySurface", (void *)egl_shim_destroy_surface);
    egl_shim_register("eglMakeCurrent", (void *)egl_shim_make_current);
    egl_shim_register("eglQuerySurface", (void *)egl_shim_query_surface);
    egl_shim_register("eglSwapBuffers", (void *)egl_shim_swap_buffers);
    egl_shim_register("eglSwapInterval", (void *)egl_shim_swap_interval);
    egl_shim_register("eglGetError", (void *)egl_shim_get_error);
    egl_shim_register("eglQueryString", (void *)egl_shim_query_string);
    egl_shim_register("eglGetProcAddress", (void *)egl_shim_get_proc_address);
    egl_shim_register("eglGetCurrentContext", (void *)egl_shim_get_current_context);
    egl_shim_register("eglGetCurrentSurface", (void *)egl_shim_get_current_surface);
    egl_shim_register("eglGetCurrentDisplay", (void *)egl_shim_get_current_display);
    egl_shim_register("eglBindAPI", (void *)egl_shim_bind_api);
    egl_shim_register("eglReleaseThread", (void *)egl_shim_release_thread);
    egl_shim_register("eglWaitClient", (void *)egl_shim_wait_client);
    egl_shim_register("eglWaitGL", (void *)egl_shim_wait_gl);
}
