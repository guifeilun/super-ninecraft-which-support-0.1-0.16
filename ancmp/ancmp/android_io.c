#include "android_io.h"
#include <stdlib.h>
#include <stdarg.h>
#include <errno.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include "linker_format.h"

/* stdin, stdout, stderr */
android_file_t android_sf[3];

static FILE *get_fp(custom_file_t *stream) {
    if (stream == NULL) {
        return NULL;
    }
    if (stream == (custom_file_t *)(&android_sf[0])) {
        return stdin;
    }
    if (stream == (custom_file_t *)(&android_sf[1])) {
        return stdout;
    }
    if (stream == (custom_file_t *)(&android_sf[2])) {
        return stderr;
    }
    return stream->file;
}

/* The engine reads the stream state straight out of `_flags`, the way bionic
   keeps it: `__SEOF` there is how a short read is told apart from a real I/O
   error.  This table is built by hand around a native FILE, so the bits have to
   be maintained by hand too - left at zero, the end of any file looks like a
   failure.  LevelDB asks exactly that question when it reads a world's
   database, and a freshly created world then reports its own CURRENT file as
   unreadable. */
#define NC_SEOF 0x0020
#define NC_SERR 0x0040

static void nc_sync_flags(custom_file_t *stream) {
    FILE *fp;
    int flags;
    if (stream == NULL || stream == (custom_file_t *)(&android_sf[0]) ||
        stream == (custom_file_t *)(&android_sf[1]) ||
        stream == (custom_file_t *)(&android_sf[2])) {
        return;
    }
    fp = stream->file;
    if (fp == NULL) {
        return;
    }
    flags = stream->afile._flags & ~(NC_SEOF | NC_SERR);
    if (feof(fp)) flags |= NC_SEOF;
    if (ferror(fp)) flags |= NC_SERR;
    stream->afile._flags = (short)flags;
}

static void nc_clear_flags(custom_file_t *stream) {
    if (stream == NULL || stream == (custom_file_t *)(&android_sf[0]) ||
        stream == (custom_file_t *)(&android_sf[1]) ||
        stream == (custom_file_t *)(&android_sf[2])) {
        return;
    }
    stream->afile._flags = (short)(stream->afile._flags & ~(NC_SEOF | NC_SERR));
}

/* gnustl's std::random_device opens /dev/urandom and throws
   std::runtime_error("random_device::random_device(const std::string&)")
   when that fails - which on Windows it always does.  0.16 no longer exports
   `_M_init`, so the exception cannot be intercepted any more; what can be
   fixed is the open itself.  Feed it a rotating scratch file of fresh bytes
   instead: the engine only wants a seed, and the file is deleted again on the
   next N-th open so nothing accumulates. */
#define NC_URANDOM_SLOTS 8
static int nc_urandom_n;

