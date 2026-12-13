/* Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>
 * SPDX-License-Identifier: MIT */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif
#include "xh_resource_manifest.h"
#include "xh_progress.h"
#include "xh_sha256.h"
#include "flash_fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#include <time.h>
#include <limits.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

#define RM_BYTES (1024u * 1024u)
#define RM_RECORDS 8192u
#define RM_OUTPUTS 512u
#define RM_DIRS 512u
#define RM_PATH 511u
#define RM_BUCKETS 2048u
#ifdef __wasi__
#define RM_CLOCK_KIND "monotonic"
#else
#define RM_CLOCK_KIND "cpu"
#endif
/* Allocation headers count toward the bound; libc metadata does not. */
typedef union MemHead { size_t size; void *alignment; long double ld; } MemHead;
typedef struct Failure {
    const char *operation, *allocation;
    char path[RM_PATH + 1];
    int saved_errno;
    unsigned long winerror, actual;
    const char *actual_kind;
    uint64_t bytes_read;
    uint64_t expected_bytes;
    int expected_known;
} Failure;
static void failure(Failure *d, const char *op, const char *path, int err) {
    if (d->operation) return;
    d->operation = op; d->saved_errno = err;
    snprintf(d->path, sizeof(d->path), "%s", path ? path : "-");
}
typedef struct Budget { size_t live; Failure *failure; const char *path; } Budget;
/* next fits the existing pointer-alignment padding on 32/64-bit targets.
 * Bucket links are one-based; zero is empty, 8192 remains representable. */
typedef struct Record { char *path; uint16_t next; unsigned char kind; } Record;
typedef struct Progress {
    unsigned every, interval; size_t files_bytes;
    clock_t start, stat_ticks, open_ticks, read_ticks, hash_ticks, dedup_ticks, dir_ticks;
    int clock_available;
} Progress;
static clock_t stamp(Progress *p) {
    clock_t t; int saved;
    if (!p->clock_available) return (clock_t)-1;
    saved = errno;
#ifdef __wasi__
    /* WASI libc clock() is wall-clock emulation, not process CPU time. */
    { struct timespec ts;
      t = clock_gettime(CLOCK_MONOTONIC, &ts) ? (clock_t)-1 :
          (clock_t)ts.tv_sec * CLOCKS_PER_SEC +
          (clock_t)(ts.tv_nsec / (1000000000L / CLOCKS_PER_SEC)); }
#else
    t = clock();
#endif
    errno = saved;
    if (t == (clock_t)-1) p->clock_available = 0;
    return t;
}
static void ticks(clock_t *total, clock_t start, Progress *p) {
    clock_t end;
    if (!p->clock_available || start == (clock_t)-1) return;
    end = stamp(p);
    if (end != (clock_t)-1 && end >= start) *total += end - start;
}
static double cpu_ms(clock_t t) { return 1000.0 * (double)t / CLOCKS_PER_SEC; }
/* Invalid/zero settings leave diagnostics disabled; no new manifest failure. */
static void progress_init(Progress *p) {
    const char *s = getenv("XHCC_RESOURCE_PROGRESS"); unsigned n = 0;
    memset(p, 0, sizeof(*p));
    if (!s) {
        if (!xh_progress_enabled()) return;
        n = xh_progress_number("XHCC_PROGRESS_EVERY", 16);
    } else {
    if (!*s) return;
    for (; *s; ++s) {
        unsigned d = (unsigned char)*s - '0';
        if (d > 9 || n > (UINT_MAX - d) / 10) return;
        n = n * 10 + d;
    }
    }
    p->every = n;
    p->interval = xh_progress_number("XHCC_PROGRESS_INTERVAL", 1048576);
    if (p->interval < 65536) p->interval = 65536;
    if (n) { p->clock_available = 1; p->start = stamp(p); }
}
static void progress_report(Progress *p, size_t count, const char *path, const char *state, int saved_errno) {
    clock_t elapsed = 0;
    if (!p->every) return;
    ticks(&elapsed, p->start, p);
    fprintf(stderr, "resources: progress %s completed=%lu total=unknown limit=8192 bytes=%lu path=%s time_ms=%.3f "
            "clock=%s stat_time_ms=%.3f open_time_ms=%.3f read_time_ms=%.3f hash_time_ms=%.3f "
            "dedup_time_ms=%.3f dir_time_ms=%.3f errno=%d\n", state,
            (unsigned long)count, (unsigned long)p->files_bytes, path ? path : "-",
            cpu_ms(elapsed), p->clock_available ? RM_CLOCK_KIND : "unavailable", cpu_ms(p->stat_ticks), cpu_ms(p->open_ticks),
            cpu_ms(p->read_ticks), cpu_ms(p->hash_ticks), cpu_ms(p->dedup_ticks),
            cpu_ms(p->dir_ticks), saved_errno);
    fflush(stderr);
}
static uint32_t record_hash(unsigned char kind, const char *path) {
    uint32_t h = (2166136261u ^ kind) * 16777619u;
    const unsigned char *s = (const unsigned char *)path;
    while (*s) h = (h ^ *s++) * 16777619u;
    return h;
}
struct XhResourceSet { size_t count; char *targets[RM_OUTPUTS]; };

