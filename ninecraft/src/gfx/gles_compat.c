#include <ninecraft/gfx/gles_compat.h>
#include <ninecraft/version_ids.h>
#include <stdint.h>
extern uintptr_t g_so_base;
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

/* Counters used to tell whether the library's renderer is issuing GL calls
   at all; printed from the main loop while diagnosing a blank window. */
unsigned long gles_stat[12];
unsigned long gles_draw_indices;
int gles_scissor_rect[4];
unsigned long gles_scissor_calls;

#define ST_DRAW   0
#define ST_TEX    1
#define ST_PROG   2
#define ST_FBO    3
#define ST_CLEAR  4
#define ST_VIEW   5
#define ST_BLIT   6
#define ST_TEXIMG 7
#define ST_UNIFORM 8
#define ST_SHADER 9



/* ---- driver guard -------------------------------------------------------
   The desktop GL driver faults (and takes the process with it) when a client
   pointer handed to it is garbage.  Every entry point that passes a client
   pointer through is checked first; anything that is not a readable range is
   logged and dropped instead of being forwarded. */
#include <windows.h>
#undef near
#undef far

#define GL_GUARD_RING 32
static const char *gl_guard_ring_name[GL_GUARD_RING];
static unsigned int gl_guard_ring_size[GL_GUARD_RING];
static const void *gl_guard_ring_ptr[GL_GUARD_RING];
static int gl_guard_ring_pos;
static int gl_guard_reports = 0;
static GLuint gles_bound_array_buffer;

/* Where does a frame actually go?  The blast cost is a chunk rebuild, and a
   rebuild is engine mesh building plus our own upload path; these counters
   split the two so the next change is aimed, not guessed.  Timed with rdtsc
   because QPC would cost more than the calls being measured. */
static double g_tick_ms = 0.0;   /* TSC cycles per millisecond, calibrated once */
static inline unsigned long long g_rdtsc(void) {
    return __builtin_ia32_rdtsc();
}
static void g_tick_init(void) {
    if (g_tick_ms == 0.0) {
        /* rdtsc counts TSC cycles, QPF counts its own units; using QPF directly
           as a cycle->ms divisor inflated every timing by the CPU:QPF ratio. */
        LARGE_INTEGER f, a, b;
        unsigned long long c0, c1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&a); c0 = g_rdtsc();
        Sleep(20);
        QueryPerformanceCounter(&b); c1 = g_rdtsc();
        g_tick_ms = (double)(c1 - c0) / (((double)(b.QuadPart - a.QuadPart) * 1000.0) / (double)f.QuadPart);
        if (g_tick_ms <= 0.0) g_tick_ms = 1.0;
    }
}
double gles_prof_buf_ms, gles_prof_draw_ms, gles_prof_guard_ms;
unsigned long gles_prof_buf_n, gles_prof_draw_n, gles_prof_guard_n;
unsigned long gles_prof_buf_other_thread, gles_prof_draw_other_thread;
unsigned gles_main_thread_id;
int gles_prof_on = 0;

/* Slow-call probe: a screen build or a blast can hide one 100 ms driver call
   behind hundreds of quick ones, and an average never shows it.  Only enabled
   with NINE_GLSLOW so the non-diagnostic path keeps zero overhead. */
static int gles_slow_on_v = -1;
#define gles_slow_on (gles_slow_on_v < 0 ? (gles_slow_on_v = getenv("NINE_GLSLOW") ? 1 : 0) : gles_slow_on_v)
static double gles_slow_t0(void) {
    g_tick_init();
    return (double)g_rdtsc() / g_tick_ms;
}
static void gles_slow_log(const char *name, long n, double ms) {
    if (ms < 8.0) return;
    printf("glslow: %s n=%ld %.2fms\n", name, n, ms);
    fflush(stdout);
}

void gl_guard_note(const char *name, unsigned int size, const void *ptr) {
    gl_guard_ring_name[gl_guard_ring_pos] = name;
    gl_guard_ring_size[gl_guard_ring_pos] = size;
    gl_guard_ring_ptr[gl_guard_ring_pos] = ptr;
    gl_guard_ring_pos = (gl_guard_ring_pos + 1) % GL_GUARD_RING;
}

/* Page-level approval cache.

   VirtualQuery() is a kernel round trip (tens of microseconds), and the
   terrain renderer funnels several hundred glDrawElements/glBufferData calls
   per frame through gl_guard_check().  Querying every one of them cost a
   resolution-independent 10-15 ms of CPU per frame inside "Render" -- which is
   exactly the profile we saw, and why shrinking the window never helped.
   A page that has already proven readable stays readable for our purposes, so
   remember the verdict: one probe per 4 KB page instead of one per draw call. */
#define GC_SLOTS 1024
#define GC_WAYS 8
static uintptr_t gc_page[GC_SLOTS];
static int gc_state[GC_SLOTS]; /* 1 = readable, 0 = empty slot, -1 = rejected */
static unsigned long gc_hits, gc_probes;
unsigned long gles_prof_probes, gles_prof_hits;

static int gc_remember(uintptr_t page, int readable) {
    unsigned int i = (unsigned int)((page >> 12) * 2654435761u) & (GC_SLOTS - 1);
    int n;
    for (n = 0; n < GC_WAYS; n++) {
        unsigned int k = (i + n) & (GC_SLOTS - 1);
        if (gc_state[k] == 0 || gc_page[k] == page) {
            if (gc_state[k] == 0) gc_page[k] = page;
            gc_state[k] = readable;
            return readable;
        }
    }
    return readable; /* table full: just answer untracked */
}

/* One-slot memo of the last accepted span.  The renderer re-issues the very
   same index ranges frame after frame (chunk meshes), so this turns the whole
   page walk below into a single compare for almost every draw call. */
static const void *gc_last_ptr;
static unsigned int gc_last_size;

/* Accepted allocation regions.  A screen build uploads a few hundred freshly
   allocated icon bitmaps; they live in a handful of heap regions, so remembering
   the regions (not just the pages inside them) turns hundreds of VirtualQuery
   syscalls into a linear scan of 32 entries.  A region is only remembered after
   VirtualQuery said it is committed and readable, and heap memory stays
   committed for the life of the process, so a remembered range cannot turn a
   faulting read into a false pass. */
#define GC_REGIONS 32
static uintptr_t gc_reg_lo[GC_REGIONS], gc_reg_hi[GC_REGIONS];
static int gc_reg_next;

