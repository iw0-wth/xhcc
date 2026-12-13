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
 * Unified XHCC_PROGRESS=1 enables preflight begin/end, sampled resource hash
 * begin (before stat/open), byte-read progress and the completion diagnostics.
 * XHCC_PROGRESS_EVERY=N samples resource starts (first and every N, default 16).
 * XHCC_PROGRESS_INTERVAL=N sets byte interval (default 1048576, minimum 65536).
 * Absent unified switch is quiet. Existing XHCC_RESOURCE_PROGRESS, when present,
 * retains precedence, including explicit zero/invalid disabling resource logs.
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
 * Default fixed I/O buffers and one shared failure context add <8 KiB stack.
 * Explicit checkpoint preflight adds bounded line/path/realpath scratch (up to
 * about 9 KiB additional stack on POSIX); checkpoint tables live on the budgeted heap.
 * Only output names survive success.
 * Returns 0 on success, -1 on failure; *out is NULL on failure. error may be
 * NULL if cap=0. Resource files remain untouched. Call after make's chdir(-C).
 * Trusts manifest author; this detects stale resources, not authenticity.
 * Profile/config files use input records; argv/profile binding belongs to caller.
 *
 * Explicit frozen-package checkpoint policy (default has no checkpoint I/O):
 * XHCC_RESOURCE_CHECKPOINT=author-owned-new-prefix records successful items in
 * immutable prefix.000001 etc., 64 per chunk (at most 128 chunks). Only this
 * private state namespace is written, via exclusive FsSpool create/finish and
 * publish, with destination absence checks even under atomic-replace policy.
 * XHCC_RESOURCE_RESUME_FROM=old-prefix reads a trusted prefix, but skips file
 * content ONLY with XHCC_RESOURCE_FROZEN_ACK=1. Missing ACK keeps full SHA reads.
 * Both modes require XHCC_RESOURCE_CONTRACT=64 lowercase hex supplied by caller,
 * binding exact module/configuration, cwd/mapping and frozen-package identity.
 * ACK accepts that same size/mtime content changes CAN GO UNDETECTED. This is
 * an author promise of immutable bytes and exclusive namespace ownership, not
 * content authentication or the default strict guarantee. Directory contents,
 * syntax, duplicate and resource limits are always revalidated.
 * Input/output prefixes must differ; no implicit prefix discovery or appending
 * to old chains. Valid reused items can be carried forward into the new prefix.
 * Prefixes use canonical relative or absolute POSIX spelling, without ./ or ../
 * components, in a pre-existing dedicated state directory. Windows uses relative
 * POSIX spelling. Canonical resolution must work; state directories must be
 * disjoint from protected directory subtrees and cannot contain resource paths
 * or the manifest. Symlink parents are resolved; namespace races remain outside
 * this API. Preflight reads the manifest again and resolves every resource path;
 * output mode checks all 128 prospective chunk destinations before any writes.
 * These costs enter overall time, not existing file/dir timing subfields.
 * A chunk binds schema, raw manifest SHA, caller contract, previous chunk SHA,
 * count, ordinal and length; its whole digest/trailer must verify before use.
 * First missing/corrupt/incompatible chunk stops reuse; normal SHA validation
 * resumes and old files are preserved. Read-state errors safely discard reuse;
 * output-state errors fail the resource gate. Resource failures retain priority.
 * Only successfully read/closed/matching items are committed; reusable files
 * additionally need stable before/after regular-file size and nonzero mtime,
 * precise time metadata, and byte count equal to size. No metadata means SHA.
 * Failed current items are never committed. On ordinary failure a partial
 * successful batch is saved; abrupt traps may lose at most 63 recent items.
 * No fsync/power-loss durability is promised. Lost state causes revalidation.
 * Checkpoint context, record batch and FsSpool live heap count toward 1 MiB;
 * libc stdio and the platform spool cleanup registry remain external costs.
 */
int xh_resources_load(const char *manifest, XhResourceSet **out,
                      char *error, size_t cap);
int xh_resources_contains(const XhResourceSet *set, const char *target);
void xh_resources_free(XhResourceSet *set);
#endif