static void *take(Budget *b, size_t n) {
    MemHead *p;
    if (n > RM_BYTES - sizeof(*p) || b->live > RM_BYTES - n - sizeof(*p)) {
        failure(b->failure, "alloc", b->path, 0);
        b->failure->allocation = "budget"; return NULL;
    }
    errno = 0; p = (MemHead *)malloc(n + sizeof(*p));
    if (!p) {
        int saved = errno;
        failure(b->failure, "alloc", b->path, saved ? saved : ENOMEM);
        b->failure->allocation = saved ? "allocator" : "allocator_ENOMEM_fallback";
        return NULL;
    }
    p->size = n + sizeof(*p); b->live += p->size;
    return p + 1;
}
static void drop(Budget *b, void *p) {
    if (p) { MemHead *h = (MemHead *)p - 1; if (b) b->live -= h->size; free(h); }
}
static char *copy(Budget *b, const char *s) {
    size_t n = strlen(s) + 1; char *p = (char *)take(b, n);
    if (p) memcpy(p, s, n);
    return p;
}
static int fail(char *e, size_t cap, const char *why, const char *path) {
    if (e && cap) snprintf(e, cap, "resources: %s%s%s", why, path ? ": " : "", path ? path : "");
    return -1;
}
/* Reject malformed UTF-8, including overlong encodings, surrogates and >U+10ffff. */
static int utf8(const unsigned char *p) {
    while (*p) {
        uint32_t c; unsigned n, i;
        if (*p < 0x80) { ++p; continue; }
        if (*p >= 0xc2 && *p <= 0xdf) { c = *p & 31; n = 1; }
        else if (*p >= 0xe0 && *p <= 0xef) { c = *p & 15; n = 2; }
        else if (*p >= 0xf0 && *p <= 0xf4) { c = *p & 7; n = 3; }
        else return 0;
        ++p;
        for (i = 0; i < n; ++i) { if ((*p & 0xc0) != 0x80) return 0; c = (c << 6) | (*p++ & 63); }
        if ((n == 1 && c < 0x80) || (n == 2 && c < 0x800) ||
            (n == 3 && c < 0x10000) || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff)) return 0;
    }
    return 1;
}
static int valid_path(const char *p) {
    size_t n = strlen(p);
    return n && n <= RM_PATH && p[0] != '/' && !strpbrk(p, "\\:\t\r\n") && utf8((const unsigned char *)p);
}
static int valid_hex(const char *s) {
    unsigned i;
    if (strlen(s) != 64) return 0;
    for (i = 0; i < 64; ++i) if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}
#ifdef _WIN32
/* Valid UTF-8 needs no more UTF-16 code units than input bytes. */
static int wide_path(const char *path, wchar_t wide[RM_PATH + 1]) {
    if (strlen(path) > RM_PATH) return 0;
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path, -1,
                               wide, RM_PATH + 1) != 0;
}
#endif
static FILE *open_binary(const char *path) {
#ifdef _WIN32
    wchar_t wide[RM_PATH + 1];
    if (!wide_path(path, wide)) return NULL;
    return _wfopen(wide, L"rb");
#else
    return fopen(path, "rb");
#endif
}
/* Do not follow a final symlink/reparse point. Parent paths are trusted author
 * paths, not a filesystem sandbox; concurrent mutation is outside this API. */
static int kind_of(const char *path, Failure *d, int file_size) {
#ifdef _WIN32
    wchar_t wide[RM_PATH + 1]; DWORD attrs;
    (void)file_size;
    if (!wide_path(path, wide)) {
        DWORD saved = GetLastError(); failure(d, "lstat", path, 0); d->winerror = saved; return 0;
    }
    attrs = GetFileAttributesW(wide);
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        DWORD saved = GetLastError(); failure(d, "lstat", path, 0); d->winerror = saved; return 0;
    }
    d->actual = attrs; d->actual_kind = "windows_attrs";
    if (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE)) {
        failure(d, "type", path, 0); return 0;
    }
    /* Attributes do not supply a byte count; avoid an extra filesystem call. */
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 'D' : 'F';
#else
    struct stat st;
    if (lstat(path, &st)) { int saved = errno; failure(d, "lstat", path, saved); return 0; }
    d->actual = (unsigned long)st.st_mode; d->actual_kind = "posix_mode";
    if (S_ISREG(st.st_mode)) {
        if (file_size && st.st_size >= 0) { d->expected_bytes = (uint64_t)st.st_size; d->expected_known = 1; }
        return 'F';
    }
    if (S_ISDIR(st.st_mode)) return 'D';
    failure(d, "type", path, 0); return 0;