static int gc_region_hit(uintptr_t a, unsigned int size) {
    uintptr_t end = a + (size ? size : 1u);
    int i;
    for (i = 0; i < GC_REGIONS; i++)
        if (gc_reg_hi[i] && a >= gc_reg_lo[i] && end <= gc_reg_hi[i]) return 1;
    return 0;
}
static void gc_region_add(uintptr_t lo, uintptr_t hi) {
    int i;
    for (i = 0; i < GC_REGIONS; i++)
        if (gc_reg_lo[i] == lo && gc_reg_hi[i] == hi) return;
    gc_reg_lo[gc_reg_next] = lo;
    gc_reg_hi[gc_reg_next] = hi;
    gc_reg_next = (gc_reg_next + 1) % GC_REGIONS;
}

static int gl_guard_ptr_readable(const void *ptr, unsigned int size) {
    MEMORY_BASIC_INFORMATION mbi;
    unsigned int left = size ? size : 1;
    const unsigned char *cur = (const unsigned char *)ptr;
    if (!ptr) return 1;
    if ((unsigned int)(uintptr_t)ptr < 0x10000u) return 1; /* VBO offset */
    if (ptr == gc_last_ptr && size == gc_last_size) return 1;
    if (!size && gc_region_hit((uintptr_t)ptr, size)) return 1;
    if (size && gc_region_hit((uintptr_t)ptr, size)) return 1;
    /* Every page is asked about once and then remembered.  The old code only
       used the cache for spans that fit inside a single page, so a chunk upload
       of a few tens of KB went back to VirtualQuery on every single call - the
       renderer issues several hundred of those per frame, and each one is a
       kernel round trip.  That is the per-frame cost that survived shrinking
       the window. */
    while (left) {
        uintptr_t page = (uintptr_t)cur >> 12;
        unsigned int i = (unsigned int)(page * 2654435761u) & (GC_SLOTS - 1);
        int n, verdict = 0;
        for (n = 0; n < GC_WAYS; n++) {
            unsigned int k = (i + n) & (GC_SLOTS - 1);
            if (gc_state[k] == 0) break;
            if (gc_page[k] == page) { verdict = gc_state[k]; break; }
        }
        if (verdict < 0) return 0;
        if (verdict > 0) {
            unsigned int skip = 0x1000u - (unsigned int)((uintptr_t)cur & 0xFFFu);
            if (skip > left) skip = left;
            gc_hits++; gles_prof_hits++;
            left -= skip;
            cur += skip;
            continue;
        }
        if (!VirtualQuery(cur, &mbi, sizeof(mbi))) {
            gc_probes++; gles_prof_probes++;
            gc_remember(page, 0);
            return 0;
        }
        if (mbi.State != MEM_COMMIT ||
            (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) ||
            mbi.Protect == PAGE_EXECUTE) {
            gc_probes++; gles_prof_probes++;
            gc_remember(page, 0);
            return 0;
        }
        {
            unsigned int avail = (unsigned int)((const unsigned char *)mbi.BaseAddress +
                                                mbi.RegionSize - cur);
            uintptr_t p0 = page, p1 = ((uintptr_t)cur + avail - 1) >> 12, q;
            gc_probes++; gles_prof_probes++;
            for (q = p0; q <= p1 && q - p0 < 128; q++) gc_remember(q, 1);
            gc_region_add((uintptr_t)mbi.BaseAddress,
                          (uintptr_t)mbi.BaseAddress + mbi.RegionSize);
            if (avail >= left) { gc_last_ptr = ptr; gc_last_size = size; return 1; }
            left -= avail;
            cur += avail;
        }
    }
    gc_last_ptr = ptr;
    gc_last_size = size;
    return 1;
}

void gl_guard_stats(unsigned long *hits, unsigned long *probes) {
    if (hits) *hits = gc_hits;
    if (probes) *probes = gc_probes;
}

int gl_guard_check(const char *name, const void *ptr, unsigned int size) {
    /* A/B knob: the guard cache is what keeps VirtualQuery off the hot path, so
       measuring a screen build with it disabled tells us whether the remaining
       cost is our checking or the engine's own work. */
    static int noguard = -1;
    if (noguard < 0) {
        noguard = getenv("NINE_NOGUARD") ? 1 : 0;
        printf("gl: guard checks %s\n", noguard ? "DISABLED" : "enabled");
        fflush(stdout);
    }
    if (noguard) return 1;
    gl_guard_note(name, size, ptr);
    if (gl_guard_ptr_readable(ptr, size)) {
        return 1;
    }
    if (gl_guard_reports < 40) {
        printf("gl: refused %s size=%u ptr=%p (unreadable)\n", name, size, ptr);
        fflush(stdout);
        gl_guard_reports++;
    }
    return 0;
}

void gl_guard_dump(void) {
    int i;
    printf("gl: last calls\n");
    for (i = 0; i < GL_GUARD_RING; i++) {
        int k = (gl_guard_ring_pos + i) % GL_GUARD_RING;
        if (!gl_guard_ring_name[k]) continue;
        printf("gl:   %s size=%u ptr=%p\n", gl_guard_ring_name[k],
               gl_guard_ring_size[k], gl_guard_ring_ptr[k]);
    }
    fflush(stdout);
}

FLOAT_ABI_FIX void gl_alpha_func(GLenum func, GLclampf ref) {
    glAlphaFunc(func, ref);
}

void gl_bind_buffer(GLenum target, GLuint buffer) {
    if (target == 0x8892 /*GL_ARRAY_BUFFER*/) gles_bound_array_buffer = buffer;
    glBindBuffer(target, buffer);
}

GLuint gles_bound_tex;
/* Idempotent state: repeating a bind or a use of the value that is already
   current costs nothing in GL semantics.  On the AMD driver each redundant
   call still goes through its state-validation path, and the chunk renderer
   issues a few hundred draws per frame, so these three alone are worth a
   measurable slice of the frame.  Nothing that carries data (buffers,
   attribute pointers, uniforms) is cached here: doing that earlier made the
   icon batches write into the previous VBO. */
unsigned long gles_dup[6];
static unsigned char gc_attr[16 * 24] __attribute__((aligned(4)));

/* getenv walks the environment block and takes the CRT lock, which is far too
   expensive to sit inside glBufferData: it is called a few hundred times a
   frame.  Resolve the switches once instead of once per call. */
static int gc_nocache = -1;
static int gc_noorph = -1;
static int gc_flag(int *slot, const char *name) {
    if (*slot < 0) *slot = getenv(name) != NULL;
    return *slot;
}
static GLuint gc_cur_tex[4];
/* GL_TEXTURE_2D bindings are per texture unit.  Tracking a single "currently
   bound" value is what made the world go black (or blindingly bright) with an
   empty hotbar slot: drawing the held item switches the active unit and binds
   its texture there, and the world pass then skipped its own rebind because the
   global cache still named the item's texture.  Key the cache by unit. */
