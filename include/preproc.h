/* Ark C Compiler - preproc.h
 * Preprocessor: object macros + function macros + conditional compilation + #include nesting.
 *
 * Include search order: current file directory -> custom -I paths -> built-in stdlib/include.
 */
#ifndef ARK_PREPROC_H
#define ARK_PREPROC_H

#include "common.h"
#include "xh_pp_stream.h"

/* Process-global, synchronous, single-threaded API. Sink/map, source I/O and
 * diagnostic callbacks must not call any preprocessor API or rewind its pool.
 * Processing entries and reset reject recursive calls with a diagnostic;
 * other mutators remain subject to the caller contract (define/undef are also
 * used internally during ordinary preprocessing).
 * Reset before each translation unit, including after errors and pool rewind. */
/* Add extra search paths (reset before each compile). */
void preproc_reset(void);
void preproc_add_include_dir(const char *dir);
#ifdef XHCC
/* Exclusive synchronous lease of the preprocessing workspace for assembly.
 * Returns NULL (and diagnoses) during preprocessing or an existing lease.
 * The caller must check before writing and release on every normal/error exit.
 * While leased, preprocessing entries and reset reject calls. No concurrency,
 * recursive compiler calls, or pool rewinds from callbacks are supported.
 * Only a successful acquirer may release; callbacks must not release its lease.
 * The capacity is ARK_ASM_BUF_SIZE; persistent PP output/pool are independent. */
char *preproc_asm_acquire(void);
void preproc_asm_release(void);
/* Address reporting only: does not acquire a lease or permit buffer access. */
uintptr_t preproc_asm_address(void);
/* Explicit external engine identity, with the public scalar32 data model.
 * Borrowed strings live through the synchronous preprocessing call. */
void preproc_set_program_target(const char *target, const char *cpu);
int preproc_write_macros(const char *path);
void preproc_set_compiler_mode(int gcc_mode, int c11, int hosted, int undefines);
/* Borrowed argv storage: applied after all builtins/packages, before includes. */
void preproc_set_command_macros(const char *const *actions, int action_count,
                                const char *const *defines, int define_count);
void preproc_add_quote_include_dir(const char *dir);
void preproc_add_system_include_dir(const char *dir);
#endif
void preproc_set_main_file(const char *path);

/* 覆盖 __DATE__ / __TIME__ 的取值（C99 6.10.8.1 允许实现决定它们的来源）。
 * 板上没有 RTC 时平台层只能返回固定串，于是"同一天编译两次时间相同"；需要
 * 可复现构建时也必须能钉死这两个值。传 0 表示恢复平台层给的默认值。
 * 返回 1 表示接受（格式已校验），0 表示格式不合法。 */
int preproc_set_build_time(const char *date, const char *time);

/* Which backend the current translation unit is being compiled for.
 * Must be called before preproc_process(). Defines exactly one
 * __ARKCC_TARGET_<NAME> (ARM / X86 / X86_64 / RISCV32 / C) plus
 * __ARKCC_TARGET_NAME, and on a non-ARM target removes the armcc
 * compatibility macros, so a header cannot take an ARM-only path (MRS/PRIMASK,
 * CMSIS intrinsics) while the output is x86 or RISC-V.
 * backend_name is the canonical backend name: "arm", "x86", "x86_64",
 * "riscv32" or "c"; 0/"" means the default backend (arm). */
void preproc_set_target(const char *backend_name);

/* Public macro define/undef interface: lets modules like cpu.c inject CPU-related
 * predefined macros before preproc_process. Same-name existing macros are overwritten. */
void preproc_define(const char *name, const char *body);
void preproc_undef(const char *name);

/* Return expanded text in an independent static buffer, valid until the next
 * accepted memory preprocessing call; streaming does not overwrite its bytes.
 * Macro/dependency storage still follows the pool/reset lifetime above.
 * Recursive processing returns an independent empty string and diagnoses the
 * rejected call without modifying the active output or forced-include list. */
char *preproc_process(const char *src);
#ifdef XHCC
char *preproc_process_forced(const char *src, const char *const *files, int count);
#endif

/* Dependency file generation: return list of file paths #included during preprocessing.
 * out array is caller-provided, up to max_count entries; returns the actual count filled.
 * Paths come from preproc's internal include tracking, kept as-is (relative/absolute). */
int preproc_get_included_files(const char **out, int max_count);
/* Number of files recorded for -MMD so far. The host grows that list instead
 * of capping it, so callers size their destination from this value. */
int preproc_included_count(void);
#ifdef XHCC
int preproc_dependency_is_system(int index);
#endif

#endif /* ARK_PREPROC_H */