#endif
}
/* Keep enumeration native at the boundary; the digest loop consumes UTF-8. */
#ifdef _WIN32
typedef struct Directory {
    HANDLE handle;
    WIN32_FIND_DATAW entry;
    int first;
    char name[RM_PATH + 1];
} Directory;
static int directory_open(Directory *dir, const char *path, Failure *d) {
    wchar_t pattern[RM_PATH + 3]; size_t n;
    if (!wide_path(path, pattern)) { DWORD saved = GetLastError(); failure(d, "directory_open", path, 0); d->winerror = saved; return -1; }
    n = wcslen(pattern); pattern[n++] = L'/'; pattern[n++] = L'*'; pattern[n] = 0;
    dir->handle = FindFirstFileW(pattern, &dir->entry); dir->first = 1;
    if (dir->handle == INVALID_HANDLE_VALUE) {
        DWORD saved = GetLastError(); failure(d, "directory_open", path, 0); d->winerror = saved; return -1;
    }
    return 0;
}
static int directory_next(Directory *dir, const char **name, const char *path, Failure *d) {
    if (!dir->first && !FindNextFileW(dir->handle, &dir->entry)) {
        DWORD saved = GetLastError();
        if (saved == ERROR_NO_MORE_FILES) return 0;
        failure(d, "directory_next", path, 0); d->winerror = saved; return -1;
    }
    dir->first = 0;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, dir->entry.cFileName,
                            -1, dir->name, sizeof(dir->name), NULL, NULL)) {
        DWORD saved = GetLastError(); failure(d, "directory_next", path, 0); d->winerror = saved; return -1;
    }
    *name = dir->name; return 1;
}
static int directory_close(Directory *dir) { return FindClose(dir->handle) ? 0 : -1; }
#else
typedef struct Directory { DIR *handle; } Directory;
static int directory_open(Directory *dir, const char *path, Failure *d) {
    dir->handle = opendir(path);
    if (!dir->handle) { int saved = errno; failure(d, "directory_open", path, saved); return -1; }
    return 0;
}
static int directory_next(Directory *dir, const char **name, const char *path, Failure *d) {
    struct dirent *de;
    /* errno is set by readdir on failure, preserved on EOF. */
    errno = 0; de = readdir(dir->handle);
    if (!de) {
        int saved = errno;
        if (!saved) return 0;
        failure(d, "directory_next", path, saved); return -1;
    }
    *name = de->d_name; return 1;
}
static int directory_close(Directory *dir) { return closedir(dir->handle); }
#endif
static int file_hash(const char *path, char hex[65], Progress *p, Failure *d) {
    unsigned char block[4096], digest[32]; size_t n;
    FILE *f; XhSha256 ctx; int type, saved; clock_t t;
    uint64_t reported = 0;
    t = stamp(p); type = kind_of(path, d, 1); ticks(&p->stat_ticks, t, p);
    if (type != 'F') { failure(d, "type", path, 0); return -1; }
    t = stamp(p); f = open_binary(path); saved = errno; ticks(&p->open_ticks, t, p);
    if (!f) { failure(d, "open", path, saved); return -1; }
    t = stamp(p); xh_sha256_init(&ctx); ticks(&p->hash_ticks, t, p);
    for (;;) {
        t = stamp(p); n = fread(block, 1, sizeof(block), f); saved = errno;
        d->bytes_read += n;
        if (ferror(f)) failure(d, "read", path, saved);
        ticks(&p->read_ticks, t, p);
        p->files_bytes += n;
        if (p->every && d->bytes_read - reported >= p->interval) {
            fprintf(stderr, "progress: resources phase=hash reading bytes_read=%llu expected_bytes=",
                    (unsigned long long)d->bytes_read);
            if (d->expected_known) fprintf(stderr, "%llu", (unsigned long long)d->expected_bytes);
            else fputs("unknown", stderr);
            fputs(" path=", stderr); xh_progress_path(path); fputc('\n', stderr); fflush(stderr);
            reported = d->bytes_read;
        }
        if (d->operation || !n) break;
        t = stamp(p); xh_sha256_update(&ctx, block, n); ticks(&p->hash_ticks, t, p);
    }
    if (fclose(f)) { saved = errno; failure(d, "close", path, saved); }
    if (d->operation) return -1;
    t = stamp(p); xh_sha256_final(&ctx, digest); xh_sha256_hex(digest, hex);
    ticks(&p->hash_ticks, t, p); return 0;
}
static int entry_cmp(const void *a, const void *b) {
    /* Skip the type marker: the canonical order is by basename, not type. */
    const char *x = *(const char *const *)a + 2, *y = *(const char *const *)b + 2;
    size_t nx = strlen(x) - 1, ny = strlen(y) - 1;
    int c = memcmp(x, y, nx < ny ? nx : ny);
    return c ? c : (nx > ny) - (nx < ny);
}
static int directory_hash(Budget *b, const char *path, char hex[65], Failure *d) {
    Directory dir; const char *name; char **names = NULL;
    char child[RM_PATH + 1]; unsigned char digest[32]; XhSha256 ctx;
    size_t n = 0, i; int result = -1, type;
    if (kind_of(path, d, 0) != 'D') { failure(d, "type", path, 0); return -1; }
    if (directory_open(&dir, path, d)) return -1;
    names = (char **)take(b, RM_RECORDS * sizeof(*names)); if (!names) goto done;
    for (;;) {
        size_t len;
        int next = directory_next(&dir, &name, path, d);
        if (next < 0) goto done;
        if (!next) break;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        len = strlen(name);
        if (n == RM_RECORDS || !len || strpbrk(name, "\t\r\n\\:") || !utf8((const unsigned char *)name)) goto done;
        if (strlen(path) + 1 + len > RM_PATH) goto done;
        memcpy(child, path, strlen(path)); child[strlen(path)] = '/';
        memcpy(child + strlen(path) + 1, name, len + 1);
        type = kind_of(child, d, 0); if (!type) goto done;
        b->path = child;
        names[n] = (char *)take(b, len + 4); if (!names[n]) goto done;
        names[n][0] = (char)type; names[n][1] = '\t';
        memcpy(names[n] + 2, name, len); names[n][len + 2] = '\n'; names[n][len + 3] = 0; ++n;
    }
    qsort(names, n, sizeof(*names), entry_cmp);
    xh_sha256_init(&ctx);
    for (i = 0; i < n; ++i) xh_sha256_update(&ctx, names[i], strlen(names[i]));
    xh_sha256_final(&ctx, digest); xh_sha256_hex(digest, hex); result = 0;
done:
    if (directory_close(&dir)) {
#ifdef _WIN32
        DWORD saved = GetLastError();
        if (!d->operation) { failure(d, "close", path, 0); d->winerror = saved; }
#else
        int saved = errno; failure(d, "close", path, saved);
#endif
        result = -1;
    }
    if (result && !d->operation) failure(d, "type", path, 0);
    for (i = 0; i < n; ++i) drop(b, names[i]);
    drop(b, names); return result;
}