static GLuint gc_tex2d[32];
static unsigned char gc_tex2d_valid[32];
static GLuint gc_cur_prog;
static int gc_cur_prog_valid;
static int gc_cur_active = -1;

void gl_bind_texture(GLenum target, GLuint texture) {
    if (target == 0x0DE1 /*GL_TEXTURE_2D*/) {
        gles_bound_tex = texture;
        if (!gc_flag(&gc_nocache, "NINE_NOCACHE")) {
            int unit = gc_cur_active >= 0 ? gc_cur_active : 0;
            if (unit < 32) {
                if (gc_tex2d_valid[unit] && gc_tex2d[unit] == texture) { gles_dup[0]++; return; }
                gc_tex2d_valid[unit] = 1;
                gc_tex2d[unit] = texture;
            }
        }
    } else if (!gc_flag(&gc_nocache, "NINE_NOCACHE")) {
        int slot = target == 0x806F ? 1 : 2;
        if (slot != 2 && gc_cur_tex[slot] == texture) { gles_dup[0]++; return; }
        if (slot != 2) gc_cur_tex[slot] = texture;
    }
    glBindTexture(target, texture);
}

void gl_active_texture(GLenum texture) {
    int unit = (int)(texture - 0x84C0);
    if (unit >= 0 && unit < 32 && !gc_flag(&gc_nocache, "NINE_NOCACHE")) {
        if (gc_cur_active == unit) { gles_dup[1]++; return; }
        gc_cur_active = unit;
    }
    glActiveTexture(texture);
}

void gl_blend_func(GLenum sfactor, GLenum dfactor) {
    glBlendFunc(sfactor, dfactor);
}
void gl_buffer_data(GLenum target, GLsizeiptr size, const void *data, GLenum usage) {
    unsigned long long t0 = 0, t1;
    g_tick_init();
    if (gles_prof_buf_n < 400000000ul) t0 = g_rdtsc();
    if (!gl_guard_check("glBufferData", data, (unsigned int)size)) return;
    /* Orphan the previous storage first.  Re-using the same buffer object forces
       the driver to wait until the last frame's draws have retired before it can
       hand the memory back, and that stall lands on every chunk upload.  A NULL
       glBufferData hands out fresh storage, so the pending draws keep reading the
       old pages and nobody blocks. */
    /* Any upload can stall the same way, not just GL_DYNAMIC_DRAW: the terrain
       meshes go up as static buffers and are still rewritten when a chunk is
       rebuilt.  Orphaning unconditionally keeps the upload off the GPU's back
       in fullscreen, where the stall used to grow with the fill rate and took
       the frame from 17ms to over 100ms. */
    if (data && !gc_flag(&gc_noorph, "NINE_NOORPH"))
        glBufferData(target, size, NULL, usage);
    glBufferData(target, size, data, usage);
    if (t0) {
        t1 = g_rdtsc();
        gles_prof_buf_ms += (double)(t1 - t0) / g_tick_ms;
        gles_prof_buf_n++;
        if (gles_main_thread_id && GetCurrentThreadId() != gles_main_thread_id)
            gles_prof_buf_other_thread++;
    }
}

void gl_clear(GLbitfield mask) {
    gles_stat[ST_CLEAR]++;
    glClear(mask);
}

FLOAT_ABI_FIX void gl_clear_color(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha) {
    glClearColor(red, green, blue, alpha);
}

FLOAT_ABI_FIX void gl_color_4_f(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha) {
    glColor4f(red, green, blue, alpha);
}

void gl_color_mask(GLboolean red, GLboolean green, GLboolean blue, GLboolean alpha) {
    glColorMask(red, green, blue, alpha);
}

void gl_color_pointer(GLint size, GLenum type, GLsizei stride, const void *pointer) {
    glColorPointer(size, type, stride, pointer);
}

void gl_cull_face(GLenum mode) {
    glCullFace(mode);
}

void gl_delete_buffers(GLsizei n, const GLuint *buffers) {
    glDeleteBuffers(n, buffers);
}

void gl_delete_textures(GLsizei n, const GLuint *textures) {
    if (gles_slow_on) {
        double t = gles_slow_t0();
        glDeleteTextures(n, textures);
        gles_slow_log("delTex", n, gles_slow_t0() - t);
        return;
    }
    glDeleteTextures(n, textures);
}

void gl_depth_func(GLenum func) {
    glDepthFunc(func);
}

void gl_depth_mask(GLboolean flag) {
    glDepthMask(flag);
}

FLOAT_ABI_FIX void gl_depth_range_f(GLclampf near, GLclampf far) {
    glDepthRange((GLclampd)near, (GLclampd)far);
}

void gl_disable(GLenum cap) {
    glDisable(cap);
}

void gl_disable_client_state(GLenum array) {
    glDisableClientState(array);
}

void gl_draw_arrays(GLenum mode, GLint first, GLsizei count) {
    gles_stat[ST_DRAW]++;
    glDrawArrays(mode, first, count);
}

void gl_enable(GLenum cap) {
    glEnable(cap);
}

void gl_enable_client_state(GLenum array) {
    glEnableClientState(array);
}

FLOAT_ABI_FIX void gl_fog_f(GLenum pname, GLfloat param) {
    glFogf(pname, param);
}

FLOAT_ABI_FIX void gl_fog_f_v(GLenum pname, const GLfloat *params) {
    glFogfv(pname, params);
}

void gl_fog_x(GLenum pname, GLfixed param) {
    glFogi(pname, param);
}

void gl_gen_textures(GLsizei n, GLuint *textures) {
    gles_stat[ST_TEX] += (unsigned long)n;
    glGenTextures(n, textures);
}

FLOAT_ABI_FIX void gl_get_float_v(GLenum pname, GLfloat *params) {
    glGetFloatv(pname, params);
}

