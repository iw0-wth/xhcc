/* Copyright (c) 2026 Taohan Wang <tianqi2021_001@163.com>
 * SPDX-License-Identifier: MIT */
#ifndef XH_BUILD_RECEIPT_H
#define XH_BUILD_RECEIPT_H
#include <stddef.h>
#define XH_RECEIPT_PATH_MAX 511u
#define XH_RECEIPT_INPUT_MAX 2048u
#define XH_RECEIPT_BYTE_MAX (256u * 1024u)
#define XH_RECEIPT_HEAP_MAX (256u * 1024u)
typedef struct XhBuildReceiptFields {
    const char *toolchain_contract; /* 64 lowercase hex, computed by caller */
    const char *object_path;
    const char *dependency_path;
    const char *source_path;
    const char *const *headers;
    size_t header_count; /* source + headers <= 2048; no exact duplicate paths */
} XhBuildReceiptFields;
/* Returns 0 valid/success, 1 incompatible contract, 2 invalid or I/O failure.
 * All paths are UTF-8 POSIX paths, relative to caller's cwd (not receipt
 * directory) or absolute within caller's preopen scope. Parent components are allowed: caller owns the trusted namespace
 * and preopen scope. Final symlinks/reparse points and nonregular files fail.
 * Outputs require 512 bytes each, must be distinct, and are empty on failure.
 * Grammar: XHRECEIPT1 LF; contract TAB digest LF; object TAB digest TAB path LF;
 * dependency-file TAB digest TAB path LF; source TAB digest TAB path LF;
 * zero or more input TAB digest TAB path LF; end LF; immediate EOF.
 * Receipt <=256 KiB; total live core requested heap <=256 KiB; no large statics.
 * Context plus exact input names allocate on demand (no full 256 KiB reserve).
 * SHA is always read/computed here, including object and dependency-file.
 * Caller supplies the COMPLETE current contract (exact module, ABI, effective
 * flags, package/engine manifests); this core infers no compatibility or inputs.
 * Headers must come from actual preprocessing, not from parsing dependency-file.
 * This is a content reuse check, not a signature or concurrent-mutation defense.
 * No mtime is consulted. Validate receipts serially and release each context
 * before the next receipt. Caller composes this budget with live resource sets
 * and build graphs, independently of the required resource-gate ordering.
 */
int xh_build_receipt_verify(const char *receipt_path, const char *expected_contract,
                           char out_object[512], char out_dependency[512],
                           char *error, size_t error_cap);
/* Call only after successful object/P creation. Reads every supplied file.
 * Uses fs_spool finish/publish and the active output policy, plus an immutable
 * destination existence check before creation AND publication. Caller MUST own
 * the destination namespace exclusively through publication: check+rename is
 * not concurrent atomic no-replace. Existing receipts are never overwritten
 * under that contract. No environment changes; no compiler auto-commit here.
 */
int xh_build_receipt_write(const char *receipt_path, const XhBuildReceiptFields *fields,
                          char *error, size_t error_cap);
#endif