/* Frozen checkpoints are a private, opt-in state namespace. The wire format is
 * explicitly little endian; no C structure is serialized. */
#define CP_BATCH 64u
#define CP_RECORD 96u
#define CP_HEADER 124u
#define CP_TRAILER 36u
typedef struct CpMeta { uint64_t size, sec; uint32_t ns, precision; int valid; } CpMeta;
typedef struct Checkpoint {
    const char *output, *input;
    char output_dir[RM_PATH + 1], input_dir[RM_PATH + 1];
    unsigned char manifest[32], contract[32], previous[32], old_previous[32];
    unsigned char records[CP_BATCH * CP_RECORD];
    FsSpool spool;
    FILE *old;
    unsigned count, chunk, old_chunk, old_left, old_ordinal;
    size_t completed, reused;
    int resume, stopped, ready, write_failed;
} Checkpoint;
static void cp_put32(unsigned char *p, uint32_t n) { unsigned i; for (i=0;i<4;++i) p[i]=(unsigned char)(n>>(8*i)); }
static uint32_t cp_get32(const unsigned char *p) { unsigned i; uint32_t n=0; for(i=0;i<4;++i)n|=(uint32_t)p[i]<<(8*i);return n; }
static void cp_put64(unsigned char *p, uint64_t n) { unsigned i; for(i=0;i<8;++i)p[i]=(unsigned char)(n>>(8*i)); }
static uint64_t cp_get64(const unsigned char *p) { unsigned i; uint64_t n=0;for(i=0;i<8;++i)n|=(uint64_t)p[i]<<(8*i);return n; }
static void cp_unhex(const char *s, unsigned char *p) { unsigned i;for(i=0;i<32;++i){unsigned a=(unsigned char)s[2*i],b=(unsigned char)s[2*i+1];p[i]=(unsigned char)(((a<='9'?a-'0':a-'a'+10)<<4)|(b<='9'?b-'0':b-'a'+10));} }
static int cp_meta(const char *path, CpMeta *m, Failure *d) {
    memset(m,0,sizeof(*m));
#ifdef _WIN32
    wchar_t wide[RM_PATH+1]; WIN32_FILE_ATTRIBUTE_DATA a; uint64_t t;
    if(!wide_path(path,wide)||!GetFileAttributesExW(wide,GetFileExInfoStandard,&a)){failure(d,"lstat",path,0);d->winerror=GetLastError();return -1;}
    if(a.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DEVICE)){failure(d,"type",path,0);return -1;}
    m->size=((uint64_t)a.nFileSizeHigh<<32)|a.nFileSizeLow;
    t=((uint64_t)a.ftLastWriteTime.dwHighDateTime<<32)|a.ftLastWriteTime.dwLowDateTime;
    if(t<=UINT64_C(116444736000000000))return 0;
    t-=UINT64_C(116444736000000000);
    m->sec=t/10000000u;m->ns=(uint32_t)(t%10000000u)*100u;m->precision=100;
#else
    struct stat st;if(lstat(path,&st)){failure(d,"lstat",path,errno);return -1;}
    if(!S_ISREG(st.st_mode)){failure(d,"type",path,0);return -1;}
    if(st.st_size<0)return 0;
    m->size=(uint64_t)st.st_size;m->sec=(uint64_t)st.st_mtim.tv_sec;m->ns=(uint32_t)st.st_mtim.tv_nsec;m->precision=1;
#endif
    m->valid=m->sec!=0&&m->ns<1000000000u;return m->valid;
}
static int cp_same(const CpMeta *a,const CpMeta *b) { return a->valid&&b->valid&&a->size==b->size&&a->sec==b->sec&&a->ns==b->ns&&a->precision==b->precision; }
/* Canonicalize existing paths only. Failure (including unsupported realpath on
 * a WASI libc) refuses opt-in rather than assuming the paths are disjoint. */
static int cp_canonical(const char *path,char out[RM_PATH+1]) {
#ifdef _WIN32
    wchar_t wide[RM_PATH+1],full[RM_PATH+1];HANDLE h;DWORD n;int r;
    if(!wide_path(path,wide))return 0;
    h=CreateFileW(wide,0,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,NULL);
    if(h==INVALID_HANDLE_VALUE)return 0;
    n=GetFinalPathNameByHandleW(h,full,RM_PATH+1,FILE_NAME_NORMALIZED);CloseHandle(h);
    if(!n||n>RM_PATH)return 0;
    r=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,full,-1,out,RM_PATH+1,NULL,NULL);
    if(!r)return 0;
    { char *p;for(p=out;*p;++p){if(*p=='\\')*p='/';if(*p>='A'&&*p<='Z')*p=(char)(*p+'a'-'A');} }
    return 1;
#else
    char resolved[4096];size_t n;
    if(!realpath(path,resolved))return 0;
    n=strlen(resolved);if(n>RM_PATH)return 0;memcpy(out,resolved,n+1);return 1;