const GLubyte *gl_get_string(GLenum name) {
    const GLubyte *value = glGetString(name);
    extern int version_id;
    extern int g_engine_has_glad_table;
    /* 0.16's own GLAD parses GL_VERSION to pick a feature set and refuses to
       finish loading when the string is not an "OpenGL ES" one, so report the
       emulated API level instead of the host desktop driver's version. */
    if (version_id >= version_id_0_16_0 || g_engine_has_glad_table) {
        switch (name) {
        case GL_VERSION:
            return (const GLubyte *)"OpenGL ES 2.0 Ninecraft";
        case GL_SHADING_LANGUAGE_VERSION:
            return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
        case GL_VENDOR:
            return (const GLubyte *)"Ninecraft";
        case GL_RENDERER:
            return value ? value : (const GLubyte *)"Ninecraft GL";
        case GL_EXTENSIONS:
            return value ? value : (const GLubyte *)"";
        }
    }
    if (value) {
        return value;
    }
    /* The game turns these straight into std::strings for logging; a NULL
       would crash it before the first frame. */
    switch (name) {
    case GL_VENDOR:
        return (const GLubyte *)"Ninecraft";
    case GL_RENDERER:
        return (const GLubyte *)"Ninecraft GL";
    case GL_VERSION:
        return (const GLubyte *)"OpenGL ES 2.0";
    case GL_EXTENSIONS:
        return (const GLubyte *)"";
    case GL_SHADING_LANGUAGE_VERSION:
        return (const GLubyte *)"OpenGL ES GLSL ES 1.00";
    }
    return (const GLubyte *)"";
}

void gl_hint(GLenum target, GLenum mode) {
    glHint(target, mode);
}

FLOAT_ABI_FIX void gl_line_width(GLfloat width) {
    glLineWidth(width);
}

void gl_load_identity() {
    glLoadIdentity();
}

void gl_matrix_mode(GLenum mode) {
    glMatrixMode(mode);
}

FLOAT_ABI_FIX void gl_mult_matrix_f(const GLfloat *m) {
    glMultMatrixf(m);
}

FLOAT_ABI_FIX void gl_normal_3_f(GLfloat nx, GLfloat ny, GLfloat nz) {
    glNormal3f(nx, ny, nz);
}

FLOAT_ABI_FIX void gl_ortho_f(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat near, GLfloat far) {
    glOrtho((GLdouble)left, (GLdouble)right, (GLdouble)bottom, (GLdouble)top, (GLdouble)near, (GLdouble)far);
}

FLOAT_ABI_FIX void gl_polygon_offset(GLfloat factor, GLfloat units) {
    glPolygonOffset(factor, units);
}

void gl_pop_matrix() {
    glPopMatrix();
}

void gl_push_matrix() {
    glPushMatrix();
}

void gl_read_pixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, GLvoid *pixels) {
    glReadPixels(x, y, width, height, format, type, pixels);
}

FLOAT_ABI_FIX void gl_rotate_f(GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    glRotatef(angle, x, y, z);
}

FLOAT_ABI_FIX void gl_scale_f(GLfloat x, GLfloat y, GLfloat z) {
    glScalef(x, y, z);
}

void gl_scissor(GLint x, GLint y, GLsizei width, GLsizei height) {
    gles_scissor_calls++;
    gles_scissor_rect[0] = x;
    gles_scissor_rect[1] = y;
    gles_scissor_rect[2] = width;
    gles_scissor_rect[3] = height;
    glScissor(x, y, width, height);
}

void gl_shade_model(GLenum mode) {
    glShadeModel(mode);
}

void gl_tex_coord_pointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {
    glTexCoordPointer(size, type, stride, pointer);
}

void gl_tex_image_2_d(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const GLvoid *pixels) {
    if (!gl_guard_check("glTexImage2D", pixels, (unsigned int)width * (unsigned int)height * 4u)) return;
    if (gles_slow_on) {
        double t = gles_slow_t0();
        glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
        gles_slow_log("texImage", (long)width, gles_slow_t0() - t);
        return;
    }
    glTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
}

void gl_tex_parameter_i(GLenum target, GLenum pname, GLint param) {
    glTexParameteri(target, pname, param);
}

void gl_tex_sub_image_2_d(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const GLvoid *pixels) {
    if (!gl_guard_check("glTexSubImage2D", pixels, (unsigned int)width * (unsigned int)height * 4u)) return;
    if (gles_slow_on) {
        double t = gles_slow_t0();
        glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
        gles_slow_log("texSubImage", (long)width, gles_slow_t0() - t);
        return;
    }
    glTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
}

FLOAT_ABI_FIX void gl_translate_f(GLfloat x, GLfloat y, GLfloat z) {
    glTranslatef(x, y, z);
}

void gl_vertex_pointer(GLint size, GLenum type, GLsizei stride, const GLvoid *pointer) {
    glVertexPointer(size, type, stride, pointer);
}

int gles_vp_x = 0, gles_vp_y = 0, gles_vp_w = 0, gles_vp_h = 0;
int gles_fix_nan = 1;
int gles_nanfix_count = 0;

void gl_viewport(GLint x, GLint y, GLsizei width, GLsizei height) {
    gles_vp_x = (int)x; gles_vp_y = (int)y;
    gles_vp_w = (int)width; gles_vp_h = (int)height;
    glViewport(x, y, width, height);
}

#define ST_DRAWELEM 10
int gles_draw_log[3][400];
int gles_draw_log_n;
int gles_dump_draw = 0;
static int gles_dump_draws = 0;
static int gles_dump_more = 0;
static float gles_dump_mat[16];
static int gles_dump_mat_ok = 0;

static float *gles_get_mat(void) {
    GLint prog = 0, loc = 0;
    int k;
    if (gles_dump_mat_ok) return gles_dump_mat;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prog);
    if (!prog) return NULL;
    loc = glGetUniformLocation((GLuint)prog, "WORLDVIEWPROJ");
    if (loc < 0) return NULL;
    for (k = 0; k < 16; k++) gles_dump_mat[k] = 0.0f;
    glGetUniformfv((GLuint)prog, loc, gles_dump_mat);
    gles_dump_mat_ok = 1;
    return gles_dump_mat;
}

