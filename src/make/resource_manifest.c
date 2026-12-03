/* Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>
 * SPDX-License-Identifier: MIT */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "xh_resource_manifest.h"
#include "xh_sha256.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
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
/* Allocation headers count toward the bound; libc metadata does not. */
typedef union MemHead { size_t size; void *alignment; long double ld; } MemHead;
typedef struct Budget { size_t live; } Budget;
typedef struct Record { char *path; unsigned char kind; } Record;
struct XhResourceSet { size_t count; char *targets[RM_OUTPUTS]; };

static void *take(Budget *b, size_t n) {
    MemHead *p;
    if (n > RM_BYTES - sizeof(*p) || b->live > RM_BYTES - n - sizeof(*p)) return NULL;
    p = (MemHead *)malloc(n + sizeof(*p));
    if (!p) return NULL;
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
static int kind_of(const char *path) {
#ifdef _WIN32
    wchar_t wide[RM_PATH + 1]; DWORD attrs;
    if (!wide_path(path, wide)) return 0;
    attrs = GetFileAttributesW(wide);
    if (attrs == INVALID_FILE_ATTRIBUTES ||
        (attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE))) return 0;
    return (attrs & FILE_ATTRIBUTE_DIRECTORY) ? 'D' : 'F';
#else
    struct stat st;
    if (lstat(path, &st)) return 0;
    if (S_ISREG(st.st_mode)) return 'F';
    if (S_ISDIR(st.st_mode)) return 'D';
    return 0;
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
static int directory_open(Directory *dir, const char *path) {
    wchar_t pattern[RM_PATH + 3]; size_t n;
    if (!wide_path(path, pattern)) return -1;
    n = wcslen(pattern); pattern[n++] = L'/'; pattern[n++] = L'*'; pattern[n] = 0;
    dir->handle = FindFirstFileW(pattern, &dir->entry); dir->first = 1;
    return dir->handle == INVALID_HANDLE_VALUE ? -1 : 0;
}
static int directory_next(Directory *dir, const char **name) {
    if (!dir->first && !FindNextFileW(dir->handle, &dir->entry))
        return GetLastError() == ERROR_NO_MORE_FILES ? 0 : -1;
    dir->first = 0;
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, dir->entry.cFileName,
                            -1, dir->name, sizeof(dir->name), NULL, NULL)) return -1;
    *name = dir->name; return 1;
}
static int directory_close(Directory *dir) { return FindClose(dir->handle) ? 0 : -1; }
#else
typedef struct Directory { DIR *handle; } Directory;
static int directory_open(Directory *dir, const char *path) {
    dir->handle = opendir(path); return dir->handle ? 0 : -1;
}
static int directory_next(Directory *dir, const char **name) {
    struct dirent *de;
    /* errno is set by readdir on failure, preserved on EOF. */
    errno = 0; de = readdir(dir->handle);
    if (!de) return errno ? -1 : 0;
    *name = de->d_name; return 1;
}
static int directory_close(Directory *dir) { return closedir(dir->handle); }
#endif
static int file_hash(const char *path, char hex[65]) {
    unsigned char block[4096], digest[32]; size_t n;
    FILE *f; XhSha256 ctx; int bad;
    if (kind_of(path) != 'F') return -1;
    f = open_binary(path); if (!f) return -1;
    xh_sha256_init(&ctx);
    while ((n = fread(block, 1, sizeof(block), f)) != 0) xh_sha256_update(&ctx, block, n);
    bad = ferror(f); if (fclose(f)) bad = 1;
    if (bad) return -1;
    xh_sha256_final(&ctx, digest); xh_sha256_hex(digest, hex); return 0;
}
static int entry_cmp(const void *a, const void *b) {
    /* Skip the type marker: the canonical order is by basename, not type. */
    const char *x = *(const char *const *)a + 2, *y = *(const char *const *)b + 2;
    size_t nx = strlen(x) - 1, ny = strlen(y) - 1;
    int c = memcmp(x, y, nx < ny ? nx : ny);
    return c ? c : (nx > ny) - (nx < ny);
}
static int directory_hash(Budget *b, const char *path, char hex[65]) {
    Directory dir; const char *name; char **names = NULL;
    char child[RM_PATH + 1]; unsigned char digest[32]; XhSha256 ctx;
    size_t n = 0, i; int result = -1, type;
    if (kind_of(path) != 'D') return -1;
    if (directory_open(&dir, path)) return -1;
    names = (char **)take(b, RM_RECORDS * sizeof(*names)); if (!names) goto done;
    for (;;) {
        size_t len;
        int next = directory_next(&dir, &name);
        if (next < 0) goto done;
        if (!next) break;
        if (!strcmp(name, ".") || !strcmp(name, "..")) continue;
        len = strlen(name);
        if (n == RM_RECORDS || !len || strpbrk(name, "\t\r\n\\:") || !utf8((const unsigned char *)name)) goto done;
        if (strlen(path) + 1 + len > RM_PATH) goto done;
        snprintf(child, sizeof(child), "%s/%s", path, name);
        type = kind_of(child); if (!type) goto done;
        names[n] = (char *)take(b, len + 4); if (!names[n]) goto done;
        names[n][0] = (char)type; names[n][1] = '\t';
        memcpy(names[n] + 2, name, len); names[n][len + 2] = '\n'; names[n][len + 3] = 0; ++n;
    }
    qsort(names, n, sizeof(*names), entry_cmp);
    xh_sha256_init(&ctx);
    for (i = 0; i < n; ++i) xh_sha256_update(&ctx, names[i], strlen(names[i]));
    xh_sha256_final(&ctx, digest); xh_sha256_hex(digest, hex); result = 0;
done:
    if (directory_close(&dir)) result = -1;
    for (i = 0; i < n; ++i) drop(b, names[i]);
    drop(b, names); return result;
}