#endif
}
static int cp_under(const char *child,const char *parent) { size_t n=strlen(parent);return !strncmp(child,parent,n)&&(!child[n]||parent[n-1]=='/'||child[n]=='/'); }
static int cp_prefix(const char *prefix,char dir[RM_PATH+1]) {
    char parent[RM_PATH+1];const char *p,*base;size_t n;
    if(!prefix||!*prefix||strlen(prefix)>RM_PATH-40||strpbrk(prefix,"\\:\t\r\n")||!utf8((const unsigned char*)prefix))return 0;
#ifdef _WIN32
    /* Drive-colon absolute Windows spelling is intentionally not accepted;
     * portable relative POSIX spelling resolves through the existing cwd. */
#endif
    p=prefix;while(*p){const char *e=strchr(p,'/');n=e?(size_t)(e-p):strlen(p);if((n==1&&p[0]=='.')||(n==2&&p[0]=='.'&&p[1]=='.')||(!n&&p!=prefix))return 0;if(!e)break;p=e+1;}
    base=strrchr(prefix,'/');if(base){n=(size_t)(base-prefix);if(!base[1])return 0;if(!n)n=1;memcpy(parent,prefix,n);parent[n]=0;}else strcpy(parent,".");
    if(!cp_canonical(parent,dir))return 0;
    {Failure d={0};if(kind_of(parent,&d,0)!='D')return 0;}
    return 1;
}
static int cp_absent(const char *path) {
#ifdef _WIN32
    wchar_t w[RM_PATH+1];DWORD a,e;if(!wide_path(path,w))return 0;a=GetFileAttributesW(w);e=GetLastError();return a==INVALID_FILE_ATTRIBUTES&&(e==ERROR_FILE_NOT_FOUND||e==ERROR_PATH_NOT_FOUND);
#else
    struct stat st;return lstat(path,&st)&&errno==ENOENT;
#endif
}
static int cp_name(char path[RM_PATH+1],const char *prefix,unsigned chunk) { int n=snprintf(path,RM_PATH+1,"%s.%06u",prefix,chunk);return n>0&&n<=(int)RM_PATH; }
static int cp_disjoint(Checkpoint *cp,const char *path,int directory) {
    char canonical[RM_PATH+1];if(!cp_canonical(path,canonical))return 0;
    (void)directory;
    if(cp->output&&(cp_under(cp->output_dir,canonical)||cp_under(canonical,cp->output_dir)))return 0;
    if(cp->input&&(cp_under(cp->input_dir,canonical)||cp_under(canonical,cp->input_dir)))return 0;
    return 1;
}
/* Before any state write, hash the exact manifest and preflight every resource
 * path. The ordinary parser still checks syntax, limits, duplicates and SHA. */