static void gles_dump_verts(GLsizei count, GLenum type)
{
    GLint asz = 0, aty = 0, astr = 0;
    void *aptr = NULL;
    const float *m = gles_get_mat();
    int v, k;
    glGetIntegerv(GL_CURRENT_PROGRAM, &k); (void)k;
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_SIZE, &asz);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &aty);
    glGetVertexAttribiv(0, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &astr);
    glGetVertexAttribPointerv(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &aptr);
    (void)type;
    {
        GLint abuf = 0;
        glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &abuf);
        if (asz >= 2 && aty == GL_FLOAT) {
            if (abuf) {
                size_t need = (size_t)(astr ? astr : asz * 4) * 8 + 64;
                float *buf = (float *)malloc(need + 16);
                if (buf) {
                    memset(buf, 0, need + 16);
                    glBindBuffer(GL_ARRAY_BUFFER, (GLuint)abuf);
                    glGetBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(size_t)aptr, (GLsizeiptr)need, buf);
                    aptr = buf;
                    printf("dv: vbo abuf=%d off=%p sz=%d stride=%d\n",
                           (int)abuf, (void *)(size_t)0, (int)asz, (int)(astr ? astr : asz * 4));
                } else return;
            }
        } else {
            printf("dv: no usable array sz=%d ty=0x%x\n", (int)asz, (unsigned)aty);
            return;
        }
    }
    if (!aptr) { printf("dv: null array\n"); return; }
    if (!m) { printf("dv: no WORLDVIEWPROJ\n"); return; }
    printf("dv: m=");
    for (k = 0; k < 16; k++) printf("%.3g ", m[k]);
    printf("\n");
    for (v = 0; v < count && v < 8; v++) {
        const float *p = (const float *)((const char *)aptr + (size_t)v * (astr ? astr : asz * 4));
        float x = p[0], y = p[1], z = asz >= 3 ? p[2] : 0.0f, w = 1.0f;
        float cx = m[0] * x + m[4] * y + m[8] * z + m[12] * w;
        float cy = m[1] * x + m[5] * y + m[9] * z + m[13] * w;
        float cw = m[3] * x + m[7] * y + m[11] * z + m[15] * w;
        printf("dv %d: v=(%.3g,%.3g,%.3g) ndc=(%.3g,%.3g) w=%.3g col=(%.3g,%.3g,%.3g,%.3g)\n",
               v, x, y, z,
               cw != 0.0f ? cx / cw : cx, cw != 0.0f ? cy / cw : cy, cw,
               p[3], asz >= 4 ? p[4] : 0.0f, asz >= 5 ? p[5] : 0.0f, asz >= 6 ? p[6] : 0.0f);
    }
}

void gl_draw_elements(GLenum mode, GLsizei count, GLenum type, const void *indices) {
    unsigned long long g_draw_t0 = 0;
    if (gles_prof_on) g_draw_t0 = g_rdtsc();
    /* With a vertex buffer bound the pointer is a byte offset into that buffer,
       not a host address: validating it as memory made the terrain renderer drop
       every chunk that used one, and the refusal printf flooded the log. */
    if (!gles_bound_array_buffer &&
        !gl_guard_check("glDrawElements", indices,
                        (unsigned int)count * (type == GL_UNSIGNED_INT ? 4u : 2u))) return;
    if (ST_DRAWELEM < 12) gles_stat[ST_DRAWELEM]++;
    gles_draw_indices += (unsigned long)count;
    if (gles_draw_log_n < 400) {
        gles_draw_log[0][gles_draw_log_n] = (int)count;
        gles_draw_log[1][gles_draw_log_n] = (int)gles_bound_tex;
        gles_draw_log[2][gles_draw_log_n] = (int)mode;
        gles_draw_log_n++;
    }
    if (gles_dump_draw) {
        gles_dump_draws++;
        if (!gles_dump_more && count == 42) {
            printf("dv: begin draw#%d count=%d prog=%d\n", gles_dump_draws, (int)count,
                   (int)({ GLint p = 0; glGetIntegerv(GL_CURRENT_PROGRAM, &p); p; }));
            gles_dump_verts(count, type);
            gles_dump_more = 1;
        }
    }
    glDrawElements(mode, count, type, indices);
    if (gles_prof_on) {
        unsigned long long t1 = g_rdtsc();
        gles_prof_draw_ms += (double)(t1 - g_draw_t0) / g_tick_ms;
        gles_prof_draw_n++;
    }
}

GLenum gl_get_error() {
    return glGetError();
}

void gl_gen_buffers(GLsizei n, GLuint *buffers) {
    glGenBuffers(n, buffers);
}

void gl_stencil_func(GLenum func, GLint ref, GLuint mask) {
    glStencilFunc(func, ref, mask);
}

void gl_stencil_mask(GLuint mask) {
    glStencilMask(mask);
}

FLOAT_ABI_FIX void gl_light_model_f(GLenum pname, GLfloat param) {
    glLightModelf(pname, param);
}

FLOAT_ABI_FIX void gl_light_f_v(GLenum light, GLenum pname, const GLfloat *params) {
    glLightfv(light, pname, params);
}

void gl_normal_pointer(GLenum type, GLsizei stride, const GLvoid *pointer) {
    glNormalPointer(type, stride, pointer);
}

void gl_stencil_op(GLenum fail, GLenum zfail, GLenum zpass) {
    glStencilOp(fail, zfail, zpass);
}

void gl_attach_shader(GLuint program, GLuint shader) {
    glAttachShader(program, shader);
}

void gl_clear_stencil(GLint s) {
    glClearStencil(s);
}

unsigned long gles_shader_created, gles_shader_compiled, gles_program_created;
static int g_shader_fail_reported, g_link_fail_reported;

/* GLSL ES sources carry "precision mediump float;" and "#version 100", both of
   which a desktop GLSL compiler rejects.  Strip those directives so the
   library's ES shaders compile on the desktop GL context we present. */
/* GLSL ES -> desktop GLSL 1.20 adapter.
   The engine's shaders are written for GLES2 with a few preprocessor
   conventions: "#version 100", "precision mediump float;", inline lowp/mediump/
   highp qualifiers and the gem type alias "MAT4".  A desktop compiler rejects
   all of those, so the source is normalised before it is handed to the driver. */
