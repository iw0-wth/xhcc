/* Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>
 * SPDX-License-Identifier: MIT */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "xh_build_receipt.h"
#include "xh_sha256.h"
#include "flash_fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#include <io.h>
#include <fcntl.h>
#else
#include <sys/stat.h>
#endif
/* Requested live memory includes context and each exact input identity node.
 * libc FILE/FsSpool adapter allocations and allocator overhead are outside this
 * core's requested-byte accounting. No receipt/file contents are retained. */
typedef struct Name { struct Name *next; char text[1]; } Name;
typedef struct Receipt {
    FsSpool spool;
    char object[512], dependency[512], line[640];
    unsigned char buffer[1024];
    Name *names;
    size_t live, count, bytes;
} Receipt;
typedef char receipt_size_check[(sizeof(Receipt) <= XH_RECEIPT_HEAP_MAX) ? 1 : -1];
static int fail(char *e, size_t n, const char *why) {
    if (e && n) snprintf(e, n, "receipt: %s", why);
    return 2;
}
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
static int path_ok(const char *p) {
    size_t n;
    if (!p) return 0;
    n = strlen(p);
    return n && n <= 511 && !strpbrk(p, "\\:\t\r\n") && utf8((const unsigned char *)p);
}
static int hex_ok(const char *p) {
    unsigned i;
    if (!p || strlen(p) != 64) return 0;
    for (i = 0; i < 64; ++i) if (!((p[i] >= '0' && p[i] <= '9') || (p[i] >= 'a' && p[i] <= 'f'))) return 0;
    return 1;
}
#ifdef _WIN32
static int wide_path(const char *p, wchar_t w[512]) {
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, p, -1, w, 512) != 0;
}
#endif
/* 0 missing, 1 regular, 2 other, -1 IO. Never follow final symlink. */
static int kind(const char *p) {
#ifdef _WIN32
    wchar_t w[512]; DWORD a, e;
    if (!wide_path(p, w)) return -1;
    a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? 0 : -1;
    }
    return a & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE | FILE_ATTRIBUTE_REPARSE_POINT) ? 2 : 1;
#else
    struct stat st;
    if (lstat(p, &st)) return errno == ENOENT ? 0 : -1;
    return S_ISREG(st.st_mode) ? 1 : 2;