static int cp_prepare(Checkpoint *cp,const char *manifest,Failure *d) {
    FILE *f=NULL;XhSha256 h;char line[2048],path[RM_PATH+1];size_t used=0,bytes=0;int c,ok=0;
    const char *contract=getenv("XHCC_RESOURCE_CONTRACT"),*ack=getenv("XHCC_RESOURCE_FROZEN_ACK");
    if(!contract||!valid_hex(contract)||(!cp->output&&!cp->input))goto bad;
    cp_unhex(contract,cp->contract);
    if((cp->output&&!cp_prefix(cp->output,cp->output_dir))||(cp->input&&!cp_prefix(cp->input,cp->input_dir)))goto bad;
    if(cp->output&&cp->input){const char *a=strrchr(cp->output,'/'),*b=strrchr(cp->input,'/');a=a?a+1:cp->output;b=b?b+1:cp->input;if(!strcmp(cp->output_dir,cp->input_dir)&&!strcmp(a,b))goto bad;}
    if(!cp_disjoint(cp,manifest,0))goto bad;
    if(cp->output){unsigned i;for(i=1;i<=128;++i){if(!cp_name(path,cp->output,i)||!cp_absent(path))goto bad;}}
    f=open_binary(manifest);if(!f)goto bad;xh_sha256_init(&h);
    while((c=fgetc(f))!=EOF){if(++bytes>RM_BYTES)goto bad;if(c=='\n'){
        char *a,*b;
        xh_sha256_update(&h,line,used);xh_sha256_update(&h,"\n",1);
        line[used]=0;if(used&&line[used-1]=='\r')line[--used]=0;
        if(strcmp(line,"XHRESOURCES 1")){a=strchr(line,'\t');if(!a)goto bad;b=strchr(a+1,'\t');if(!b)goto bad;*a=0;*b++=0;if(!valid_path(b)||!cp_disjoint(cp,b,!strcmp(line,"directory")))goto bad;}
        used=0;
    }else{if(!c||used==sizeof(line)-1)goto bad;line[used++]=(char)c;}}
    if(ferror(f)||used)goto bad;
    if(fclose(f)){f=NULL;goto bad;}f=NULL;xh_sha256_final(&h,cp->manifest);
    cp->resume=cp->input&&ack&&!strcmp(ack,"1");cp->ready=1;ok=1;
bad:
    if(f)fclose(f);
    if(!ok)failure(d,"checkpoint_preflight",manifest,errno);
    return ok?0:-1;
}
static void cp_rejected(Checkpoint *cp,const char *reason) { cp->stopped=1;fprintf(stderr,"resources: checkpoint rejected reason=%s chunk=%u; strict revalidation follows\n",reason,cp->old_chunk); }
static int cp_read_exact(FILE *f,void *p,size_t n) { unsigned char *s=p;while(n){size_t r=fread(s,1,n,f);if(!r||ferror(f))return 0;s+=r;n-=r;}return 1; }
static int cp_old_record(Checkpoint *cp,unsigned ordinal,unsigned char record[CP_RECORD]) {
    if(!cp->resume||cp->stopped)return 0;
    if(!cp->old_left){
        unsigned char head[CP_HEADER],r[CP_RECORD],tail[CP_TRAILER],digest[32];unsigned count,i;char path[RM_PATH+1];FILE *f;XhSha256 h;
        if(cp->old){fclose(cp->old);cp->old=NULL;}
        if(++cp->old_chunk>128){cp_rejected(cp,"chunk limit");return 0;}
        cp_name(path,cp->input,cp->old_chunk);f=open_binary(path);
        if(!f){if(errno==ENOENT)cp->stopped=1;else cp_rejected(cp,"read");return 0;}
        cp->old=f;
        if(!cp_read_exact(f,head,sizeof(head)))goto corrupt;
        count=cp_get32(head+112);
        if(memcmp(head,"XHRCHECK1",9)||cp_get32(head+12)!=1||memcmp(head+16,cp->manifest,32)||memcmp(head+48,cp->contract,32)||memcmp(head+80,cp->old_previous,32)||!count||count>CP_BATCH||cp_get32(head+116)!=cp->old_ordinal+1||cp_get32(head+120)!=CP_HEADER+count*CP_RECORD)goto corrupt;
        xh_sha256_init(&h);xh_sha256_update(&h,head,sizeof(head));
        for(i=0;i<count;++i){if(!cp_read_exact(f,r,sizeof(r))||cp_get32(r)!=cp->old_ordinal+i+1)goto corrupt;xh_sha256_update(&h,r,sizeof(r));}
        xh_sha256_final(&h,digest);
        if(!cp_read_exact(f,tail,sizeof(tail))||memcmp(tail,digest,32)||memcmp(tail+32,"END\n",4)||fgetc(f)!=EOF||ferror(f))goto corrupt;
        /* A batch is not usable until read AND close have succeeded. Reopen
         * only after authentication; exclusive frozen namespace forbids races. */
        if(fclose(f)){cp->old=NULL;cp_rejected(cp,"close");return 0;}cp->old=NULL;
        f=open_binary(path);if(!f){cp_rejected(cp,"reopen");return 0;}cp->old=f;
        if(fseek(f,CP_HEADER,SEEK_SET))goto corrupt;
        memcpy(cp->old_previous,digest,32);cp->old_left=count;
    }
    if(ordinal!=cp->old_ordinal+1||!cp_read_exact(cp->old,record,CP_RECORD)){cp_rejected(cp,"record");return 0;}
    --cp->old_left;++cp->old_ordinal;return 1;
corrupt:
    if(cp->old){fclose(cp->old);cp->old=NULL;}cp_rejected(cp,"schema, binding, chain or checksum");return 0;
}
static void cp_identity(unsigned ordinal,unsigned char kind,const char *path,const char *hash,unsigned char out[32]) {
    unsigned char frame[9],digest[32];XhSha256 h;cp_put32(frame,ordinal);frame[4]=kind;cp_put32(frame+5,(uint32_t)strlen(path));cp_unhex(hash,digest);
    xh_sha256_init(&h);xh_sha256_update(&h,"XHRESOURCE-ITEM1",16);xh_sha256_update(&h,frame,sizeof(frame));xh_sha256_update(&h,path,strlen(path));xh_sha256_update(&h,digest,32);xh_sha256_final(&h,out);
}
static int cp_hit(Checkpoint *cp,unsigned ordinal,unsigned char kind,const char *path,const char *hash,const CpMeta *meta) {
    unsigned char record[CP_RECORD],identity[32],digest[32];CpMeta old;
    if(!cp_old_record(cp,ordinal,record))return 0;
    cp_identity(ordinal,kind,path,hash,identity);cp_unhex(hash,digest);
    if(memcmp(record+4,identity,32)||memcmp(record+36,digest,32)){cp_rejected(cp,"identity");return 0;}
    if(kind=='D'||record[68]!=1)return 0;
    memset(&old,0,sizeof(old));old.valid=1;old.size=cp_get64(record+72);old.sec=cp_get64(record+80);old.ns=cp_get32(record+88);old.precision=cp_get32(record+92);
    return cp_same(meta,&old);
}
static int cp_flush(Checkpoint *cp,Failure *d) {
    unsigned char head[CP_HEADER],tail[CP_TRAILER];char path[RM_PATH+1];XhSha256 h;int ok=0;
    if(cp->write_failed)return -1;
    if(!cp->output||!cp->count)return 0;
    if(cp->chunk>=128||!cp_name(path,cp->output,cp->chunk+1))goto done;
    memset(head,0,sizeof(head));memcpy(head,"XHRCHECK1",9);cp_put32(head+12,1);memcpy(head+16,cp->manifest,32);memcpy(head+48,cp->contract,32);memcpy(head+80,cp->previous,32);cp_put32(head+112,cp->count);cp_put32(head+116,(uint32_t)(cp->completed-cp->count+1));cp_put32(head+120,CP_HEADER+cp->count*CP_RECORD);
    xh_sha256_init(&h);xh_sha256_update(&h,head,sizeof(head));xh_sha256_update(&h,cp->records,cp->count*CP_RECORD);xh_sha256_final(&h,tail);memcpy(tail+32,"END\n",4);
    /* Both absence checks are required even on hosts whose general output
     * policy is atomic-replace. The caller owns an exclusive namespace. */
    if(!cp_absent(path)||fs_spool_create(&cp->spool,NULL,path)||fs_spool_append(&cp->spool,head,sizeof(head))||fs_spool_append(&cp->spool,cp->records,cp->count*CP_RECORD)||fs_spool_append(&cp->spool,tail,sizeof(tail))||fs_spool_finish(&cp->spool)||!cp_absent(path)||fs_spool_publish(&cp->spool,path))goto done;
    memcpy(cp->previous,tail,32);++cp->chunk;cp->count=0;ok=1;
done:
    fs_spool_destroy(&cp->spool);
    if(!ok){cp->write_failed=1;failure(d,"checkpoint_publish",cp->output,errno);}
    return ok?0:-1;
}
static int cp_complete(Checkpoint *cp,unsigned ordinal,unsigned char kind,const char *path,const char *hash,const CpMeta *meta,Failure *d) {
    unsigned char *r;++cp->completed;if(!cp->output)return 0;r=cp->records+cp->count*CP_RECORD;memset(r,0,CP_RECORD);cp_put32(r,ordinal);cp_identity(ordinal,kind,path,hash,r+4);cp_unhex(hash,r+36);
    if(kind!='D'&&meta->valid){r[68]=1;cp_put64(r+72,meta->size);cp_put64(r+80,meta->sec);cp_put32(r+88,meta->ns);cp_put32(r+92,meta->precision);}
    ++cp->count;return cp->count==CP_BATCH?cp_flush(cp,d):0;
}