static const GLchar *es_sanitize(const GLchar *src) {
    static char *out = NULL;
    static size_t cap = 0;
    size_t need, n = 0, i = 0;
    if (!src) return "";
    need = strlen(src) * 2 + 512;
    if (need > cap) {
        free(out);
        out = (char *)malloc(need);
        cap = out ? need : 0;
        if (!out) return src;
    }
    n = (size_t)snprintf(out, cap, "#version 120\n");
    while (src[i] && n < cap - 2) {
        size_t ls = i, le, p2;
        while (src[i] && src[i] != '\n') i++;
        le = i;
        while (ls < le && (src[ls] == ' ' || src[ls] == '\t')) ls++;
        if (src[ls] == '#' &&
            (strncmp(src + ls, "#version", 8) == 0 ||
             strncmp(src + ls, "#extension", 10) == 0)) {
            /* dropped */
        } else if (strncmp(src + ls, "precision", 9) == 0) {
            /* dropped */
        } else {
            /* copy the line, dropping inline precision qualifiers and MAT4 */
            p2 = ls;
            while (p2 < le && n < cap - 8) {
                int skip = 0;
                if (p2 == 0 || !isalnum((unsigned char)src[p2 - 1])) {
                    if (strncmp(src + p2, "mediump", 7) == 0) skip = 7;
                    else if (strncmp(src + p2, "highp", 5) == 0) skip = 5;
                    else if (strncmp(src + p2, "lowp", 4) == 0) skip = 4;
                    else if (strncmp(src + p2, "MAT4", 4) == 0) skip = -4;
                }
                if (skip > 0) {
                    p2 += (size_t)skip;
                    if (p2 < le && src[p2] == ' ') p2++;
                    continue;
                }
                if (skip == -4) {
                    memcpy(out + n, "mat4", 4);
                    n += 4;
                    p2 += 4;
                    continue;
                }
                out[n++] = src[p2++];
            }
        }
        if (src[i] == '\n' && n < cap - 2) out[n++] = '\n';
        if (src[i]) i++;
    }
    out[n] = '\0';
    /* The Pocket Edition shader set is written for GLES2 and leans on helpers
       that live in util.h (#if __VERSION__ >= 300 ... #else ... #endif).  When
       the asset loader hands us a shader whose util.h block was cut short, the
       compiler only reports "missing #endif" and every world shader fails, which
       leaves a black window.  Balance the conditionals and provide the helpers
       that the GLES2 branch would have defined. */
    {
        int opens = 0, closes = 0;
        const char *p = out;
        char *q;
        while ((p = strstr(p, "#if")) != NULL) { opens++; p += 3; }
        p = out;
        while ((p = strstr(p, "#endif")) != NULL) { closes++; p += 6; }
        while (closes < opens && n < cap - 10) {
            memcpy(out + n, "#endif\n", 7);
            n += 7;
            closes++;
        }
        if (strstr(out, "texture2D_AA") && !strstr(out, "#define texture2D_AA")) {
            /* util.h only defines this helper for GLSL 3.0 (__VERSION__ >= 300).
               The sanitizer pins the shaders to "#version 120" so that branch is
               preprocessed away while the body still calls it - a plain macro
               sidesteps the sampler precision rules that make a real overload
               fail to match. */
            const char *helper = "#define texture2D_AA(a, b) texture2D(a, b)\n";
            size_t hl = strlen(helper), off = strlen("#version 120\n");
            if (n + hl < cap && n > off) {
                memmove(out + off + hl, out + off, n - off + 1);
                memcpy(out + off, helper, hl);
                n += hl;
            }
        }
        q = out + n;
        *q = '\0';
    }
    return out;
}

void gl_compile_shader(GLuint shader) {
    GLint ok = 0;
    glCompileShader(shader);
    gles_shader_compiled++;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok && g_shader_fail_reported < 4) {
        GLchar log[600];
        GLsizei len = 0;
        g_shader_fail_reported++;
        glGetShaderInfoLog(shader, sizeof(log), &len, log);
        printf("glsl: compile FAILED shader=%u log=%s\n", shader, log);
        fflush(stdout);
    }
}

GLuint gl_create_program() {
    gles_program_created++;
    return glCreateProgram();
}

GLuint gl_create_shader(GLenum type) {
    gles_shader_created++;
    if (gles_shader_created <= 3)
        printf("glsl: create_shader type=0x%x\n", (unsigned)type);
    return glCreateShader(type);
}

void gl_delete_program(GLuint program) {
    glDeleteProgram(program);
}

void gl_enable_vertex_attrib_array(GLuint index) {
    glEnableVertexAttribArray(index);
}

void gl_get_active_attrib(GLuint program, GLuint index, GLsizei bufSize, GLsizei *length, GLint *size, GLenum *type, GLchar *name) {
    glGetActiveAttrib(program, index, bufSize, length, size, type, name);
}

void gl_get_active_uniform(GLuint program, GLuint index, GLsizei bufSize, GLsizei *length, GLint *size, GLenum *type, GLchar *name) {
    glGetActiveUniform(program, index, bufSize, length, size, type, name);
}

GLint gl_get_attrib_location(GLuint program, const GLchar *name) {
    return glGetAttribLocation(program, name);
}

void gl_get_program_info_log(GLuint program, GLsizei bufSize, GLsizei *length, GLchar *infoLog) {
    glGetProgramInfoLog(program, bufSize, length, infoLog);
}

void gl_get_program_i_v(GLuint program, GLenum pname, GLint *params) {
    glGetProgramiv(program, pname, params);
}

void gl_get_shader_info_log(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *infoLog) {
    glGetShaderInfoLog(shader, bufSize, length, infoLog);
}

void gl_get_shader_i_v(GLuint shader, GLenum pname, GLint *params) {
    glGetShaderiv(shader, pname, params);
}

void gl_get_shader_precision_format(GLenum shadertype, GLenum precisiontype, GLint *range, GLint *precision) {
    glGetShaderPrecisionFormat(shadertype, precisiontype, range, precision);
}

GLint gl_get_uniform_location(GLuint program, const GLchar *name) {
    return glGetUniformLocation(program, name);
}

void gl_link_program(GLuint program) {
    GLint ok = 0;
    glLinkProgram(program);
    glGetProgramiv(program, 0x8B82 /*GL_LINK_STATUS*/, &ok);
    if (!ok && g_link_fail_reported < 4) {
        GLchar log[600];
        GLsizei len = 0;
        g_link_fail_reported++;
        glGetProgramInfoLog(program, sizeof(log), &len, log);
        printf("glsl: link FAILED program=%u log=%s\n", program, log);
        fflush(stdout);
    }
}

void gl_release_shader_compiler() {
    glReleaseShaderCompiler();
}

void gl_shader_source(GLuint shader, GLsizei count, const GLchar *const *string, const GLint *length) {
    GLchar *joined;
    const GLchar *clean = NULL;
    int i, total = 0;
    if (count <= 0 || !string) return;
    for (i = 0; i < count; i++) total += (int)strlen(string[i]);
    joined = (GLchar *)malloc(total + 2);
    if (!joined) { glShaderSource(shader, count, string, length); return; }
    joined[0] = '\0';
    for (i = 0; i < count; i++) strcat(joined, string[i]);
    clean = es_sanitize(joined);
    glShaderSource(shader, 1, &clean, NULL);
    if (gles_shader_created <= 2) {
        int k;
        printf("glsl: source len=%d\n", total);
        for (k = 0; k < 3 && clean[k * 200]; k++)
            printf("glsl: l%d %.*s\n", k, 190, clean + k * 200);
    }
    free(joined);
}

FLOAT_ABI_FIX void gl_uniform_1_f_v(GLint location, GLsizei count, const GLfloat *value) {
    glUniform1fv(location, count, value);
}

void gl_uniform_1_i_v(GLint location, GLsizei count, const GLint *value) {
    glUniform1iv(location, count, value);
}

FLOAT_ABI_FIX void gl_uniform_2_f_v(GLint location, GLsizei count, const GLfloat *value) {
    glUniform2fv(location, count, value);
}

void gl_uniform_2_i_v(GLint location, GLsizei count, const GLint *value) {
    glUniform2iv(location, count, value);
}