int xh_resources_load(const char *manifest, XhResourceSet **out, char *error, size_t cap) {
    Budget b = {0}; FILE *f = NULL; Record *records = NULL; XhResourceSet *set = NULL;
    char line[2048], actual[65]; size_t used = 0, bytes = 0, count = 0, dirs = 0, i;
    unsigned lineno = 0; int c, status = -1;
    const char *why = "invalid arguments", *badpath = NULL;
    if (error && cap) error[0] = 0;
    if (!out) return fail(error, cap, why, NULL);
    *out = NULL;
    if (!manifest || (!error && cap)) return fail(error, cap, why, NULL);
    f = open_binary(manifest); if (!f) return fail(error, cap, "cannot read manifest", manifest);
    records = (Record *)take(&b, RM_RECORDS * sizeof(*records));
    set = (XhResourceSet *)take(&b, sizeof(*set));
    if (!records || !set) { why = "allocation limit or failure"; goto done; }
    memset(set, 0, sizeof(*set));
    for (;;) {
        char *hash, *path; unsigned char kind;
        used = 0;
        while ((c = fgetc(f)) != EOF) {
            if (++bytes > RM_BYTES) { why = "manifest byte limit"; goto done; }
            if (c == '\n') break;
            if (!c || used == sizeof(line) - 1) { why = "invalid or overlong line"; goto done; }
            line[used++] = (char)c;
        }
        if (c == EOF) {
            if (ferror(f)) { why = "manifest read error"; goto done; }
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
        for (i = 0; i < count; ++i) if (records[i].kind == kind && !strcmp(records[i].path, path)) { why = "duplicate record"; goto done; }
        records[count].path = copy(&b, path); if (!records[count].path) { why = "allocation limit or failure"; goto done; }
        records[count].kind = kind; ++count;
        badpath = records[count - 1].path;
        if ((kind == 'D' ? directory_hash(&b, path, actual) : file_hash(path, actual))) { why = "cannot hash resource (type, I/O or allocation limit)"; goto done; }
        if (strcmp(hash, actual)) { why = "digest mismatch"; goto done; }
        if (kind == 'D') ++dirs;
        if (kind == 'O') set->targets[set->count++] = records[count - 1].path;
        badpath = NULL;
    }
    if (!lineno) { why = "empty manifest"; goto done; }
    if (fclose(f)) { f = NULL; why = "manifest close error"; goto done; } f = NULL;
    for (i = 0; i < count; ++i) if (records[i].kind != 'O') drop(&b, records[i].path);
    drop(&b, records); records = NULL; *out = set; set = NULL; status = 0;
done:
    if (status) fail(error, cap, why, badpath);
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
