/* Opt-in, allocation-free, single-line progress shared by host/WASI tools. */
#ifndef XH_PROGRESS_H
#define XH_PROGRESS_H
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
static inline int xh_progress_enabled(void) {
    const char *s = getenv("XHCC_PROGRESS");
    return s && s[0] == '1' && !s[1];
}
static inline unsigned xh_progress_number(const char *name, unsigned fallback) {
    const char *s = getenv(name); unsigned n = 0;
    if (!s || !*s) return fallback;
    for (; *s; ++s) {
        unsigned d = (unsigned char)*s - '0';
        if (d > 9 || n > (UINT_MAX - d) / 10) return fallback;
        n = n * 10 + d;
    }
    return n ? n : fallback;
}
/* Quote and escape controls without a path-sized scratch buffer or truncation. */
static inline void xh_progress_path(const char *path) {
    const unsigned char *s = (const unsigned char *)(path ? path : "-");
    fputc('"', stderr);
    for (; *s; ++s) {
        if (*s == '"' || *s == '\\') { fputc('\\', stderr); fputc(*s, stderr); }
        else if (*s < 32 || *s == 127) fprintf(stderr, "\\x%02x", (unsigned)*s);
        else fputc(*s, stderr);
    }
    fputc('"', stderr);
}
static inline void xh_progress_stage(const char *tool, const char *phase,
                                     const char *state, const char *path) {
    fprintf(stderr, "progress: %s phase=%s %s path=", tool, phase, state);
    xh_progress_path(path); fputc('\n', stderr); fflush(stderr);
}
#endif