#endif
}
static FILE *open_file(const char *p) {
#ifdef _WIN32
    wchar_t w[512];
    if (!wide_path(p, w)) return NULL;
    return _wfopen(w, L"rb");
#else
    return fopen(p, "rb");
#endif
}
static int hash_file(Receipt *r, const char *p, char hex[65]) {
    FILE *f; XhSha256 sha; unsigned char digest[32]; size_t n; int bad;
    if (!path_ok(p) || kind(p) != 1) return 0;
    f = open_file(p); if (!f) return 0;
    xh_sha256_init(&sha);
    while ((n = fread(r->buffer, 1, sizeof(r->buffer), f)) != 0) xh_sha256_update(&sha, r->buffer, n);
    bad = ferror(f); if (fclose(f)) bad = 1;
    if (bad) return 0;
    xh_sha256_final(&sha, digest); xh_sha256_hex(digest, hex); return 1;
}
static Receipt *create(void) {
    Receipt *r = (Receipt *)calloc(1, sizeof(Receipt));
    if (r) r->live = sizeof(*r);
    return r;
}
static void destroy(Receipt *r) {
    Name *p = r->names;
    while (p) { Name *next = p->next; free(p); p = next; }
    free(r);
}
static int remember(Receipt *r, const char *p) {
    Name *node; size_t n = sizeof(Name) + strlen(p);
    if (r->count >= 2048 || n > XH_RECEIPT_HEAP_MAX - r->live) return 0;
    for (node = r->names; node; node = node->next) if (!strcmp(node->text, p)) return 0;
    node = (Name *)malloc(n); if (!node) return 0;
    strcpy(node->text, p); node->next = r->names; r->names = node;
    r->live += n; ++r->count; return 1;
}
/* Returns 1 LF-terminated line, 0 EOF, -1 malformed/limit/IO. */
static int line_read(Receipt *r, FILE *f) {
    size_t n = 0; int c;
    while ((c = fgetc(f)) != EOF) {
        if (++r->bytes > XH_RECEIPT_BYTE_MAX || c == 0 || c == '\r') return -1;
        if (c == '\n') { r->line[n] = 0; return 1; }
        if (n + 1 >= sizeof(r->line)) return -1;
        r->line[n++] = (char)c;
    }
    return ferror(f) || n ? -1 : 0;
}
static int parse_file(Receipt *r, const char *tag, int input, char *save) {
    char *h, *p; char actual[65]; size_t len = strlen(tag);
    if (strncmp(r->line, tag, len) || r->line[len] != '\t') return 0;
    h = r->line + len + 1; p = strchr(h, '\t'); if (!p) return 0;
    *p++ = 0;
    if (!hex_ok(h) || !path_ok(p) || (input && !remember(r, p))) return 0;
    if (!hash_file(r, p, actual) || strcmp(h, actual)) return 0;
    if (save) strcpy(save, p);
    return 1;
}
int xh_build_receipt_verify(const char *path, const char *contract, char object[512], char dep[512], char *e, size_t cap) {
    Receipt *r; FILE *f; int rc = 2, state = 0, lr; char o[512], d[512];
    if (object) object[0] = 0;
    if (dep) dep[0] = 0;
    if (e && cap) e[0] = 0;
    if (!object || !dep || object == dep || !path_ok(path) || !hex_ok(contract)) return fail(e, cap, "invalid arguments");
    if (kind(path) != 1 || !(f = open_file(path))) return fail(e, cap, "cannot open regular receipt");
    r = create();
    if (!r) { fclose(f); return fail(e, cap, "allocation failed"); }
    while ((lr = line_read(r, f)) == 1) {
        if (state == 0) { if (strcmp(r->line, "XHRECEIPT1")) break; }
        else if (state == 1) {
            if (strncmp(r->line, "contract\t", 9) || !hex_ok(r->line + 9)) break;
            if (strcmp(r->line + 9, contract)) { rc = 1; break; }
        } else if (state == 2) { if (!parse_file(r, "object", 0, r->object)) break; }
        else if (state == 3) {
            if (!parse_file(r, "dependency-file", 0, r->dependency) || !strcmp(r->object, r->dependency)) break;
        }
        else if (state == 4) { if (!parse_file(r, "source", 1, NULL)) break; }
        else if (!strcmp(r->line, "end")) {
            /* Read one byte, not a line: even an extra LF is forbidden. */
            if (fgetc(f) == EOF && !ferror(f)) rc = 0;
            break;
        } else if (!parse_file(r, "input", 1, NULL)) break;
        ++state;
    }
    if (fclose(f)) rc = 2;
    if (!rc) { strcpy(o, r->object); strcpy(d, r->dependency); }
    destroy(r);
    if (!rc) { strcpy(object, o); strcpy(dep, d); return 0; }
    fail(e, cap, rc == 1 ? "incompatible toolchain contract" : "invalid receipt, content, limit or I/O"); return rc;
}
#ifdef _WIN32
/* Existing FsSpool host publication uses ACP names. Keep its data/finish API,
 * but use native wide boundaries for this private publication spool. */