FLOAT_ABI_FIX void gl_uniform_3_f_v(GLint location, GLsizei count, const GLfloat *value) {
    glUniform3fv(location, count, value);
}

void gl_uniform_3_i_v(GLint location, GLsizei count, const GLint *value) {
    glUniform3iv(location, count, value);
}

FLOAT_ABI_FIX void gl_uniform_4_f_v(GLint location, GLsizei count, const GLfloat *value) {
    glUniform4fv(location, count, value);
}

void gl_uniform_4_i_v(GLint location, GLsizei count, const GLint *value) {
    glUniform4iv(location, count, value);
}

FLOAT_ABI_FIX void gl_uniform_matrix_2_f_v(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    glUniformMatrix2fv(location, count, transpose, value);
}

FLOAT_ABI_FIX void gl_uniform_matrix_3_f_v(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    glUniformMatrix3fv(location, count, transpose, value);
}

int gles_nan_report = 0;
/* Uniform state is per program and holds nothing but the value we hand it, so
   re-uploading a matrix that is bit-for-bit identical to what that program
   already has is pure waste - and the model-view-projection matrix is pushed
   once per draw call.  Keyed by (program, location) and compared by value, so a
   hit can only ever mean "the GL state is already exactly this". */
static struct { GLuint prog; GLint loc; GLfloat v[16]; unsigned char valid; } gc_uni4[64];
FLOAT_ABI_FIX void gl_uniform_matrix_4_f_v(GLint location, GLsizei count, GLboolean transpose, const GLfloat *value) {
    if (count == 1 && value && !transpose && !gc_flag(&gc_nocache, "NINE_NOCACHE")) {
        unsigned s = (unsigned)(((GLuint)location * 2654435761u) ^ (gc_cur_prog * 40503u)) & 63u;
        struct { GLuint prog; GLint loc; GLfloat v[16]; unsigned char valid; } *e = &gc_uni4[s];
        if (e->valid && e->loc == location && e->prog == gc_cur_prog &&
            memcmp(e->v, value, 16 * sizeof(GLfloat)) == 0) {
            gles_dup[4]++;
            return;
        }
        e->valid = 1; e->loc = location; e->prog = gc_cur_prog;
        memcpy(e->v, value, 16 * sizeof(GLfloat));
    }
    if (gles_nan_report && value && count == 1) {
        int k, bad = 0;
        for (k = 0; k < 16; k++) {
            if (!(value[k] >= -1e30f && value[k] <= 1e30f)) bad = 1;
        }
        if (bad && gles_nan_report <= 6) {
            gles_nan_report++;
            printf("unifnan#%d: loc=%d ret=%p off=0x%x prog=%d v=%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g,%.4g\n",
                   gles_nan_report, (int)location, __builtin_return_address(0),
                   (unsigned)((uintptr_t)__builtin_return_address(0) - g_so_base),
                   (int)({ GLint q = 0; glGetIntegerv(GL_CURRENT_PROGRAM, &q); q; }),
                   value[0], value[1], value[2], value[3],
                   value[4], value[5], value[6], value[7]);
            fflush(stdout);
        }
    }
    if (gles_fix_nan && value && count == 1) {
        int k, bad = 0;
        for (k = 0; k < 16; k++) {
            if (!(value[k] >= -1e30f && value[k] <= 1e30f)) { bad = 1; break; }
        }
        if (bad && gles_vp_w > 0 && gles_vp_h > 0) {
            static GLfloat ortho[16] = {0};
            ortho[0] = 2.0f / (GLfloat)gles_vp_w;
            ortho[5] = -2.0f / (GLfloat)gles_vp_h;
            ortho[10] = -1.0f;
            ortho[12] = -1.0f;
            ortho[13] = 1.0f;
            ortho[15] = 1.0f;
            if (gles_nanfix_count < 3) {
                gles_nanfix_count++;
                printf("nanfix#%d: prog=%d loc=%d -> ortho %dx%d\n",
                       gles_nanfix_count,
                       (int)({ GLint q = 0; glGetIntegerv(GL_CURRENT_PROGRAM, &q); q; }),
                       (int)location, gles_vp_w, gles_vp_h);
                fflush(stdout);
            }
            glUniformMatrix4fv(location, count, transpose, ortho);
            return;
        }
    }
    glUniformMatrix4fv(location, count, transpose, value);
}

void gl_use_program(GLuint program) {
    if (gc_cur_prog_valid && gc_cur_prog == program && !gc_flag(&gc_nocache, "NINE_NOCACHE")) {
        gles_dup[2]++;
        return;
    }
    gc_cur_prog = program;
    gc_cur_prog_valid = 1;
    glUseProgram(program);
}

void gl_vertex_attrib_pointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer) {
    /* Attribute pointer state belongs to the bound array buffer, and the port
       never uses VAOs, so it is global - which makes the (buffer, index) pair a
       sound key.  The engine re-issues the identical pointer set for every chunk
       draw, and each one goes through the driver's state validation. */
    if (!gc_flag(&gc_nocache, "NINE_NOCACHE") && index < 16) {
        struct gc_attr_s { GLuint buf, idx; GLint size; GLenum type; GLsizei stride; const void *ptr; GLboolean norm; unsigned char valid; } *e =
            (struct gc_attr_s *)&gc_attr[index];
        if (e->valid && e->buf == gles_bound_array_buffer && e->idx == index &&
            e->size == size && e->type == type && e->stride == stride &&
            e->ptr == pointer && e->norm == normalized) {
            gles_dup[5]++;
            return;
        }
        e->valid = 1; e->buf = gles_bound_array_buffer; e->idx = index;
        e->size = size; e->type = type; e->stride = stride;
        e->ptr = pointer; e->norm = normalized;
    }
    glVertexAttribPointer(index, size, type, normalized, stride, pointer);
}

void gl_stencil_func_separate(GLenum face, GLenum func, GLint ref, GLuint mask) {
    glStencilFuncSeparate(face, func, ref, mask);
}

void gl_stencil_op_separate(GLenum face, GLenum sfail, GLenum dpfail, GLenum dppass) {
    glStencilOpSeparate(face, sfail, dpfail, dppass);
}

void gl_delete_shader(GLuint shader) {
    glDeleteShader(shader);
}

void gl_uniform_1_i(GLint location, GLint v0) {
    glUniform1i(location, v0);
}

void gl_buffer_sub_data(GLenum target, GLintptr offset, GLsizeiptr size, const void *data) {
    if (!gl_guard_check("glBufferSubData", data, (unsigned int)size)) return;
    glBufferSubData(target, offset, size, data);
}

