#ifndef NINECRAFT_GFX_EGL_COMPAT_H
#define NINECRAFT_GFX_EGL_COMPAT_H

// Implemented by the platform layer (main.c): swaps the real SDL window
// and reports its drawable size, so the EGL shim can map MCPE's own
// eglSwapBuffers/eglQuerySurface calls onto Ninecraft's existing context.
extern void (*ninecraft_egl_swap_window)(void);
extern int (*ninecraft_egl_window_size)(int *width, int *height);

// Registers the EGL implementation into the symbol hook table.
void ninecraft_egl_setup_hooks(void);

#endif