int xh_resources_load(const char *manifest, XhResourceSet **out, char *error, size_t cap) {
    Failure detail = {0}; Budget b = {0, &detail, manifest}; FILE *f = NULL; Record *records = NULL; XhResourceSet *set = NULL;
    Checkpoint *checkpoint = NULL;
    const char *cp_output = getenv("XHCC_RESOURCE_CHECKPOINT"), *cp_input = getenv("XHCC_RESOURCE_RESUME_FROM");
    uint16_t *buckets = NULL; Progress progress; size_t completed = 0; int saved_errno = 0;
    char line[2048], actual[65]; size_t used = 0, bytes = 0, count = 0, dirs = 0, i;
    unsigned lineno = 0; int c, status = -1;
    const char *why = "invalid arguments", *badpath = NULL;
    if (error && cap) error[0] = 0;
    if (!out) return fail(error, cap, why, NULL);
    *out = NULL;
    if (!manifest || (!error && cap)) return fail(error, cap, why, NULL);
    progress_init(&progress);
    if (progress.every) xh_progress_stage("resources", "preflight", "begin", manifest);
    if (cp_output || cp_input) {
        checkpoint = (Checkpoint *)take(&b, sizeof(*checkpoint));
        if (!checkpoint) { why = "allocation limit or failure"; goto done; }
        memset(checkpoint, 0, sizeof(*checkpoint)); checkpoint->output = cp_output; checkpoint->input = cp_input;
        if (cp_prepare(checkpoint, manifest, &detail)) { why = "invalid or unsafe checkpoint configuration"; goto done; }
    }
    if (progress.every) xh_progress_stage("resources", "preflight", "end", manifest);
    f = open_binary(manifest);
    if (!f) { int saved = errno; failure(&detail, "open", manifest, saved); why = "cannot read manifest"; badpath = manifest; goto done; }
    records = (Record *)take(&b, RM_RECORDS * sizeof(*records) + RM_BUCKETS * sizeof(*buckets));
    set = (XhResourceSet *)take(&b, sizeof(*set));
    if (!records || !set) { why = "allocation limit or failure"; goto done; }
    memset(set, 0, sizeof(*set));
    buckets = (uint16_t *)(records + RM_RECORDS);
    memset(buckets, 0, RM_BUCKETS * sizeof(*buckets));
    for (;;) {
        CpMeta before = {0}, after = {0}; int hit = 0;
        char *hash, *path; unsigned char kind; unsigned bucket; uint16_t link; clock_t t;
        used = 0;
        while ((c = fgetc(f)) != EOF) {
            if (++bytes > RM_BYTES) { why = "manifest byte limit"; goto done; }
            if (c == '\n') break;
            if (!c || used == sizeof(line) - 1) { why = "invalid or overlong line"; goto done; }
            line[used++] = (char)c;
        }
        if (c == EOF) {
            if (ferror(f)) { int saved = errno; failure(&detail, "read", manifest, saved); detail.bytes_read = bytes; why = "manifest read error"; goto done; }
            if (used) { why = "missing final newline"; goto done; }
            break;
        }
        if (used && line[used - 1] == '\r') --used;
        line[used] = 0; ++lineno;
        if (lineno == 1) { if (strcmp(line, "XHRESOURCES 1")) { why = "invalid header"; goto done; } continue; }
        hash = strchr(line, '\t'); if (!hash) { why = "invalid record"; goto done; } *hash++ = 0;
        path = strchr(hash, '\t'); if (!path) { why = "invalid record"; goto done; } *path++ = 0;
        if (!strcmp(line, "input")) kind = 'I';
        else if (!strcmp(line, "output")) kind = 'O';
        else if (!strcmp(line, "directory")) kind = 'D';
        else { why = "unknown record kind"; goto done; }
        if (!valid_hex(hash) || !valid_path(path)) { why = "invalid digest or path"; goto done; }
        if (count == RM_RECORDS || (kind == 'O' && set->count == RM_OUTPUTS) || (kind == 'D' && dirs == RM_DIRS)) { why = "record count limit"; goto done; }
        t = stamp(&progress); bucket = record_hash(kind, path) & (RM_BUCKETS - 1);
        for (link = buckets[bucket]; link; link = records[link - 1].next)
            if (records[link - 1].kind == kind && !strcmp(records[link - 1].path, path)) {
                ticks(&progress.dedup_ticks, t, &progress);
                why = "duplicate record"; goto done;
            }
        ticks(&progress.dedup_ticks, t, &progress);
        b.path = path;
        records[count].path = copy(&b, path); if (!records[count].path) { why = "allocation limit or failure"; goto done; }
        records[count].kind = kind; records[count].next = buckets[bucket];
        buckets[bucket] = (uint16_t)(count + 1); ++count;
        badpath = records[count - 1].path;
        if (progress.every && (count == 1 || (count - 1) % progress.every == 0)) {
            fprintf(stderr, "progress: resources phase=hash begin record=%lu completed=%lu path=",
                    (unsigned long)count, (unsigned long)completed);
            xh_progress_path(path); fputc('\n', stderr); fflush(stderr);
        }
        errno = 0; t = stamp(&progress);
        if (checkpoint) {
            if (kind != 'D' && cp_meta(path, &before, &detail) < 0) { why = "cannot stat resource for checkpoint"; goto done; }
            hit = cp_hit(checkpoint, (unsigned)count, kind, path, hash, &before);
        }
        if (hit) { strcpy(actual, hash); c = 0; }
        else c = kind == 'D' ? directory_hash(&b, path, actual, &detail) : file_hash(path, actual, &progress, &detail);
        if (kind == 'D') ticks(&progress.dir_ticks, t, &progress);
        if (c) { saved_errno = detail.saved_errno; why = "cannot hash resource (type, I/O or allocation limit)"; goto done; }
        if (strcmp(hash, actual)) { failure(&detail, "verify_digest", path, 0); why = "digest mismatch"; goto done; }
        if (checkpoint) {
            if (kind != 'D') {
                int metadata = cp_meta(path, &after, &detail);
                if (metadata < 0) { why = "cannot stat resource for checkpoint"; goto done; }
                if (hit && !cp_same(&before, &after)) {
                    /* A changed or failed second stat cannot leave a cache hit
                     * accepted. Re-enter the strict path, preserving its errors. */
                    hit = 0;
                    if (file_hash(path, actual, &progress, &detail)) { why = "cannot hash resource (type, I/O or allocation limit)"; goto done; }
                    if (strcmp(hash, actual)) { failure(&detail, "verify_digest", path, 0); why = "digest mismatch"; goto done; }
                    if (cp_meta(path, &after, &detail) < 0) { why = "cannot stat resource for checkpoint"; goto done; }
                    after.valid = 0;
                }
                if (!cp_same(&before, &after) || (!hit && detail.bytes_read != after.size)) after.valid = 0;
            }
            if (cp_complete(checkpoint, (unsigned)count, kind, path, actual, &after, &detail)) { why = "checkpoint write failed"; goto done; }
            if (hit) ++checkpoint->reused;
        }
        if (kind == 'D') ++dirs;
        if (kind == 'O') set->targets[set->count++] = records[count - 1].path;
        badpath = NULL; memset(&detail, 0, sizeof(detail)); ++completed;
        if (progress.every && completed % progress.every == 0)
            progress_report(&progress, completed, path, "running", 0);
    }
    if (!lineno) { why = "empty manifest"; goto done; }
    if (fclose(f)) { int saved = errno; failure(&detail, "close", manifest, saved); f = NULL; why = "manifest close error"; goto done; } f = NULL;
    if (checkpoint && cp_flush(checkpoint, &detail)) { why = "checkpoint write failed"; goto done; }
    for (i = 0; i < count; ++i) if (records[i].kind != 'O') drop(&b, records[i].path);
    drop(&b, records); records = NULL; *out = set; set = NULL; status = 0;
done:
    if (checkpoint && checkpoint->ready) {
        /* Preserve the original resource failure if saving its successful prefix
         * also fails. No incomplete/current item has entered the batch. */
        if (status && checkpoint->count) cp_flush(checkpoint, &detail);
        if (checkpoint->old) { fclose(checkpoint->old); checkpoint->old = NULL; }
        fprintf(stderr, "resources: checkpoint completed=%lu reused=%lu chunks=%u mode=%s hashed=%lu\n",
                (unsigned long)completed, (unsigned long)checkpoint->reused,
                checkpoint->chunk, checkpoint->resume ? "frozen" : "record-only",
                (unsigned long)(completed - checkpoint->reused));
    }
    drop(&b, checkpoint);
    if (detail.operation) saved_errno = detail.saved_errno;
    progress_report(&progress, completed, badpath, status ? "failed" : "done", saved_errno);
    if (status) {
        fail(error, cap, why, badpath);
        if (detail.operation && error && cap) {
            size_t len = strlen(error); char expected[32];
            if (detail.expected_known) snprintf(expected, sizeof(expected), "%llu", (unsigned long long)detail.expected_bytes);
            else strcpy(expected, "unknown");
            if (len < cap) snprintf(error + len, cap - len,
                " operation=%s path=%s saved_errno=%d bytes_read=%llu expected_bytes=%s",
                detail.operation, detail.path, detail.saved_errno, (unsigned long long)detail.bytes_read, expected);
            len = strlen(error);
            if (detail.actual_kind && !strcmp(detail.operation, "type") && len < cap)
                snprintf(error + len, cap - len, " actual_%s=0x%lx", detail.actual_kind, detail.actual);
            len = strlen(error);
            if (detail.winerror && len < cap) snprintf(error + len, cap - len, " saved_winerror=%lu", detail.winerror);
            len = strlen(error);
            if (detail.allocation && len < cap) snprintf(error + len, cap - len, " allocation=%s", detail.allocation);
        }
    }
    if (f) fclose(f);
    if (records) { for (i = 0; i < count; ++i) drop(&b, records[i].path); drop(&b, records); }
    drop(&b, set); return status;
}
int xh_resources_contains(const XhResourceSet *set, const char *target) {
    size_t i;
    if (!set || !target) return 0;
    for (i = 0; i < set->count; ++i) if (!strcmp(set->targets[i], target)) return 1;
    return 0;
}
void xh_resources_free(XhResourceSet *set) {
    size_t i;
    if (!set) return;
    for (i = 0; i < set->count; ++i) drop(NULL, set->targets[i]);
    drop(NULL, set);
}