/* ---- GLES2 补充 (转发到桌面 GL) ---- */
void gl_bind_attrib_location(GLuint program, GLuint index, const GLchar *name) {
    glBindAttribLocation(program, index, name);
}

void gl_compressed_tex_image_2_d(GLenum target, GLint level, GLenum internalformat, GLsizei width, GLsizei height, GLint border, GLsizei imageSize, const GLvoid *data) {
    if (!gl_guard_check("glCompressedTexImage2D", data, (unsigned int)imageSize)) return;
    glCompressedTexImage2D(target, level, internalformat, width, height, border, imageSize, data);
}

void gl_compressed_tex_sub_image_2_d(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const GLvoid *data) {
    if (!gl_guard_check("glCompressedTexSubImage2D", data, (unsigned int)imageSize)) return;
    glCompressedTexSubImage2D(target, level, xoffset, yoffset, width, height, format, imageSize, data);
}

void gl_pixel_store_i(GLenum pname, GLint param) {
    glPixelStorei(pname, param);
}

void gl_front_face(GLenum mode) {
    glFrontFace(mode);
}

void gl_finish() {
    glFinish();
}

void gl_flush() {
    glFlush();
}

void gl_detach_shader(GLuint program, GLuint shader) {
    glDetachShader(program, shader);
}

void gl_disable_vertex_attrib_array(GLuint index) {
    glDisableVertexAttribArray(index);
}

void gl_validate_program(GLuint program) {
    /* Validation runs the whole pipeline through the driver's checker; it is
       meant for debugging a new program, not for every frame.  Kept, but
       counted so the cost shows up in the profile. */
    gles_dup[3]++;
    glValidateProgram(program);
}

FLOAT_ABI_FIX void gl_vertex_attrib_1_f(GLuint index, GLfloat x) {
    glVertexAttrib1f(index, x);
}

FLOAT_ABI_FIX void gl_vertex_attrib_2_f(GLuint index, GLfloat x, GLfloat y) {
    glVertexAttrib2f(index, x, y);
}

FLOAT_ABI_FIX void gl_vertex_attrib_3_f(GLuint index, GLfloat x, GLfloat y, GLfloat z) {
    glVertexAttrib3f(index, x, y, z);
}

FLOAT_ABI_FIX void gl_vertex_attrib_4_f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w) {
    glVertexAttrib4f(index, x, y, z, w);
}

FLOAT_ABI_FIX void gl_vertex_attrib_4_f_v(GLuint index, const GLfloat *v) {
    glVertexAttrib4fv(index, v);
}

/* GL queries return pipeline state, so on some drivers each one waits for the
   GPU to catch up.  A few thousand of them per second is invisible until a
   status read lands on a busy queue, so the total time spent in queries is
   accumulated here and reported with the frame profile. */
double gles_query_ms;
unsigned long gles_query_n;
static double gles_query_now(void) {
#ifdef _WIN32
    LARGE_INTEGER c;
    static double f;
    if (!f) { QueryPerformanceFrequency(&c); f = (double)c.QuadPart; }
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / f;
#else
    return 0.0;
#endif
}

void gl_get_integer_v(GLenum pname, GLint *params) {
    double q0 = gles_query_now();
    glGetIntegerv(pname, params);
    gles_query_ms += gles_query_now() - q0;
    ++gles_query_n;
}

FLOAT_ABI_FIX void gl_sample_coverage(GLfloat value, GLboolean invert) {
    glSampleCoverage(value, invert);
}

void gl_blend_equation(GLenum mode) {
    glBlendEquation(mode);
}

void gl_blend_func_separate(GLenum sfactorRGB, GLenum dfactorRGB, GLenum sfactorAlpha, GLenum dfactorAlpha) {
    glBlendFuncSeparate(sfactorRGB, dfactorRGB, sfactorAlpha, dfactorAlpha);
}

FLOAT_ABI_FIX void gl_blend_color(GLclampf red, GLclampf green, GLclampf blue, GLclampf alpha) {
    glBlendColor(red, green, blue, alpha);
}

void gl_stencil_mask_separate(GLenum face, GLuint mask) {
    glStencilMaskSeparate(face, mask);
}

void gl_copy_tex_image_2_d(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border) {
    glCopyTexImage2D(target, level, internalformat, x, y, width, height, border);
}

void gl_get_boolean_v(GLenum pname, GLboolean *params) {
    glGetBooleanv(pname, params);
}

void gl_get_shader_source(GLuint shader, GLsizei bufSize, GLsizei *length, GLchar *source) {
    glGetShaderSource(shader, bufSize, length, source);
}

FLOAT_ABI_FIX void gl_clear_depth_f(GLclampf depth) {
    glClearDepth((GLdouble)depth);
}

void gl_blend_equation_separate(GLenum modeRGB, GLenum modeAlpha) {
    glBlendEquationSeparate(modeRGB, modeAlpha);
}

/* ===== MCPE 0.14+ (GLES2 / mce renderer) implementations ===== */
void gl_bind_framebuffer(GLenum target, GLuint framebuffer) {
    glBindFramebuffer(target, framebuffer);
}

void gl_bind_renderbuffer(GLenum target, GLuint renderbuffer) {
    glBindRenderbuffer(target, renderbuffer);
}

GLenum gl_check_framebuffer_status(GLenum target) {
    return glCheckFramebufferStatus(target);
}

void gl_delete_framebuffers(GLsizei n, const GLuint *framebuffers) {
    glDeleteFramebuffers(n, framebuffers);
}

void gl_delete_renderbuffers(GLsizei n, const GLuint *renderbuffers) {
    glDeleteRenderbuffers(n, renderbuffers);
}

void gl_framebuffer_renderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer) {
    glFramebufferRenderbuffer(target, attachment, renderbuffertarget, renderbuffer);
}

void gl_framebuffer_texture_2_d(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level) {
    glFramebufferTexture2D(target, attachment, textarget, texture, level);
}

void gl_gen_framebuffers(GLsizei n, GLuint *framebuffers) {
    glGenFramebuffers(n, framebuffers);
}

void gl_gen_renderbuffers(GLsizei n, GLuint *renderbuffers) {
    glGenRenderbuffers(n, renderbuffers);
}

void gl_renderbuffer_storage(GLenum target, GLenum internalformat, GLsizei width, GLsizei height) {
    glRenderbufferStorage(target, internalformat, width, height);
}

void gl_get_tex_parameter_iv(GLenum target, GLenum pname, GLint *params) {
    glGetTexParameteriv(target, pname, params);
}

GLboolean gl_is_texture(GLuint texture) {
    return glIsTexture(texture);
}
