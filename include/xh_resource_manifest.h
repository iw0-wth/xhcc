/* Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>
 * SPDX-License-Identifier: MIT */
#ifndef XH_RESOURCE_MANIFEST_H
#define XH_RESOURCE_MANIFEST_H
#include <stddef.h>

typedef struct XhResourceSet XhResourceSet;
/* XHRESOURCES 1\n, then kind<TAB>lowercase SHA256<TAB>path\n.
 * Kinds: input, output, directory. LF and CRLF accepted, including final LF.
 * Paths are 1..511 bytes, relative POSIX paths (../ allowed), no backslash,
 * colon, tab, CR, LF or NUL. Resolved against cwd, not manifest directory.
 * File records bind regular files' bytes. Directory records bind all direct
 * children (including hidden): sort basename bytes unsigned, hash concatenated
 * F<TAB>basename\n or D<TAB>basename\n. Symlinks/special files are rejected.
 * Producers declare source directories individually to bind recursive closure;
 * no traversal, suffix policy, import, output copying, or recipe selection.
 * Same-kind duplicate paths, unknown records and malformed hashes fail closed.
 * Limits: 8192 records, 512 outputs, 512 directories, 8192 entries/directory,
 * 1 MiB manifest bytes and 1 MiB live requested heap (allocator metadata excluded).
 * Optional XHCC_RESOURCE_PROGRESS=N (positive decimal unsigned integer) emits
 * stderr diagnostics every N completed records and a final done/failed line.
 * Invalid/zero settings disable it. Counts cover verified records and file bytes
 * read; time fields are milliseconds: clock=monotonic on WASI, clock=cpu elsewhere.
 * clock=unavailable means timing fields are unavailable or incomplete.
 * Directory time includes its
 * enumeration and digest; file stat/open/read/SHA and dedup are separate.
 * Disabled diagnostics make no clock calls. No resource contents are printed.
 * Failure diagnostics preserve the first operation/path/saved_errno and byte
 * counts (expected_bytes=unknown when unavailable). Type errors report native
 * POSIX mode or Windows attributes; Windows API codes use saved_winerror, not
 * a fabricated errno. Allocation failures distinguish budget from allocator;
 * allocator_ENOMEM_fallback means malloc failed without setting errno.
 * Fixed I/O buffers and one shared failure context add <8 KiB stack.
 * Only output names survive success.
 * Returns 0 on success, -1 on failure; *out is NULL on failure. error may be
 * NULL if cap=0. All files remain untouched. Call after make's chdir(-C).
 * Trusts manifest author; this detects stale resources, not authenticity.
 * Profile/config files use input records; argv/profile binding belongs to caller.
 */
int xh_resources_load(const char *manifest, XhResourceSet **out,
                      char *error, size_t cap);
int xh_resources_contains(const XhResourceSet *set, const char *target);
void xh_resources_free(XhResourceSet *set);
#endif