static unsigned int nc_urandom_mix(unsigned int x) {
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

static FILE *nc_urandom_open(int slot, const char *real_mode) {
    char path[260];
    unsigned char buf[1024];
    static unsigned int state = 0x12345678u;
    FILE *fp;
    size_t i;
    int k;

    snprintf(path, sizeof(path), "%s\\nc_urandom_%lu_%d.bin",
             getenv("TEMP") ? getenv("TEMP") : ".", (unsigned long)GetCurrentProcessId(), slot);
    if (getenv("NINE_IO_DEBUG")) {
        printf("urandom: open [%s]\n", path);
        fflush(stdout);
    }
    remove(path);

    state ^= (unsigned int)GetTickCount();
    state ^= (unsigned int)(uintptr_t)&path;
    state = nc_urandom_mix(state ^ (unsigned int)slot);
    for (i = 0; i < sizeof(buf); i++) {
        state = nc_urandom_mix(state + (unsigned int)i);
        buf[i] = (unsigned char)(state >> 13);
    }
    fp = fopen(path, "wb");
    if (fp == NULL) {
        return NULL;
    }    k = (int)fwrite(buf, 1, sizeof(buf), fp);
    fclose(fp);
    (void)k;
    return fopen(path, real_mode);
}

custom_file_t *android_fopen(const char *filename, const char *mode) {
    char *real_mode = (char *)mode;
    FILE *file;

    if (strcmp(mode, "r") == 0) {
        real_mode = "rb";
    } else if (strcmp(mode, "r+") == 0) {
        real_mode = "r+b";
    } else if (strcmp(mode, "w") == 0) {
        real_mode = "wb";
    } else if (strcmp(mode, "w+") == 0) {
        real_mode = "w+b";
    } else if (strcmp(mode, "a") == 0) {
        real_mode = "ab";
    } else if (strcmp(mode, "a+") == 0) {
        real_mode = "a+b";
    }
    if (filename && (!strcmp(filename, "/dev/urandom") || !strcmp(filename, "/dev/random"))) {
        file = nc_urandom_open(nc_urandom_n++ % NC_URANDOM_SLOTS, "rb");
    } else {
        file = fopen(filename, real_mode);
    }
    if (file) {
        custom_file_t *cfile = (custom_file_t *)malloc(sizeof(custom_file_t));
        if (cfile == NULL) {
            return NULL;
        }
        cfile->file = file;
        memset(&cfile->afile, 0, sizeof(cfile->afile));
        cfile->afile._file = (short)fileno(file);
        cfile->afile._flags = 0;
        return cfile;
    }
    return NULL;
}

custom_file_t *android_fdopen(int fd, const char *mode) {
    char *real_mode = (char *)mode;
    FILE *file;

    if (strcmp(mode, "r") == 0) {
        real_mode = "rb";
    } else if (strcmp(mode, "r+") == 0) {
        real_mode = "r+b";
    } else if (strcmp(mode, "w") == 0) {
        real_mode = "wb";
    } else if (strcmp(mode, "w+") == 0) {
        real_mode = "w+b";
    } else if (strcmp(mode, "a") == 0) {
        real_mode = "ab";
    } else if (strcmp(mode, "a+") == 0) {
        real_mode = "a+b";
    }
    file = fdopen(fd, real_mode);
    if (file) {
        custom_file_t *cfile = (custom_file_t *)malloc(sizeof(custom_file_t));
        if (cfile == NULL) {
            fclose(file);
            return NULL;
        }
        cfile->file = file;
        memset(&cfile->afile, 0, sizeof(cfile->afile));
        cfile->afile._file = (short)fileno(file);
        cfile->afile._flags = 0;
        return cfile;
    }
    return NULL;
}

int android_fclose(custom_file_t *stream) {
    if (stream != NULL) {
        FILE *fp = get_fp(stream);
        if (fp != stdin && fp != stdout && fp != stderr) {
            int ret = fclose(fp);
            free(stream);
            return ret;
        }
        
    }
    return -1;
}

int android_putc(int c, custom_file_t *stream) {
    return putc(c, get_fp(stream));
}

int android_fputs(const char *s, custom_file_t *stream) {
    return fputs(s, get_fp(stream));
}

int android_ungetc(int c, custom_file_t *stream) {
    return ungetc(c, get_fp(stream));
}

size_t android_fread(void *ptr, size_t size, size_t nmemb, custom_file_t *stream) {
    size_t ret = fread(ptr, size, nmemb, get_fp(stream));
    nc_sync_flags(stream);
    return ret;
}

size_t android_fwrite(const void *ptr, size_t size, size_t nmemb, custom_file_t *stream) {
    size_t ret = fwrite(ptr, size, nmemb, get_fp(stream));
    nc_sync_flags(stream);
    return ret;
}

long android_ftell(custom_file_t *stream) {
    return ftell(get_fp(stream));
}

int android_fgetpos(custom_file_t *stream, android_fpos_t *pos) {
    fpos_t tmp;
    int ret = fgetpos(get_fp(stream), &tmp);
    memcpy(pos, &tmp, (sizeof(fpos_t) > sizeof(android_fpos_t)) ? sizeof(android_fpos_t) : sizeof(fpos_t));
    return ret;
}

int android_fsetpos(custom_file_t *stream, const android_fpos_t *pos) {
    fpos_t tmp;
    memcpy(&tmp, pos, (sizeof(fpos_t) > sizeof(android_fpos_t)) ? sizeof(android_fpos_t) : sizeof(fpos_t));
    return fsetpos(get_fp(stream), &tmp);
}

int android_fseek(custom_file_t *stream, long offset, int whence) {
    int ret = fseek(get_fp(stream), offset, whence);
    if (ret == 0) nc_clear_flags(stream);
    return ret;
}

int android_fflush(custom_file_t *stream) {
    int ret = fflush(get_fp(stream));
    if (ret != 0) nc_sync_flags(stream);
    return ret;
}

int android_setvbuf(custom_file_t *stream, char *buf, int mode, size_t size) {
    return setvbuf(get_fp(stream), buf, mode, size);
}

int android_getc(custom_file_t *stream) {
    int ret = getc(get_fp(stream));
    nc_sync_flags(stream);
    return ret;
}

int android_fprintf(custom_file_t *stream, const char *format, ...) {
    va_list args;
    int ret;

    va_start(args, format);
    ret = vfprintf(get_fp(stream), format, args);
    va_end(args);
    return ret;
}

int android_fscanf(custom_file_t *stream, const char *format, ...) {
    va_list args;
    int ret;

    va_start(args, format);
    ret = vfscanf(get_fp(stream), format, args);
    va_end(args);
    return ret;
}

char *android_fgets(char *s, int n, custom_file_t *stream) {
    char *ret = fgets(s, n, get_fp(stream));
    nc_sync_flags(stream);
    return ret;
}

int android_fputc(int c, custom_file_t *stream) {
    return fputc(c, get_fp(stream));
}

android_wint_t android_putwc(android_wchar_t wc, custom_file_t *stream) {
    return (android_wint_t)fputc((char)wc, get_fp(stream));
}

android_wint_t android_ungetwc(android_wint_t wc, custom_file_t *stream) {
	return (android_wint_t)ungetc((char)wc, get_fp(stream));
}

android_wint_t android_getwc(custom_file_t *stream) {
    return (android_wint_t)fgetc(get_fp(stream));
}

int android_ferror(custom_file_t *stream) {
    return ferror(get_fp(stream));
}

int android_feof(custom_file_t *stream) {
    return feof(get_fp(stream));
}