static int spool_create(Receipt *r, const char *path) {
    wchar_t wide[FS_SPOOL_PATH_MAX]; int fd, i;
    for (i = 0; i < 128; ++i) {
        snprintf(r->spool.path, sizeof(r->spool.path), "%s.xhcc-receipt-%lu-%lu-%d", path,
                 (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount(), i);
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, r->spool.path, -1, wide, FS_SPOOL_PATH_MAX)) return -1;
        fd = _wopen(wide, _O_CREAT | _O_EXCL | _O_WRONLY | _O_BINARY, 0666);
        if (fd < 0) { if (errno == EEXIST) continue; r->spool.path[0] = 0; return -1; }
        r->spool.handle = _fdopen(fd, "wb");
        if (!r->spool.handle) { _close(fd); _wremove(wide); r->spool.path[0] = 0; return -1; }
        return 0;
    }
    r->spool.path[0] = 0; return -1;
}
static int spool_publish(Receipt *r, const char *path) {
    wchar_t from[FS_SPOOL_PATH_MAX], to[512]; const char *policy = getenv("XHCC_OUTPUT_POLICY");
    if (policy && strcmp(policy, "atomic-replace") && strcmp(policy, "no-replace")) return -1;
#ifdef XH_NUTTX_13_1_1
    if (policy && strcmp(policy, "no-replace")) return -1;
#endif
    if (!wide_path(path, to) || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        r->spool.path, -1, from, FS_SPOOL_PATH_MAX)) return -1;
    /* No replace flag: private receipt publication can be stricter than policy. */
    if (!MoveFileExW(from, to, 0)) return -1;
    r->spool.path[0] = 0; return 0;
}
static void spool_destroy(Receipt *r) {
    wchar_t wide[FS_SPOOL_PATH_MAX];
    if (r->spool.handle) { fclose((FILE *)r->spool.handle); r->spool.handle = NULL; }
    if (r->spool.path[0] && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
        r->spool.path, -1, wide, FS_SPOOL_PATH_MAX)) _wremove(wide);
}
#else
static int spool_create(Receipt *r, const char *p) { return fs_spool_create(&r->spool, NULL, p); }
static int spool_publish(Receipt *r, const char *p) { return fs_spool_publish(&r->spool, p); }
static void spool_destroy(Receipt *r) { fs_spool_destroy(&r->spool); }
#endif
static int append(Receipt *r, const char *s) {
    size_t n = strlen(s);
    if (n > XH_RECEIPT_BYTE_MAX - r->bytes) return 0;
    if (fs_spool_append(&r->spool, (const unsigned char *)s, (uint32_t)n)) return 0;
    r->bytes += n; return 1;
}
static int write_file(Receipt *r, const char *tag, const char *p, int input) {
    char h[65];
    if (!path_ok(p) || (input && !remember(r, p)) || !hash_file(r, p, h)) return 0;
    snprintf(r->line, sizeof(r->line), "%s\t%s\t%s\n", tag, h, p);
    return append(r, r->line);
}
int xh_build_receipt_write(const char *path, const XhBuildReceiptFields *f, char *e, size_t cap) {
    Receipt *r; size_t i; int ok = 0;
    if (e && cap) e[0] = 0;
    if (!path_ok(path) || !f || !hex_ok(f->toolchain_contract) || f->header_count >= 2048 ||
        (f->header_count && !f->headers)) return fail(e, cap, "invalid arguments");
    if (!path_ok(f->object_path) || !path_ok(f->dependency_path) || !path_ok(f->source_path) ||
        !strcmp(f->object_path, f->dependency_path)) return fail(e, cap, "invalid artifact paths");
    for (i = 0; i < f->header_count; ++i) {
        size_t j;
        if (!path_ok(f->headers[i]) || !strcmp(f->source_path, f->headers[i])) return fail(e, cap, "invalid or duplicate input");
        for (j = 0; j < i; ++j) if (!strcmp(f->headers[j], f->headers[i])) return fail(e, cap, "duplicate input");
    }
    if (kind(path) != 0) return fail(e, cap, "immutable destination exists or cannot be checked");
    r = create();
    if (!r) return fail(e, cap, "allocation failed");
    if (spool_create(r, path)) goto done;
    snprintf(r->line, sizeof(r->line), "XHRECEIPT1\ncontract\t%s\n", f->toolchain_contract);
    if (!append(r, r->line) || !write_file(r, "object", f->object_path, 0) ||
        !write_file(r, "dependency-file", f->dependency_path, 0) || !write_file(r, "source", f->source_path, 1)) goto done;
    for (i = 0; i < f->header_count; ++i) if (!write_file(r, "input", f->headers[i], 1)) goto done;
    if (!append(r, "end\n") || fs_spool_finish(&r->spool) || kind(path) != 0 || spool_publish(r, path)) goto done;
    ok = 1;
done:
    spool_destroy(r); destroy(r);
    return ok ? 0 : fail(e, cap, "write failed: path, duplicate, content, limit, policy or I/O");
}
