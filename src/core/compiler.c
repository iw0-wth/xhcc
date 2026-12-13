/* Ark C Compiler - compiler
 * Top-level pipeline: preproc -> lex -> parse -> sema -> irgen -> backend(emit/assemble/link).
 */
#include "compiler.h"
#include "ipo.h"
#include "platform.h"
#include "memory.h"
#include "flash_fs.h"
#include "lexer.h"
#include "parser.h"
#include "sema.h"
#include "memlint.h"
#include "enumcheck.h"
#include "irgen.h"
#include "ir.h"
#include "preproc.h"
#include "cpu.h"
#include "backend.h"
#include "config.h"
#include "arkcc_config.h"
#include "opt.h"
#include "pipeline.h"
#include "scatter.h"
#include "irser.h"
#include "diag.h"
#ifdef XHCC
#include "symtab.h"
#include "xh_progress.h"
#include "xh_request.h"
#include "xh_relocation.h"
#include "xh_target_rules.h"
#include "xh_source_reader.h"
#include "xh_pp_stream.h"
#include "xh_package.h"
#include "xh_dependencies.h"
#include "xh_engine_program.h"
#include "xh_engine_c_adapter.h"
#include "xh_engine_object.h"
#include <stdlib.h>
#include <string.h>
#endif
/* Note: <stdio.h> intentionally NOT included - all file I/O goes through
 * fs_read_file/fs_write_file (flash_fs abstraction) to avoid pulling in
 * semihosting-dependent C library functions on STM32. */

/* Buffer sizes come from arkcc_config.h (profile-aware): ARK_SRC_BUF_SIZE,
 * ARK_ASM_BUF_SIZE, ARK_CODE_BUF_SIZE, ARK_OBJ_BUF_SIZE, ARK_LINK_BUF_SIZE.
 * STM32 profile uses much smaller buffers to fit in AXI SRAM. */

/* Place large buffers in .ark_buf section so the linker script can put them
 * in AXI SRAM (0x24000000) on STM32H743. On host builds this is a no-op. */
#ifndef XHCC
static char          g_src[ARK_SRC_BUF_SIZE]   ARK_BUFFER_SECTION;
static char          g_asm[ARK_ASM_BUF_SIZE]   ARK_BUFFER_SECTION;
#else
/* Set only by a successful assembly workspace owner; PP never sees this lease. */
static char         *g_asm;
#endif
static unsigned char g_code[ARK_CODE_BUF_SIZE] ARK_BUFFER_SECTION;

/* Where those buffers ended up.  The STM32H743 target links .ark_buf into
 * the external SDRAM (0xC0000000); the host build and the *_sram.sct
 * fallback keep them on chip.  main() prints this so the layout is a
 * measurement instead of a belief.
 */
unsigned long arkcc_buf_addr(void)
{
#ifdef XHCC
    return (unsigned long)preproc_asm_address();
#else
    return (unsigned long)(void *)g_src;
#endif
}

/* Checkpoints are explicit and allocation-free; keep the existing final arena
 * peak report in the driver unchanged. Labels must outlive compilation. */
#ifdef XHCC
static int progress_ast_active(void) {
    int active = 0;
#if ARKCC_FEATURE_MEMLINT
    active |= g_config.enable_memlint;
#endif
#if ARKCC_FEATURE_ENUMCHECK
    active |= g_config.enable_enumcheck;
#endif
#if ARKCC_FEATURE_UNUSEDRESULT
    active |= g_config.enable_unused_result;
#endif
    return active;
}
#endif
static void memory_phase_begin(const ArkOptions *opts, const char *phase) {
#ifdef XHCC
    if (xh_progress_enabled()) xh_progress_stage("compiler", phase, "begin", opts->input_path);
#endif
    mem_pool_set_phase(phase);
#ifdef XHCC
    if (opts->memory_report) mem_pool_report_phase();
#else
    (void)opts;
#endif
}
static void memory_phase_end(const ArkOptions *opts, const char *phase) {
#ifdef XHCC
    if (xh_progress_enabled()) xh_progress_stage("compiler", phase, "end", opts->input_path);
#else
    (void)phase;
#endif
#ifdef XHCC
    if (opts->memory_report) mem_pool_report_phase();
#else
    (void)opts;
#endif
}

static int derive_output(const char *input, char *out, int cap, const char *ext) {
    int n = ark_strlen(input);
    int el = ark_strlen(ext);
    int i;
    int dot = -1;
    if (n <= 0 || n + el >= cap - 1) return -1;
    for (i = n - 1; i >= 0; i--) {
        if (input[i] == '/' || input[i] == '\\') break;
        if (input[i] == '.') { dot = i; break; }
    }
    if (dot < 0) dot = n;
    {
        int k;
        for (k = 0; k < dot && k < cap - el - 1; k++) out[k] = input[k];
        for (k = 0; k < el && dot + k < cap - 1; k++) out[dot + k] = ext[k];
        out[dot + el] = 0;
    }
    return 0;
}

/* Assembly-input detection by file extension. ".s"/".S" is the traditional
 * suffix; ".asm"/".ASM" (armasm / MSVC style) is accepted too, matching case
 * insensitively so the same command line works on Windows-style trees. */
static int is_asm_input(const char *path) {
    int n;
    if (!path) return 0;
    n = ark_strlen(path);
    if (n >= 4 && path[n - 4] == '.' &&
        (path[n - 3] == 'a' || path[n - 3] == 'A') &&
        (path[n - 2] == 's' || path[n - 2] == 'S') &&
        (path[n - 1] == 'm' || path[n - 1] == 'M')) return 1;
    if (n >= 2 && path[n - 2] == '.' &&
        (path[n - 1] == 's' || path[n - 1] == 'S')) return 1;
    return 0;
}

static int write_binary(const char *path, const unsigned char *data, int n) {
    int wr = fs_write_file(path, data, n);
    if (wr != n) {
        diag_tool(DIAG_SEV_ERROR, path, "cannot write output file", 0,0,0,0,0,0);
        return ARK_ERR_IO;
    }
    return ARK_OK;
}

static int write_text(const char *path, const char *s) {
    int n = ark_strlen(s);
    int wr = fs_write_file(path, (const unsigned char *)s, n);
    if (wr != n) {
        diag_tool(DIAG_SEV_ERROR, path, "cannot write output file", 0,0,0,0,0,0);
        return ARK_ERR_IO;
    }
    return ARK_OK;
}

#if !defined(XHCC) || XH_WITH_LINKER
/* Name the tool-stage diagnostics are anchored to. armlink reports against the
 * output image; we do the same, and fall back to a literal when no image name
 * is in scope yet. */
static const char *g_ld_image = "<link>";
#ifdef XHCC
static const char *g_relocation_target="arm";
#endif

/* "0x%08X" for diagnostics: diag_num only renders decimal, and a hex address
 * in decimal would be unreadable and unsearchable. */
static const char *ld_hex(char *buf, unsigned v) {
    static const char hexd[] = "0123456789ABCDEF";
    int i;
    buf[0] = '0'; buf[1] = 'x';
    for (i = 0; i < 8; i++) buf[2 + i] = hexd[(v >> ((7 - i) * 4)) & 0xF];
    buf[10] = 0;
    return buf;
}

/* === Binary ARM linker (ARKOBJ2) ===
 * Merges multiple .ark_obj files: concatenates code sections, builds a global
 * symbol table with weak-symbol precedence (strong > weak, first weak wins),
 * and resolves cross-object relocations (BL/B.W/B<cond>.W/R_ARM_ABS32). */
/* Sizes come from arkcc_config.h (section 9) so a big program can raise them
 * without touching the linker; overflow is reported (see ld_table_overflow).
 * The per-profile numbers there are the truth -- do not redefine them here. */
#define LD_MAX_SYMS   ARK_LINK_MAX_SYMS
#define LD_MAX_RELOCS ARK_LINK_MAX_RELOCS

typedef struct LdSym {
    char name[128];
    int  offset;   /* offset within merged code */
    int  is_weak;
} LdSym;

typedef struct LdReloc {
    char name[128];
    int  offset;   /* offset within merged code (adjusted by object base) */
    int  type;     /* 1=BL, 2=B.W, 3=B<cond>.W, 4=R_ARM_ABS32, 6=data addr */
    int  obj;      /* 0-based index of the object it came from (--reloc-data) */
} LdReloc;

/* --reloc-data, cross-object form: a MOVW/MOVT pair that must hold the
 * final address of a global defined in *another* object.
 *
 * Why type 6 is not enough: a type-6 site means "this object's own data
 * window moved by delta", which that object alone can answer.  An external
 * global needs two facts that only the whole link set can supply -- which
 * object defines it, and where that object's window ended up -- so the site
 * is emitted as movw/movt #0 plus a named relocation and resolved here.  The
 * previous behaviour (no symbol, no relocation) folded every external global
 * to MOV r,#0 / STR r,[r] : a store into the vector table, with exit code 0.
 * Keep this number in step with ARM_RELOC_DATA_SYM in backend_arm.c. */
#define ARM_RELOC_DATA_SYM 15

/* One global object exported by an object file (symbol type 1). */
typedef struct LdDataSym {
    char     name[128];
    unsigned addr;     /* absolute address as compiled (pre-relocation) */
    int      obj;      /* object that defines it */
    int      is_weak;
} LdDataSym;

/* Per-object SRAM footprint reported by the object's reserved
 * __arkcc_ram_start / __arkcc_ram_end symbols (absolute addresses). */
typedef struct LdRam {
    unsigned start;
    unsigned end;
    int      have_start;
    int      have_end;
} LdRam;

/* Per-object bookkeeping. Sized from arkcc_config.h (host 1024 / board 64);
 * going over it used to be silent (the object's code was merged but its RAM
 * window and __arkcc_init_globals body were skipped), so the count is now
 * checked up front. */
#define LD_MAX_OBJS ARK_LINK_MAX_OBJS

/* The two image-sized link buffers are static arrays on the board but come from
 * the pool on the host, so their capacity cannot be recovered with sizeof();
 * every size check uses this one name. */
#define LD_BUF_SIZE ARK_LINK_BUF_SIZE
static LdRam    g_ld_ram[LD_MAX_OBJS];
static int      g_ld_ram_obj_count = 0;
/* --reloc-data: how far each object's data window had to move, and the address
 * of its own __arkcc_init_globals body (-1 = the object has none).  Both are
 * filled while loading, then used once the whole link set is known. */
static int      g_ld_data_delta[LD_MAX_OBJS];
static int      g_ld_init_body[LD_MAX_OBJS];
/* --reloc-text: where each object started in the merged code buffer, and the
 * base it was compiled against.  The delta the linker has to apply is
 * (image base + code base) - compiled base, which is exactly the difference
 * between where the address will be and where the object thought it would be. */
static int      g_ld_code_base[LD_MAX_OBJS];
static unsigned g_ld_text_base[LD_MAX_OBJS];
static int      g_ld_have_text_base[LD_MAX_OBJS];
/* Highest SRAM address the relocated data reaches; checked against the stack
 * pointer once the scatter file (if any) has been read. */
static unsigned g_ld_data_top = 0;
/* Number of duplicate compiler-runtime symbols silently merged (see ld_add_sym). */
static int      ld_rt_dup_count = 0;
/* Entries that did not fit in the symbol / relocation table. Any drop makes
 * the image wrong (e.g. Reset_Handler disappears -> no vector table), so the
 * link refuses to write output when this is non-zero. */
static int      ld_table_overflow = 0;

/* The three tables are the biggest single block of link-time memory: at the
 * STM32 profile (512 entries of 136/140 bytes) they are ~213 KB, which does not
 * fit in the H743's 288 KB SRAM1-3 region together with the rest of .data/.bss
 * (measured: link failed with "Sections of aggregate size 0x8ecc bytes could
 * not fit").  They go into .ark_buf like every other large buffer, i.e. the
 * SDRAM/AXI work area; both counts are reset at the start of each link, so the
 * placement costs nothing at runtime and nothing when -link is not running. */
static LdSym    g_ld_syms[LD_MAX_SYMS]     ARK_BUFFER_SECTION;
static int      g_ld_sym_count = 0;
static LdReloc  g_ld_relocs[LD_MAX_RELOCS] ARK_BUFFER_SECTION;
static int      g_ld_reloc_count = 0;
/* Globals exported by the loaded objects (--reloc-data, cross-object). */
static LdDataSym g_ld_dsyms[LD_MAX_SYMS]   ARK_BUFFER_SECTION;
static int       g_ld_dsym_count = 0;

static int rd_le32(const unsigned char *p) {
    /* Byte-wise through a volatile pointer on purpose: do not let the
     * compiler fold this into one wide load. These reads walk the *byte
     * stream of an object file*, where 4-byte fields frequently land on
     * offsets that are not 4-byte aligned (a name of arbitrary length is
     * followed by the next field). On-chip RAM tolerates that; the 16-bit
     * SDRAM bus on the STM32H743 target does not - measured on the board:
     * the same address read byte-wise gave 45 (the symbol count) while a
     * folded word read gave 0, so the whole symbol table collapsed to zero
     * entries, ld_find_global("Reset_Handler") failed, and the vector
     * table was never written. A wide load here is an optimisation that
     * changes behaviour, so it is opted out explicitly. */
    const volatile unsigned char *v = p;
    return (int)((unsigned)v[0] | ((unsigned)v[1] << 8) |
                 ((unsigned)v[2] << 16) | ((unsigned)v[3] << 24));
}

/* find_global: prefer strong over weak; first weak if no strong.
 * Returns symbol index, or -1 if not found. */
static int ld_find_global(const char *name) {
    int weak_idx = -1;
    int i;
    for (i = 0; i < g_ld_sym_count; i++) {
        if (ark_streq(g_ld_syms[i].name, name)) {
            if (!g_ld_syms[i].is_weak) return i;  /* strong wins */
            if (weak_idx < 0) weak_idx = i;       /* first weak */
        }
    }
    return weak_idx;
}

/* Add a symbol; strong overrides weak, weak skipped if strong exists. */
static void ld_add_sym(const char *name, int offset, int is_weak) {
    int idx, n;
    if (g_ld_sym_count >= LD_MAX_SYMS) { ld_table_overflow++; return; }
    idx = ld_find_global(name);
    if (idx >= 0 && !g_ld_syms[idx].is_weak && is_weak) return;  /* strong exists, skip weak */
    if (idx >= 0 && g_ld_syms[idx].is_weak && !is_weak) {       /* strong overrides weak */
        g_ld_syms[idx].offset = offset;
        g_ld_syms[idx].is_weak = 0;
        return;
    }
    if (idx >= 0) {
        if (!g_ld_syms[idx].is_weak && !is_weak) {
            /* Every object re-emits the private runtime helpers (__aeabi_*,
             * __arkcc_*). They are bit-identical, so "first definition wins"
             * is correct and warning once per helper per object is pure noise;
             * keep a count and report it in one line instead. */
            if (name[0] == '_' && name[1] == '_') {
                ld_rt_dup_count++;
            } else {
                diag_tool(DIAG_SEV_WARNING, g_ld_image,
                          "duplicate strong symbol %sq, using first definition",
                          name, 0,0,0,0,0);
            }
        }
        return;  /* duplicate (same strength), keep first */
    }
    n = 0;
    while (name[n] && n < (int)sizeof(g_ld_syms[g_ld_sym_count].name) - 1) {
        g_ld_syms[g_ld_sym_count].name[n] = name[n]; n++;
    }
    g_ld_syms[g_ld_sym_count].name[n] = 0;
    g_ld_syms[g_ld_sym_count].offset = offset;
    g_ld_syms[g_ld_sym_count].is_weak = is_weak;
    g_ld_sym_count++;
}

static void ld_add_reloc(const char *name, int offset, int type, int obj) {
    int n;
    if (g_ld_reloc_count >= LD_MAX_RELOCS) { ld_table_overflow++; return; }
    n = 0;
    while (name[n] && n < (int)sizeof(g_ld_relocs[g_ld_reloc_count].name) - 1) {
        g_ld_relocs[g_ld_reloc_count].name[n] = name[n]; n++;
    }
    g_ld_relocs[g_ld_reloc_count].name[n] = 0;
    g_ld_relocs[g_ld_reloc_count].offset = offset;
    g_ld_relocs[g_ld_reloc_count].type = type;
    g_ld_relocs[g_ld_reloc_count].obj = obj;
    g_ld_reloc_count++;
}

/* find_dsym: strong beats weak, first weak otherwise (same policy as code
 * labels).  Two strong definitions with different addresses are a genuine
 * duplicate-object error, so that is reported rather than silently picking
 * one: the two copies would keep separate state. */
static int ld_find_dsym(const char *name) {
    int weak_idx = -1;
    int i;
    for (i = 0; i < g_ld_dsym_count; i++) {
        if (ark_streq(g_ld_dsyms[i].name, name)) {
            if (!g_ld_dsyms[i].is_weak) return i;
            if (weak_idx < 0) weak_idx = i;
        }
    }
    return weak_idx;
}

static void ld_add_dsym(const char *name, unsigned addr, int obj, int is_weak) {
    int idx, n;
    if (g_ld_dsym_count >= LD_MAX_SYMS) { ld_table_overflow++; return; }
    idx = ld_find_dsym(name);
    if (idx >= 0) {
        if (!g_ld_dsyms[idx].is_weak && is_weak) return;   /* strong wins */
        if (g_ld_dsyms[idx].is_weak && !is_weak) {         /* strong overrides */
            g_ld_dsyms[idx].addr = addr;
            g_ld_dsyms[idx].obj = obj;
            g_ld_dsyms[idx].is_weak = 0;
            return;
        }
        if (!g_ld_dsyms[idx].is_weak && !is_weak &&
            g_ld_dsyms[idx].addr != addr) {
            char b1[12], b2[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "global variable %sq is defined twice (addresses %s and %s); "
                      "the two copies would hold separate values, so no image "
                      "was written",
                      name, ld_hex(b1, g_ld_dsyms[idx].addr), ld_hex(b2, addr),
                      0, 0, 0);
            return;  /* first definition kept; the error aborts the link */
        }
        return;
    }
    n = 0;
    while (name[n] && n < (int)sizeof(g_ld_dsyms[g_ld_dsym_count].name) - 1) {
        g_ld_dsyms[g_ld_dsym_count].name[n] = name[n]; n++;
    }
    g_ld_dsyms[g_ld_dsym_count].name[n] = 0;
    g_ld_dsyms[g_ld_dsym_count].addr = addr;
    g_ld_dsyms[g_ld_dsym_count].obj = obj;
    g_ld_dsyms[g_ld_dsym_count].is_weak = is_weak;
    g_ld_dsym_count++;
}

/* Implemented in the ARM backend (same encoder the assembler uses, so the
 * linker cannot drift from it). */
extern int arm_patch_movw_movt(unsigned char *code, int code_len, int off, int delta);
extern int arm_patch_branch(unsigned char *code,int code_len,int off,int kind,int target,int place);

/* --reloc-data: give every object its own slice of SRAM.
 *
 * Why the linker needs the compiler's help here: an ARM image carries absolute
 * data addresses baked into MOVW/MOVT pairs, so a data section cannot simply be
 * copied elsewhere at link time -- the instructions that use it have to be
 * rewritten too.  Codegen marks those pairs (.arkdata -> relocation type 6) and
 * the assembler records their offsets; this function decides the new bases and
 * applies the delta.
 *
 * Object 0 keeps the base it was compiled against, so a single-object link is
 * unaffected; each following window is placed after the previous one, 8-byte
 * aligned (AAPCS).  A pair whose bytes do not decode as MOVW+same-register-MOVT
 * is a hard error: that object was built without --reloc-data and writing the
 * image anyway would run with stale addresses.
 *
 * Returns 0 on success, -1 when the image must not be written. */
static int ld_relocate_data(unsigned char *code, int code_len) {
    int i, k, placed = 0;
    unsigned cursor = 0;
    g_ld_data_top = 0;
    for (i = 0; i < LD_MAX_OBJS; i++) {
        LdRam *r = &g_ld_ram[i];
        unsigned size, nb, delta;
        if (!r->have_start || !r->have_end) continue;
        if (r->end <= r->start) { g_ld_data_delta[i] = 0; continue; }
        size = r->end - r->start;
        if (placed == 0) {
            g_ld_data_delta[i] = 0;
            cursor = r->end;
            placed++;
            continue;
        }
        nb = (cursor + 7u) & ~7u;
        delta = nb - r->start;
        g_ld_data_delta[i] = (int)delta;
        r->start = nb;
        r->end   = nb + size;
        cursor   = r->end;
        placed++;
        if (delta != 0) {
            int patched = 0;
            for (k = 0; k < g_ld_reloc_count; k++) {
                if (g_ld_relocs[k].type != 6) continue;
                if (g_ld_relocs[k].obj != i) continue;
                if (arm_patch_movw_movt(code, code_len, g_ld_relocs[k].offset,
                                        (int)delta) != 0) {
                    char b1[12], b2[12];
                    diag_tool(DIAG_SEV_ERROR, g_ld_image,
                              "data address at offset %s (object #%s) is not a "
                              "MOVW/MOVT pair; that object was compiled without "
                              "--reloc-data - recompile every object with it, or "
                              "link without it",
                              diag_num(b1, g_ld_relocs[k].offset),
                              diag_num(b2, i), 0,0,0,0);
                    return -1;
                }
                patched++;
            }
            if (patched == 0) {
                char b1[12];
                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                          "object #%s declares data but carries no relocatable "
                          "address (compiled without --reloc-data); its globals "
                          "would still point at the previous object's window",
                          diag_num(b1, i), 0,0,0,0,0);
                return -1;
            }
        }
    }
    g_ld_data_top = cursor;
    return 0;
}

/* --reloc-data, cross-object form: write the final address of every
 * externally referenced global into its movw/movt pair.
 *
 * Must run *after* ld_relocate_data: the answer is (definition address +
 * the data-window delta of the object that defines it), and those deltas do
 * not exist until every window has been placed.  Unlike the type-6 pass this
 * cannot skip delta 0 -- object #0 keeps its window, so its globals need
 * their address written by this pass alone.  The site was emitted as
 * movw/movt #0, therefore "adding" the final address yields exactly it.
 *
 * An undefined global is a hard error.  There is no correct address to fall
 * back to, and the previous silent fallback (0) was a write into the vector
 * table. */
static int ld_resolve_data_syms(unsigned char *code, int code_len) {
    int k, bad = 0;
    for (k = 0; k < g_ld_reloc_count; k++) {
        int idx;
        unsigned final;
        if (g_ld_relocs[k].type != ARM_RELOC_DATA_SYM) continue;
        idx = ld_find_dsym(g_ld_relocs[k].name);
        if (idx < 0) {
            char b1[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "unresolved global variable %sq (referenced from object "
                      "#%s); no object in this link defines it, so its address "
                      "is unknown and no image was written",
                      g_ld_relocs[k].name,
                      diag_num(b1, g_ld_relocs[k].obj), 0,0,0,0);
            bad++;
            continue;
        }
        final = g_ld_dsyms[idx].addr;
        if (g_ld_dsyms[idx].obj >= 0 && g_ld_dsyms[idx].obj < LD_MAX_OBJS)
            final = (unsigned)((int)final + g_ld_data_delta[g_ld_dsyms[idx].obj]);
        if (arm_patch_movw_movt(code, code_len, g_ld_relocs[k].offset,
                                (int)final) != 0) {
            char b1[12], b2[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "the external data reference at offset %s (object #%s) is "
                      "not a MOVW/MOVT pair; that object did not come from this "
                      "compiler, so no image was written",
                      diag_num(b1, g_ld_relocs[k].offset),
                      diag_num(b2, g_ld_relocs[k].obj), 0,0,0,0);
            bad++;
        }
    }
    return bad > 0 ? -1 : 0;
}

/* --reloc-text: rewrite every MOVW/MOVT pair that carries an address inside an
 * object's own code/rodata window.
 *
 * Why this cannot be done earlier: the object was assembled with
 * `g_flash_base + offset` baked straight into the instruction stream, and the
 * linker is the first thing that knows where the object really ends up.  A
 * single-object image whose base equals the compile-time base produces
 * delta 0 and this loop changes nothing, which is why the switch is off by
 * default.
 *
 * The delta is per object, not global: object #1 starts after object #0, so its
 * baked addresses are short by exactly that much.  That is also why the obj
 * file records the compile-time base rather than the linker being asked to
 * assume one -- assuming is how the wrong answer got here in the first place.
 *
 * Returns -1 when the image must not be written: a site whose bytes are not a
 * MOVW+same-register-MOVT pair means something other than codegen wrote it, and
 * a site with no base to compare against means the object lost its descriptor. */
static int ld_relocate_text(unsigned char *code, int code_len,
                            unsigned image_base) {
    int i, k;

    /* Every declared site needs a base.  Check first: patching half the image
     * and then discovering the other half is unattributable would leave a
     * wrong binary on disk. */
    for (k = 0; k < g_ld_reloc_count; k++) {
        int o = g_ld_relocs[k].obj;
        if (g_ld_relocs[k].type != 12) continue;
        if (o < 0 || o >= LD_MAX_OBJS || !g_ld_have_text_base[o]) {
            char b1[12], b2[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "object #%s carries a --reloc-text site at offset %s but no "
                      "__arkcc_text_base descriptor, so its absolute addresses "
                      "cannot be corrected; recompile that object with arkcc "
                      "0.8.0 or drop --reloc-text",
                      diag_num(b1, o), diag_num(b2, g_ld_relocs[k].offset),
                      0,0,0,0);
            return -1;
        }
    }

    for (i = 0; i < LD_MAX_OBJS; i++) {
        unsigned delta;
        if (!g_ld_have_text_base[i]) continue;
        delta = (image_base + (unsigned)g_ld_code_base[i]) - g_ld_text_base[i];
        if (delta == 0) continue;      /* compiled for exactly where it landed */
        for (k = 0; k < g_ld_reloc_count; k++) {
            if (g_ld_relocs[k].type != 12) continue;
            if (g_ld_relocs[k].obj != i) continue;
            if (arm_patch_movw_movt(code, code_len, g_ld_relocs[k].offset,
                                    (int)delta) != 0) {
                char b1[12], b2[12], b3[12];
                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                          "absolute address at offset %s (object #%s) is not a "
                          "MOVW/MOVT pair, so a %s-byte shift cannot be applied; "
                          "the image would call the old address",
                          diag_num(b1, g_ld_relocs[k].offset), diag_num(b2, i),
                          ld_hex(b3, delta), 0, 0, 0);
                return -1;
            }
        }
    }
    return 0;
}

/* Patch a Thumb-2 branch or absolute reference in the merged code buffer. */
static void ld_patch_ref(unsigned char *code, int code_size, int pc, int target, int type) {
    if (pc < 0 || pc + 4 > code_size) {
        {
            char b1[12], b2[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "relocation offset %s out of bounds (code size %s)",
                      diag_num(b1, pc), diag_num(b2, code_size), 0,0,0,0);
        }
        return;
    }
#ifdef XHCC
    if(type==4||type==5||type==8||type==9){XhRelocContext context;context.symbol=(uint64_t)(unsigned)target;context.addend=0;context.place=(uint64_t)(unsigned)pc;context.image_base=0;
        if(xh_relocation_apply(g_relocation_target,type==4?"ABS32":type==5?"PC32":type==8?"ABS32_ADD":"PC32_ADD",code,(size_t)code_size,(size_t)pc,&context))diag_tool(DIAG_SEV_ERROR,g_ld_image,"relocation formula failed; image was not written",0,0,0,0,0,0);return;}
#endif
    if (type == 4) {
        /* R_ARM_ABS32 / R_386_32: 4-byte absolute address */
        code[pc]     = (unsigned char)(target & 0xFF);
        code[pc + 1] = (unsigned char)((target >> 8) & 0xFF);
        code[pc + 2] = (unsigned char)((target >> 16) & 0xFF);
        code[pc + 3] = (unsigned char)((target >> 24) & 0xFF);
        return;
    }
    if (type == 10 || type == 11) {
        /* LDR rd, =sym: the object baked MOVW/MOVT of its own flash base
         * with the symbol still unknown, so the patch is a delta of the
         * symbol's offset in the final image (+1 for a function label:
         * a Thumb function pointer must carry bit 0). */
        int delta = target + ((type == 11) ? 1 : 0);
        if (arm_patch_movw_movt(code, code_size, pc, delta) != 0) {
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "a cross-object address does not point at a "
                      "MOVW/MOVT pair; that object was not produced by "
                      "this compiler",
                      0, 0, 0, 0, 0, 0);
        }
        return;
    }
    if (type == 8) {
        /* x86 absolute 32-bit address plus the addend the site already
         * holds (`[sym+disp]` on i386).  Type 4 overwrites the field, so
         * it cannot carry the disp. */
        unsigned v = ((unsigned)code[pc]      ) |
                     ((unsigned)code[pc + 1] << 8)  |
                     ((unsigned)code[pc + 2] << 16) |
                     ((unsigned)code[pc + 3] << 24);
        v += (unsigned)target;
        code[pc]     = (unsigned char)(v & 0xFF);
        code[pc + 1] = (unsigned char)((v >> 8) & 0xFF);
        code[pc + 2] = (unsigned char)((v >> 16) & 0xFF);
        code[pc + 3] = (unsigned char)((v >> 24) & 0xFF);
        return;
    }
    if (type == 9) {
        /* x86 PC-relative disp32 plus the addend the site already holds
         * (`[sym+disp]` on x86-64, RIP-relative). */
        int off = (int)(((unsigned)code[pc]      ) |
                        ((unsigned)code[pc + 1] << 8)  |
                        ((unsigned)code[pc + 2] << 16) |
                        ((unsigned)code[pc + 3] << 24));
        int disp = target - (pc + 4) + off;
        code[pc]     = (unsigned char)(disp & 0xFF);
        code[pc + 1] = (unsigned char)((disp >> 8) & 0xFF);
        code[pc + 2] = (unsigned char)((disp >> 16) & 0xFF);
        code[pc + 3] = (unsigned char)((disp >> 24) & 0xFF);
        return;
    }
    if (type == 5) {
        /* R_386_PC32: x86 PC-relative disp32 (relative to next instr = pc+4) */
        int disp = target - (pc + 4);
        code[pc]     = (unsigned char)(disp & 0xFF);
        code[pc + 1] = (unsigned char)((disp >> 8) & 0xFF);
        code[pc + 2] = (unsigned char)((disp >> 16) & 0xFF);
        code[pc + 3] = (unsigned char)((disp >> 24) & 0xFF);
        return;
    }
#if defined(XHCC) && ARKCC_BACKEND_ARM
    if(type==1||type==2||type==3){
        if(arm_patch_branch(code,code_size,pc,type,target,pc))
            diag_tool(DIAG_SEV_ERROR,g_ld_image,"ARM branch relocation rule failed; image was not written",0,0,0,0,0,0);
        return;
    }
#endif
    {
        /* Relative branch: BL(T1) / B.W(T4) / B<cond>.W(T3) */
        int offset = target - pc - 4;
        int off2 = offset >> 1;
        unsigned hi, lo;
        if (type == 1) {
            /* BL T1 - 25-bit signed range */
            int s  = (off2 >> 23) & 1;
            int i1 = (off2 >> 22) & 1;
            int i2 = (off2 >> 21) & 1;
            int imm10 = (off2 >> 11) & 0x3FF;
            int imm11 = off2 & 0x7FF;
            int j1 = (~(i1 ^ s)) & 1;
            int j2 = (~(i2 ^ s)) & 1;
            hi = 0xF000u | (unsigned)(s << 10) | (unsigned)imm10;
            lo = 0xD000u | (unsigned)(j1 << 13) | (unsigned)(j2 << 11) | (unsigned)imm11;
        } else if (type == 2) {
            /* B.W T4 - 25-bit signed range */
            int s  = (off2 >> 23) & 1;
            int i1 = (off2 >> 22) & 1;
            int i2 = (off2 >> 21) & 1;
            int imm10 = (off2 >> 11) & 0x3FF;
            int imm11 = off2 & 0x7FF;
            int j1 = (~(i1 ^ s)) & 1;
            int j2 = (~(i2 ^ s)) & 1;
            hi = 0xF000u | (unsigned)(s << 10) | (unsigned)imm10;
            lo = 0x9000u | (unsigned)(j1 << 13) | (unsigned)(j2 << 11) | (unsigned)imm11;
        } else {
            /* B<cond>.W T3 - 21-bit signed range; preserve cond from existing hi word */
            unsigned old_hi = (unsigned)code[pc] | ((unsigned)code[pc + 1] << 8);
            int cond = (old_hi >> 6) & 0xF;
            int s  = (off2 >> 19) & 1;
            int i1 = (off2 >> 18) & 1;
            int i2 = (off2 >> 17) & 1;
            int imm6  = (off2 >> 11) & 0x3F;
            int imm11 = off2 & 0x7FF;
            hi = 0xF000u | (unsigned)(s << 10) | (unsigned)(cond << 6) | (unsigned)imm6;
            lo = 0x8000u | (unsigned)(i1 << 13) | (unsigned)(i2 << 11) | (unsigned)imm11;
        }
        code[pc]     = (unsigned char)(hi & 0xFF);
        code[pc + 1] = (unsigned char)((hi >> 8) & 0xFF);
        code[pc + 2] = (unsigned char)(lo & 0xFF);
        code[pc + 3] = (unsigned char)((lo >> 8) & 0xFF);
    }
}

/* === Cortex-M vector table generation ===
 * Generates a vector table at the start of the linked binary. Each entry is
 * a 4-byte little-endian address. Entry 0 = initial SP; entries 1-15 =
 * system exception handlers; entries 16+ = peripheral IRQ handlers.
 * Handler addresses are resolved from the global symbol table as
 * flash_base + symbol_offset, with the Thumb bit (bit 0) set: on exception
 * entry the core loads EPSR.T from that bit, so an even address makes a
 * Cortex-M core take an INVSTATE UsageFault instead of running the handler.
 * Unresolved entries are filled with Default_Handler (if defined) or 0.
 *
 * NOTE: arm_link() in backend_arm.c builds the same table for the
 * single-file path; both must keep the Thumb bit. */

#define LD_VECTOR_TABLE_ENTRIES 256  /* 1024 bytes; covers STM32F4/H7 */

static const char *g_ld_vector_names[] = {
    NULL,                 /* 0: initial SP */
    "Reset_Handler",      /* 1 */
    "NMI_Handler",        /* 2 */
    "HardFault_Handler",  /* 3 */
    "MemManage_Handler",  /* 4 */
    "BusFault_Handler",   /* 5 */
    "UsageFault_Handler", /* 6 */
    NULL, NULL, NULL, NULL, /* 7-10: reserved */
    "SVC_Handler",        /* 11 */
    "DebugMon_Handler",   /* 12 */
    NULL,                 /* 13: reserved */
    "PendSV_Handler",     /* 14 */
    "SysTick_Handler"     /* 15 */
};
#define LD_SYSTEM_VECTOR_COUNT 16

/* Write a 4-byte LE address into out_buf[off]. */
static void ld_write_word(unsigned char *buf, int off, unsigned val) {
    buf[off]     = (unsigned char)(val & 0xFF);
    buf[off + 1] = (unsigned char)((val >> 8) & 0xFF);
    buf[off + 2] = (unsigned char)((val >> 16) & 0xFF);
    buf[off + 3] = (unsigned char)((val >> 24) & 0xFF);
}

/* Generate vector table at out_buf[0..vt_size-1].
 * Handler addresses = flash_base + symbol_offset (symbols already adjusted).
 * Returns vt_size in bytes (LD_VECTOR_TABLE_ENTRIES * 4). */
static int ld_build_vector_table(unsigned char *out_buf,
                                  unsigned flash_base,
                                  unsigned initial_sp) {
    int i;
    int vt_size = LD_VECTOR_TABLE_ENTRIES * 4;
    unsigned default_addr = 0;

    /* Find Default_Handler for filling unresolved entries */
    {
        int idx = ld_find_global("Default_Handler");
        if (idx >= 0)   /* bit 0 = Thumb bit; 0 stays 0 ("no handler") */
            default_addr = (flash_base + (unsigned)g_ld_syms[idx].offset) | 1u;
    }

    /* Entry 0: initial SP */
    ld_write_word(out_buf, 0, initial_sp);

    /* Fill entries 1..N with Default_Handler (or 0) */
    for (i = 1; i < LD_VECTOR_TABLE_ENTRIES; i++)
        ld_write_word(out_buf, i * 4, default_addr);

    /* Fill in known system exception handlers */
    for (i = 1; i < LD_SYSTEM_VECTOR_COUNT; i++) {
        if (g_ld_vector_names[i]) {
            int idx = ld_find_global(g_ld_vector_names[i]);
            if (idx >= 0) {
                unsigned addr = (flash_base + (unsigned)g_ld_syms[idx].offset) | 1u;
                ld_write_word(out_buf, i * 4, addr);
            }
        }
    }
    return vt_size;
}

/* Point the reset vector at a trampoline that runs the initialiser before
 * Reset_Handler:
 *
 *     PUSH {r5, r6, r7, lr}
 *     BL   __arkcc_init_globals
 *     BL   Reset_Handler        (a Reset_Handler that returns lands on LR)
 *     POP  {r5, r6, r7, pc}
 *
 * The BL matters: `B.W Reset_Handler` looks smaller, but a plain branch leaves
 * LR holding whatever the last call put there (measured: the chain's own BL
 * left LR pointing into the chain, so Reset_Handler's epilogue returned into
 * the middle of it and popped an empty stack - the harness saw an unmapped
 * read at the stack top).  Saving LR here makes the trampoline a normal
 * caller: Reset_Handler gets a return address, and a Reset_Handler that
 * returns ends up exactly where a bare one would (the LR value the core had
 * at reset - indeterminate on real hardware, which is why a reset handler
 * must not return).  Both BLs are filled in by ld_patch_ref, the same patcher
 * the object relocations use, so there is exactly one place that knows the
 * ARM encodings.
 *
 * The prologue is the one the ARM backend emits for every function, down to
 * the register list (0xB5E0 = PUSH {r5, r6, r7, lr}): the board's app loader
 * checks the word the reset vector points at for exactly that shape before it
 * runs an image ("not an arkc image (bad prologue)").  PUSH {lr} alone would
 * be smaller and equally correct, but the loader would refuse the image.
 *
 * It is needed whenever Reset_Handler's own call cannot reach every init body.
 * Each object that owns .data/.bss emits a `__arkcc_init_globals` body under
 * that one name, so the symbol keeps the first and the others would never run.
 * Two things make this invisible from the call site:
 *   - a call from the object that owns the body is resolved at compile time to
 *     that body's own offset and recorded as a --reloc-text delta site, which
 *     carries no symbol at all, so the link cannot re-point it; and
 *   - `calls_init` (a named relocation to the symbol) therefore says nothing
 *     about the other objects' bodies.
 * Measured on the board: with two objects, the second object's `b_bias` stayed
 * at its SRAM power-up value and a call through a function pointer returned
 * garbage while the link reported success. The body the baked call reaches is
 * initialised twice here; that is idempotent (absolute stores, absolute
 * zeroing).
 *
 * Returns 0 on success (including "not needed"), else an ARK_ERR_* after the
 * reason has been reported. */
static int ld_init_trampoline(unsigned char *out_buf, int *out_len_p,
                              unsigned flash_base, int verbose) {
    int init_idx  = ld_find_global("__arkcc_init_globals");
    int reset_idx = ld_find_global("Reset_Handler");
    int calls_init = 0;
    int nbodies = 0;
    int k, t0;
    int out_len = *out_len_p;

    for (k = 0; k < g_ld_reloc_count; k++)
        if (ark_streq(g_ld_relocs[k].name, "__arkcc_init_globals")) {
            calls_init = 1;
            break;
        }
    for (k = 0; k < LD_MAX_OBJS; k++)
        if (g_ld_init_body[k] >= 0) nbodies++;

    if (init_idx < 0 || reset_idx < 0 || (calls_init && nbodies <= 1))
        return 0;

    if ((out_len & 3) != 0) {
        if (out_len + 2 > LD_BUF_SIZE) {
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "no room for the __arkcc_init_globals trampoline; "
                      "raise ARK_LINK_BUF_SIZE", 0,0,0,0,0,0);
            return ARK_ERR_IO;
        }
        out_buf[out_len++] = 0xBF;   /* NOP (align to 4) */
        out_buf[out_len++] = 0x00;
    }
    if (out_len + 16 > LD_BUF_SIZE) {
        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                  "no room for the __arkcc_init_globals trampoline; "
                  "raise ARK_LINK_BUF_SIZE", 0,0,0,0,0,0);
        return ARK_ERR_IO;
    }
    if (g_ld_reloc_count + 2 > LD_MAX_RELOCS) {
        char b1[12], b2[12];
        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                  "relocation table is full (%s of %s); the startup trampoline "
                  "cannot be resolved - raise ARK_LINK_MAX_RELOCS and relink",
                  diag_num(b1, g_ld_reloc_count), diag_num(b2, LD_MAX_RELOCS),
                  0,0,0,0);
        return ARK_ERR_LINK;
    }
    t0 = out_len;
    /* PUSH {r5,r6,r7,lr} = B5E0, two BL T1 placeholders (F000 D000), then
     * POP {r5,r6,r7,pc} = BDE0 and two bytes of padding (the block is kept
     * 4-byte aligned, and padding behind an unconditional POP never runs).
     * ld_patch_ref overwrites both BL halves. */
    out_buf[t0 + 0] = 0xE0; out_buf[t0 + 1] = 0xB5;
    out_buf[t0 + 2] = 0xF0; out_buf[t0 + 3] = 0x00;
    out_buf[t0 + 4] = 0xD0; out_buf[t0 + 5] = 0x00;
    out_buf[t0 + 6] = 0xF0; out_buf[t0 + 7] = 0x00;
    out_buf[t0 + 8] = 0xD0; out_buf[t0 + 9] = 0x00;
    out_buf[t0 + 12] = 0xE0; out_buf[t0 + 13] = 0xBD;
    out_buf[t0 + 14] = 0x00; out_buf[t0 + 15] = 0x00;
    ld_add_reloc("__arkcc_init_globals", t0 + 4, 1, 0);
    ld_add_reloc("Reset_Handler", t0 + 8, 1, 0);
    out_len += 16;
    ld_write_word(out_buf, 4, (flash_base + (unsigned)t0) | 1u);
    *out_len_p = out_len;
    if (verbose)
        ark_log("[link] note: %s; reset vector points at a trampoline at "
                "0x%08X\n",
                (nbodies > 1)
                ? "several objects own .data/.bss, and the init body "
                  "Reset_Handler's own (baked) call reaches is only the first "
                  "of them - the chain must run for all"
                : "Reset_Handler does not call __arkcc_init_globals (globals "
                  "live in another object)",
                flash_base + (unsigned)t0);
    return 0;
}

#endif /* !defined(XHCC) || XH_WITH_LINKER */

/* Append one ARKOBJ2 symbol-table entry and return the new length:
 * name_len(4) + name(name_len) + offset(4) + type(1) + is_weak(1). */
static int obj_put_sym(unsigned char *buf, int ol, const char *nm,
                       unsigned off, int type, int weak) {
    int nl = ark_strlen(nm) + 1;
    int k;
    buf[ol++] = (unsigned char)(nl & 0xFF);
    buf[ol++] = (unsigned char)((nl >> 8) & 0xFF);
    buf[ol++] = (unsigned char)((nl >> 16) & 0xFF);
    buf[ol++] = (unsigned char)((nl >> 24) & 0xFF);
    for (k = 0; k < nl; k++) buf[ol++] = (unsigned char)nm[k];
    buf[ol++] = (unsigned char)(off & 0xFF);
    buf[ol++] = (unsigned char)((off >> 8) & 0xFF);
    buf[ol++] = (unsigned char)((off >> 16) & 0xFF);
    buf[ol++] = (unsigned char)((off >> 24) & 0xFF);
    buf[ol++] = (unsigned char)type;
    buf[ol++] = (unsigned char)weak;
    return ol;
}

/* Reserved symbol names that describe the object's SRAM footprint rather than
 * a code label. The -link stage consumes them instead of adding them to the
 * resolution table (their "offset" field is an absolute address, not an
 * offset relative to the object's code base). */
#define OBJ_RAM_START_SYM "__arkcc_ram_start"
#define OBJ_RAM_END_SYM   "__arkcc_ram_end"
#define OBJ_SYM_TYPE_RAM  2
/* --reloc-text: the base this object's absolute addresses were computed
 * against.  Stored in the offset field like the two RAM descriptors above, so
 * an object built without the feature is byte-identical to a 0.7.x object. */
#define OBJ_TEXT_BASE_SYM "__arkcc_text_base"
#define OBJ_SYM_TYPE_TEXT 3
/* riscv32: an object set identity tag.  The ARM and RV relocations share one
 * table, but their type numbers mean different things (13/14 are RV auipc /
 * abs32; ARM's 4/5/10/11 are MOVW/MOVT and Thumb branches), so linking a
 * riscv32 object through the ARM path used to "succeed" by reading the RV
 * relocations as Thumb branches -- a corrupt image with exit code 0.  The
 * driver now demands the tag on every riscv32 object and rejects it on an ARM
 * link.  The offset field is unused (0). */
#define OBJ_ISA_RV32_SYM "__arkcc_isa_riscv32"
#define OBJ_SYM_TYPE_ISA 5
/* A global object (not a code label) that this object *defines*.  Its
 * offset field is an absolute address, like the RAM descriptors above, so
 * the code base is not added and it never enters the code-label table: the
 * same name may legitimately be a file-static object in another unit.  An
 * ARM object built before this existed carries type 0 on every symbol, so
 * old objects still link (they simply cannot satisfy a cross-object data
 * reference, which used to be silently folded to address 0). */
#define OBJ_SYM_TYPE_DATA 1

/* Write an ARKOBJ2 object file: "ARKOBJ2\n" + u32 code size + code body +
 * u32 symbol count + symbols + u32 reloc count + relocs (readers live in the
 * -link implementation below). Shared by the C front end (-c) and by direct
 * assembly input (.s/.S/.asm with -c), so that the two paths cannot drift.
 *
 * asm_len is the length of the assembly text in g_asm; bin_len is the length
 * of the assembled machine code in g_code. The "c" backend has no assembly
 * step and stores the text itself, so bin_len is unused there.
 * The caller must have run be->assemble() for arm/x86/riscv32 before calling
 * this: riscv32 grows a real assembler in 0.8.x, so its object body is machine
 * code at the image layout its own -link path expects.
 */
static int write_ark_obj(const ArkBackend *be, const ArkOptions *opts,
                         int asm_len, int bin_len,
                         const unsigned char *payload, int payload_len) {
    char outpath[512];
    const char *target;
#ifdef XHCC
    if (!opts->private_object) {
#if ARKCC_BACKEND_ARM
        extern int xhcc_arm_write_elf(const char *, unsigned char *, int);
#endif
        if (opts->output_path) target = opts->output_path;
        else {
            if (derive_output(opts->input_path, outpath, sizeof(outpath), ".o") != 0) return ARK_ERR_ARG;
            target = outpath;
        }
#if ARKCC_BACKEND_ARM
        if (ark_streq(be->name,"arm")) return xhcc_arm_write_elf(target,g_code,bin_len);
#endif
#if ARKCC_BACKEND_X86_64
        if (ark_streq(be->name,"x86")||ark_streq(be->name,"x86_64")) {extern int xhcc_x86_write_elf(const char*,unsigned char*,int);return xhcc_x86_write_elf(target,g_code,bin_len);}
#endif
#if ARKCC_BACKEND_RISCV32
        if (ark_streq(be->name,"riscv32")) {extern int xhcc_rv_write_elf(const char*,unsigned char*,int);return xhcc_rv_write_elf(target,g_code,bin_len);}
#endif
        diag_tool(DIAG_SEV_ERROR,target,"this target has no standard object output; use -S for C output",0,0,0,0,0,0);
        return ARK_ERR_CODEGEN;
    }
#endif
    static unsigned char obj_buf[ARK_OBJ_BUF_SIZE] ARK_BUFFER_SECTION;
    int ol = 0;
    int is_obj_backend = ark_streq(be->name, "arm") || ark_streq(be->name, "x86") ||
                         ark_streq(be->name, "x86_64") ||
                         ark_streq(be->name, "riscv32");
    int code_len = is_obj_backend ? bin_len : asm_len;
    int isa_extra = ark_streq(be->name, "riscv32") ? 1 : 0;
    /* SRAM window of this unit, only meaningful for the ARM backend. */
    unsigned ram_start = 0, ram_end = 0;
    int ram_extra = 0;

    if (opts->output_path) target = opts->output_path;
    else {
        if (derive_output(opts->input_path, outpath, sizeof(outpath), ".ark_obj") != 0)
            return ARK_ERR_ARG;
        target = outpath;
    }

    /* Write extended header "ARKOBJ2\n" (8 bytes) */
    {
        const char *hdr = "ARKOBJ2\n";
        int hk;
        for (hk = 0; hdr[hk]; hk++) obj_buf[ol++] = (unsigned char)hdr[hk];
    }

    /* Write code size (4 bytes, little-endian) */
    {
        int cs = code_len;
        obj_buf[ol++] = (unsigned char)(cs & 0xFF);
        obj_buf[ol++] = (unsigned char)((cs >> 8) & 0xFF);
        obj_buf[ol++] = (unsigned char)((cs >> 16) & 0xFF);
        obj_buf[ol++] = (unsigned char)((cs >> 24) & 0xFF);
    }

    /* Write code body */
    if (code_len + ol > (int)sizeof(obj_buf)) {
        diag_tool(DIAG_SEV_ERROR, target, "object output too large for buffer", 0,0,0,0,0,0);
        return ARK_ERR_IO;
    }
    {
        int k;
        const unsigned char *src = is_obj_backend ? g_code : (const unsigned char *)g_asm;
        for (k = 0; k < code_len; k++) obj_buf[ol++] = src[k];
    }

    /* Symbol/reloc getters: ARM and x86 backends both emit ARKOBJ2 tables. */
    int   (*p_sym_count)(void)       = 0;
    const char *(*p_sym_name)(int)   = 0;
    int   (*p_sym_offset)(int)       = 0;
    int   (*p_sym_type)(int)         = 0;
    int   (*p_sym_weak)(int)          = 0;
    int   (*p_reloc_count)(void)     = 0;
    const char *(*p_reloc_name)(int) = 0;
    int   (*p_reloc_offset)(int)     = 0;
    int   (*p_reloc_type)(int)       = 0;
    unsigned (*p_text_base)(void)    = 0;
    int   text_extra                 = 0;
    unsigned text_base               = 0;
    if (ark_streq(be->name, "arm")) {
#if ARKCC_BACKEND_ARM
        extern unsigned arm_get_text_base(void);
        extern int   arm_get_symbol_count(void);
        extern const char *arm_get_symbol_name(int idx);
        extern int   arm_get_symbol_offset(int idx);
        extern int   arm_get_symbol_type(int idx);
        extern int   arm_get_symbol_weak(int idx);
        extern int   arm_get_reloc_count(void);
        extern const char *arm_get_reloc_name(int idx);
        extern int   arm_get_reloc_offset(int idx);
        extern int   arm_get_reloc_type(int idx);
        p_sym_count   = arm_get_symbol_count;
        p_sym_name    = arm_get_symbol_name;
        p_sym_offset  = arm_get_symbol_offset;
        p_sym_type    = arm_get_symbol_type;
        p_sym_weak    = arm_get_symbol_weak;
        {
            extern unsigned arm_get_ram_start(void);
            extern unsigned arm_get_ram_end(void);
            ram_start = arm_get_ram_start();
            ram_end   = arm_get_ram_end();
            if (ram_end > ram_start) ram_extra = 2;
        }
        p_reloc_count = arm_get_reloc_count;
        p_reloc_name  = arm_get_reloc_name;
        p_reloc_offset= arm_get_reloc_offset;
        p_reloc_type  = arm_get_reloc_type;
        p_text_base   = arm_get_text_base;
#endif
    } else if (ark_streq(be->name, "x86") || ark_streq(be->name, "x86_64")) {
#if ARKCC_BACKEND_X86_64
        extern int   x86_get_symbol_count(void);
        extern const char *x86_get_symbol_name(int idx);
        extern int   x86_get_symbol_offset(int idx);
        extern int   x86_get_symbol_type(int idx);
        extern int   x86_get_symbol_weak(int idx);
        extern int   x86_get_reloc_count(void);
        extern const char *x86_get_reloc_name(int idx);
        extern int   x86_get_reloc_offset(int idx);
        extern int   x86_get_reloc_type(int idx);
        p_sym_count   = x86_get_symbol_count;
        p_sym_name    = x86_get_symbol_name;
        p_sym_offset  = x86_get_symbol_offset;
        p_sym_type    = x86_get_symbol_type;
        p_sym_weak    = x86_get_symbol_weak;
        p_reloc_count = x86_get_reloc_count;
        p_reloc_name  = x86_get_reloc_name;
        p_reloc_offset= x86_get_reloc_offset;
        p_reloc_type  = x86_get_reloc_type;
#endif
    }
#if ARKCC_BACKEND_RISCV32
    else if (ark_streq(be->name, "riscv32")) {
        /* This backend implements the getters in backend_riscv32.c rather than
         * declaring prototypes in backend.h -- they exist only for this one
         * caller, and only the object path asks for them. */
        extern int   rv_get_symbol_count(void);
        extern const char *rv_get_symbol_name(int idx);
        extern int   rv_get_symbol_offset(int idx);
        extern int   rv_get_symbol_type(int idx);
        extern int   rv_get_symbol_weak(int idx);
        extern int   rv_get_reloc_count(void);
        extern const char *rv_get_reloc_name(int idx);
        extern int   rv_get_reloc_offset(int idx);
        extern int   rv_get_reloc_type(int idx);
        p_sym_count   = rv_get_symbol_count;
        p_sym_name    = rv_get_symbol_name;
        p_sym_offset  = rv_get_symbol_offset;
        p_sym_type    = rv_get_symbol_type;
        p_sym_weak    = rv_get_symbol_weak;
        p_reloc_count = rv_get_reloc_count;
        p_reloc_name  = rv_get_reloc_name;
        p_reloc_offset= rv_get_reloc_offset;
        p_reloc_type  = rv_get_reloc_type;
    }
#endif /* ARKCC_BACKEND_RISCV32 */

    /* --reloc-text: one extra descriptor telling the linker which base every
     * absolute address in this object was computed against.  It has to be
     * decided here, after the backend vtable above is filled in -- asking for
     * p_text_base before it was assigned silently produced objects without the
     * descriptor, which the linker then refused (correctly, but far too late).
     * Emitted only when the feature is on, so an object built without it stays
     * byte-identical to 0.7.x. */
    if (g_config.enable_reloc_text && p_text_base) {
        text_base  = p_text_base();
        text_extra = 1;
    }

    /* Write symbol table for object backends (ARM/x86) */
    if (p_sym_count) {
        int sc = p_sym_count();
        int si;
        /* The RAM-footprint descriptor is appended after the real symbols so
         * that older readers that ignore trailing symbols still work. */
        int sc_total = sc + ram_extra + text_extra + isa_extra;
        /* symbol count (4 bytes LE) */
        obj_buf[ol++] = (unsigned char)(sc_total & 0xFF);
        obj_buf[ol++] = (unsigned char)((sc_total >> 8) & 0xFF);
        obj_buf[ol++] = (unsigned char)((sc_total >> 16) & 0xFF);
        obj_buf[ol++] = (unsigned char)((sc_total >> 24) & 0xFF);
        for (si = 0; si < sc; si++) {
            const char *sn = p_sym_name(si);
            int nl = ark_strlen(sn) + 1; /* include null terminator */
            int off = p_sym_offset(si);
            int tp = p_sym_type(si);
            int wk = p_sym_weak(si);
            /* name length (4 bytes LE) */
            obj_buf[ol++] = (unsigned char)(nl & 0xFF);
            obj_buf[ol++] = (unsigned char)((nl >> 8) & 0xFF);
            obj_buf[ol++] = (unsigned char)((nl >> 16) & 0xFF);
            obj_buf[ol++] = (unsigned char)((nl >> 24) & 0xFF);
            /* name bytes */
            {
                int k;
                for (k = 0; k < nl; k++) obj_buf[ol++] = (unsigned char)sn[k];
            }
            /* offset (4 bytes LE) */
            obj_buf[ol++] = (unsigned char)(off & 0xFF);
            obj_buf[ol++] = (unsigned char)((off >> 8) & 0xFF);
            obj_buf[ol++] = (unsigned char)((off >> 16) & 0xFF);
            obj_buf[ol++] = (unsigned char)((off >> 24) & 0xFF);
            /* type (1 byte) */
            obj_buf[ol++] = (unsigned char)tp;
            /* is_weak (1 byte): 1=weak symbol, 0=strong */
            obj_buf[ol++] = (unsigned char)wk;
        }
        if (ram_extra) {
            ol = obj_put_sym(obj_buf, ol, OBJ_RAM_START_SYM, ram_start,
                             OBJ_SYM_TYPE_RAM, 0);
            ol = obj_put_sym(obj_buf, ol, OBJ_RAM_END_SYM, ram_end,
                             OBJ_SYM_TYPE_RAM, 0);
        }
        if (text_extra) {
            ol = obj_put_sym(obj_buf, ol, OBJ_TEXT_BASE_SYM, (int)text_base,
                             OBJ_SYM_TYPE_TEXT, 0);
        }
        if (isa_extra) {
            ol = obj_put_sym(obj_buf, ol, OBJ_ISA_RV32_SYM, 0,
                             OBJ_SYM_TYPE_ISA, 0);
        }
    } else {
        /* Non-object backend: write 0 symbol count */
        obj_buf[ol++] = 0; obj_buf[ol++] = 0; obj_buf[ol++] = 0; obj_buf[ol++] = 0;
    }

    /* Bug-A2: Write relocation table for ARM backend.
     * Format: reloc_count (4 bytes LE) + for each reloc:
     *   name_len (4 bytes LE) + name (name_len bytes) + offset (4 bytes LE) + type (1 byte)
     * This goes AFTER the symbol table. Existing readers that stop
     * after the symbol table (like build_ark_test_fw.ps1) are unaffected. */
    if (p_reloc_count) {
        int rc = p_reloc_count();
        int ri;
        /* reloc count (4 bytes LE) */
        obj_buf[ol++] = (unsigned char)(rc & 0xFF);
        obj_buf[ol++] = (unsigned char)((rc >> 8) & 0xFF);
        obj_buf[ol++] = (unsigned char)((rc >> 16) & 0xFF);
        obj_buf[ol++] = (unsigned char)((rc >> 24) & 0xFF);
        for (ri = 0; ri < rc; ri++) {
            const char *rn = p_reloc_name(ri);
            int nl = ark_strlen(rn) + 1;
            int off = p_reloc_offset(ri);
            int tp = p_reloc_type(ri);
            /* name length (4 bytes LE) */
            obj_buf[ol++] = (unsigned char)(nl & 0xFF);
            obj_buf[ol++] = (unsigned char)((nl >> 8) & 0xFF);
            obj_buf[ol++] = (unsigned char)((nl >> 16) & 0xFF);
            obj_buf[ol++] = (unsigned char)((nl >> 24) & 0xFF);
            /* name bytes */
            {
                int k;
                for (k = 0; k < nl; k++) obj_buf[ol++] = (unsigned char)rn[k];
            }
            /* offset (4 bytes LE) */
            obj_buf[ol++] = (unsigned char)(off & 0xFF);
            obj_buf[ol++] = (unsigned char)((off >> 8) & 0xFF);
            obj_buf[ol++] = (unsigned char)((off >> 16) & 0xFF);
            obj_buf[ol++] = (unsigned char)((off >> 24) & 0xFF);
            /* type (1 byte) */
            obj_buf[ol++] = (unsigned char)tp;
        }
    }

    /* --obj-ir: the unit's serialised IR, appended after the relocation table.
     * Everything above is exactly the 0.8.6 layout, so a reader that stops at
     * the end of the relocation table (every link tool before this one) sees
     * the object it always saw.  See include/irser.h for the payload format. */
    if (payload && payload_len > 0) {
        if (ol + payload_len > (int)sizeof(obj_buf)) {
            diag_tool(DIAG_SEV_ERROR, target,
                      "the IR payload does not fit the object buffer "
                      "(raise ARK_OBJ_BUF_SIZE and rebuild arkcc)", 0,0,0,0,0,0);
            return ARK_ERR_IO;
        }
        {
            int k;
            for (k = 0; k < payload_len; k++) obj_buf[ol++] = payload[k];
        }
    }

    if (fs_write_file(target, obj_buf, ol) != ol)
        return ARK_ERR_IO;
    {
        if (opts->verbose) ark_log("[arkcc] wrote object '%s' (%d bytes code, %d syms, %d relocs)\n",
            target, code_len,
            p_sym_count   ? p_sym_count()   : 0,
            p_reloc_count ? p_reloc_count() : 0);
    }
    return ARK_OK;

}
#if ARKCC_FEATURE_BUILD_TIME
/* 把"自 1970-01-01 起的秒数"换算成 C99 要求的两个字符串。
 *
 * 为什么自己算而不是调 gmtime：板端没有 libc，也不想让可复现构建依赖时区数据库。
 * 算法是 Howard Hinnant 的 days_from_civil 逆变换（公历、无闰年例外），
 * 只用整数算术，任何平台结果一致 —— 这正是可复现构建要的性质。
 * 注意 __DATE__ 的格式是 "Mmm dd yyyy"，日不足两位时用空格补（C99 6.10.8.1），
 * 所以 "Nov  6 2026" 里有两个空格。 */
#if ARKCC_FEATURE_PARTIAL_LINK && (!defined(XHCC) || XH_WITH_LINKER)
/* Append one little-endian 32-bit field to an object buffer, returning the
 * new length.  The object writer above inlines the same four stores; this one
 * is used by the -r emitter below, which builds a variable-length table. */
static int obj_put_u32(unsigned char *b, int ol, unsigned v) {
    b[ol++] = (unsigned char)(v & 0xFF);
    b[ol++] = (unsigned char)((v >> 8) & 0xFF);
    b[ol++] = (unsigned char)((v >> 16) & 0xFF);
    b[ol++] = (unsigned char)((v >> 24) & 0xFF);
    return ol;
}

/* === -r: partial link -- merge objects into one object ===
 *
 * -link concatenates code and writes an image: symbols are resolved,
 * relocations are patched and the table is thrown away.  -r stops one step
 * earlier and produces a NEW ARKOBJ2 object -- code concatenated, symbols
 * merged with the same strong/weak policy, every relocation re-emitted with
 * its offset shifted by the object base.  The result still names its external
 * references, so `-link merged.o more.o` or a second `-r` can finish the job.
 *
 * Three things it deliberately refuses rather than guessing.  Each one would
 * otherwise produce a file that looks right and is not:
 *
 *   - an input carrying an IR payload (--obj-ir).  The payload is the unit's
 *     pre-pipeline IR, and the merged object is machine code: there is no way
 *     to express "these two IRs" in it.  Concatenating payloads would invent a
 *     third format, and dropping them would silently destroy the ability to
 *     recompile later -- the worst outcome, because the loss only shows up
 *     much later.  The message names -link --lto instead;
 *   - more than one input that places .data/.bss.  Their absolute addresses
 *     are baked into their code, so two objects keep the same addresses; the
 *     image linker refuses exactly that (SRAM overlap) unless --reloc-data is
 *     on, and merging them into one object here would hide it from the later
 *     link;
 *   - a mix of riscv32 and other objects.  The ARM and riscv32 relocation
 *     numbers share one table and mean different things (see
 *     OBJ_ISA_RV32_SYM).
 *
 * Returns ARK_OK only after the object has been written. */
static int ld_partial_link(const ArkOptions *opts, char *read_buf,
                          unsigned char *code_buf, int buf_size) {
    const char *out_path = opts->output_path;
    unsigned char *up = (unsigned char *)read_buf;
    unsigned char *ob;
    int out_len = 0;
    int li;
    int isa_rv32 = 0;      /* pad following objects to 16 bytes (riscv32) */
    int rv_tagged = 0;     /* how many inputs carried the riscv32 tag */
    int ram_objs = 0;      /* inputs that place .data/.bss */
    unsigned ram_start = 0, ram_end = 0;
    unsigned text_base = 0;
    int have_text_base = 0;
    int text_conflict = 0;
    int err0 = diag_errors();

    if (!out_path || !out_path[0]) {
        diag_tool(DIAG_SEV_ERROR, "<link>",
                  "-r needs -o <object>: the merged object is not an image, so "
                  "it has no default name", 0,0,0,0,0,0);
        return ARK_ERR_ARG;
    }
    g_ld_image = out_path;
    diag_set_main_file(out_path);

    g_ld_sym_count = 0;
    g_ld_reloc_count = 0;
    g_ld_dsym_count = 0;
    ld_table_overflow = 0;

    for (li = 0; li < opts->link_input_count; li++) {
        int n = fs_read_file(opts->link_inputs[li], read_buf, buf_size);
        int pos = 8;
        int base, code_sz, sym_cnt, si, reloc_cnt, ri, fsz;
        int obj_rv_tag = 0;
        int obj_ram_start_have = 0, obj_ram_end_have = 0;
        unsigned obj_ram_start = 0, obj_ram_end = 0;
        char tb1[12], tb2[12];

        if (n < 0) {
            diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                      "cannot read partial-link input: %s", fs_last_error(),
                      0,0,0,0,0);
            return ARK_ERR_IO;
        }
        fsz = fs_file_size(opts->link_inputs[li]);
        if (fsz < 0 || fsz > n) {
            char b1[12], b2[12];
            diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                      "object file is %s bytes but only %s could be read; raise "
                      "ARK_LINK_BUF_SIZE and relink",
                      diag_num(b1, fsz), diag_num(b2, n), 0,0,0,0);
            return ARK_ERR_IO;
        }
        if (n < 12 || up[0] != 'A' || up[1] != 'R' || up[2] != 'K' ||
            up[3] != 'O' || up[4] != 'B' || up[5] != 'J' ||
            up[6] != '2' || up[7] != '\n') {
            diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                      "-r merges ARKOBJ2 objects, and this input is not one",
                      0,0,0,0,0,0);
            return ARK_ERR_LINK;
        }
        /* Same placement rule as the image linker: a riscv32 object is
         * PC-relative and may be placed anywhere, but keeping 16-byte
         * alignment preserves the section alignment the assembler assumed.
         * ARM objects stay back-to-back. */
        if (isa_rv32) {
            while ((out_len & 15) && out_len < buf_size) code_buf[out_len++] = 0;
        }
        base = out_len;
        if (pos + 4 > n) { goto truncated; }
        code_sz = rd_le32(up + pos); pos += 4;
        if (code_sz < 0 || out_len + code_sz > buf_size ||
            pos + code_sz > n) {
            char b1[12], b2[12], b3[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "partial-link output too large or the object is truncated: "
                      "%s bytes placed + %s from the object, %s-byte buffer",
                      diag_num(b1, out_len), diag_num(b2, code_sz),
                      diag_num(b3, buf_size), 0,0,0);
            return ARK_ERR_IO;
        }
        { int k; for (k = 0; k < code_sz; k++) code_buf[out_len++] = up[pos + k]; }
        pos += code_sz;
        if (opts->verbose)
            ark_log("[r] object %d: base 0x%X, %d bytes\n", li, base, code_sz);

        if (pos + 4 > n) { goto truncated; }
        sym_cnt = rd_le32(up + pos); pos += 4;
        for (si = 0; si < sym_cnt; si++) {
            char nm[128];
            int nl, sym_off, sym_weak, sym_type, k;
            if (pos + 4 > n) { goto truncated; }
            nl = rd_le32(up + pos); pos += 4;
            if (nl <= 0 || pos + nl + 6 > n) { goto truncated; }
            for (k = 0; k < nl && k < (int)sizeof(nm) - 1; k++)
                nm[k] = (char)up[pos + k];
            nm[k] = 0;
            pos += nl;
            sym_off = rd_le32(up + pos); pos += 4;
            sym_type = up[pos]; pos += 1;
            sym_weak = up[pos]; pos += 1;
            switch (sym_type) {
            case OBJ_SYM_TYPE_DATA:
                /* A global object, absolute address.  Preserved as-is: -r does
                 * not move data, and two objects cannot both own RAM (checked
                 * after the loop).  A genuine double definition is caught here
                 * rather than in ld_add_dsym, because that one reports the
                 * error and keeps going, and an object written after an error
                 * is exactly what this refuses to do. */
                {
                    int di = ld_find_dsym(nm);
                    if (di >= 0 && !g_ld_dsyms[di].is_weak && !sym_weak &&
                        g_ld_dsyms[di].addr != (unsigned)sym_off) {
                        char b1[12], b2[12];
                        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                  "global variable %sq is defined twice with "
                                  "different addresses (%s and %s); no object "
                                  "was written",
                                  nm, ld_hex(b1, g_ld_dsyms[di].addr),
                                  ld_hex(b2, (unsigned)sym_off), 0,0,0);
                        return ARK_ERR_LINK;
                    }
                    ld_add_dsym(nm, (unsigned)sym_off, li, sym_weak);
                }
                break;
            case OBJ_SYM_TYPE_TEXT:
                /* --reloc-text: the base every absolute address in that object
                 * was computed against.  One merged object can carry one base,
                 * so inputs built against different bases are refused below. */
                if (!have_text_base) {
                    text_base = (unsigned)sym_off;
                    have_text_base = 1;
                } else if (text_base != (unsigned)sym_off) {
                    text_conflict = 1;
                }
                break;
            case OBJ_SYM_TYPE_ISA:
                if (ark_streq(nm, OBJ_ISA_RV32_SYM)) obj_rv_tag = 1;
                break;
            case OBJ_SYM_TYPE_RAM:
                /* RAM footprint descriptors: absolute addresses, not labels. */
                if (ark_streq(nm, OBJ_RAM_START_SYM)) {
                    obj_ram_start = (unsigned)sym_off;
                    obj_ram_start_have = 1;
                } else if (ark_streq(nm, OBJ_RAM_END_SYM)) {
                    obj_ram_end = (unsigned)sym_off;
                    obj_ram_end_have = 1;
                }
                break;
            default:
                if (sym_type != 0) {
                    char b1[12];
                    diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                              "symbol '%s' has type %s, which -r does not know; "
                              "no object was written",
                              nm, diag_num(b1, sym_type), 0,0,0,0);
                    return ARK_ERR_LINK;
                }
                ld_add_sym(nm, base + sym_off, sym_weak);
                break;
            }
        }
        if (obj_rv_tag) { rv_tagged++; isa_rv32 = 1; }
        if (obj_ram_start_have && obj_ram_end_have &&
            obj_ram_end > obj_ram_start) {
            ram_objs++;
            if (ram_objs == 1) { ram_start = obj_ram_start; ram_end = obj_ram_end; }
        }

        if (pos + 4 > n) { goto truncated; }
        reloc_cnt = rd_le32(up + pos); pos += 4;
        for (ri = 0; ri < reloc_cnt; ri++) {
            char rn[128];
            int nl, roff, rtype, k;
            if (pos + 4 > n) { goto truncated; }
            nl = rd_le32(up + pos); pos += 4;
            if (nl <= 0 || pos + nl + 5 > n) { goto truncated; }
            for (k = 0; k < nl && k < (int)sizeof(rn) - 1; k++)
                rn[k] = (char)up[pos + k];
            rn[k] = 0;
            pos += nl;
            roff = rd_le32(up + pos); pos += 4;
            rtype = up[pos]; pos += 1;
            if (rtype == X86_RELOC_SELF_BASE) {
                /* The site already holds the object's own offset for a label it
                 * defines; only the base is missing, and it is known right here.
                 * Exactly what -link does, so the merged object carries the same
                 * bytes the image linker would have produced. */
                int site = base + roff;
                if (site < 0 || site + 4 > out_len) {
                    char b1[12], b2[12];
                    diag_tool(DIAG_SEV_ERROR, g_ld_image,
                              "self-base relocation offset %s is outside the "
                              "%s-byte merged code; the object and its relocation "
                              "table disagree, so no object was written",
                              diag_num(b1, site), diag_num(b2, out_len),
                              0,0,0,0);
                    return ARK_ERR_LINK;
                }
                ld_write_word(code_buf, site,
                              (unsigned)rd_le32(code_buf + site) + (unsigned)base);
                continue;
            }
            ld_add_reloc(rn, base + roff, rtype, li);
        }

        /* Anything after the relocation table is either the --obj-ir payload
         * or damage; both are refused by name instead of being copied into the
         * merged object as if they meant something. */
        if (pos < n) {
            if (n - pos >= 8 && up[pos] == 'A' && up[pos+1] == 'R' &&
                up[pos+2] == 'K' && up[pos+3] == 'I' && up[pos+4] == 'R' &&
                up[pos+5] == '1' && up[pos+6] == '\n') {
                diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                          "-r merges machine code and cannot carry the IR payload "
                          "this object holds; use -link --lto to recompile the "
                          "units, or rebuild the object without --obj-ir",
                          0,0,0,0,0,0);
            } else {
                char b1[12];
                diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                          "object has %s trailing byte(s) after its relocation "
                          "table that are not an IR payload; the object is "
                          "damaged, so no object was written",
                          diag_num(b1, n - pos), 0,0,0,0,0);
            }
            return ARK_ERR_LINK;
        }
        continue;

    truncated:
        diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                  "object ends in the middle of its symbol or relocation table "
                  "(read %s of %s bytes); no object was written",
                  diag_num(tb1, pos), diag_num(tb2, n), 0,0,0,0);
        return ARK_ERR_LINK;
    }

    {
        char b1[12], b2[12];
        if (rv_tagged != 0 && rv_tagged != opts->link_input_count) {
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "%s of %s objects carry the %s descriptor: -r does not "
                      "merge riscv32 and non-riscv32 objects (their relocation "
                      "numbers mean different things), so no object was written",
                      diag_num(b1, rv_tagged),
                      diag_num(b2, opts->link_input_count),
                      OBJ_ISA_RV32_SYM, 0,0,0);
            return ARK_ERR_LINK;
        }
        if (ram_objs > 1) {
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "%s input objects place .data/.bss and -r does not relocate "
                      "data: their globals would keep the same absolute addresses "
                      "and the later -link could no longer tell them apart. Merge "
                      "the translation units, or keep one RAM-owning object per "
                      "partial link",
                      diag_num(b1, ram_objs), 0,0,0,0,0);
            return ARK_ERR_LINK;
        }
        if (text_conflict) {
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "--reloc-text: the inputs were compiled against different "
                      "text bases (one was %s); a merged object carries one base, "
                      "so no object was written",
                      ld_hex(b1, text_base), 0,0,0,0,0);
            return ARK_ERR_LINK;
        }
        if (ld_table_overflow > 0) {
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "%s symbol/relocation entries did not fit (limit %s); no "
                      "object was written - raise ARK_LINK_MAX_SYMS / "
                      "ARK_LINK_MAX_RELOCS and relink",
                      diag_num(b1, ld_table_overflow),
                      diag_num(b2, ARK_LINK_MAX_SYMS), 0,0,0,0);
            return ARK_ERR_LINK;
        }
    }
    /* Anything the merge itself reported (a duplicate .data/.bss symbol, the
     * linker's own warnings turned errors) must not leave a written object
     * behind: the object is the deliverable, so "error plus output" is worse
     * than either alone. */
    if (diag_errors() != err0) return ARK_ERR_LINK;

    /* Emit the merged object.  read_buf is free again -- every input has been
     * parsed -- so it is the staging buffer: a third image-sized allocation
     * would not fit the arena (ARK_POOL_SIZE is sized for two). */
    ob = up;
    {
        int sym_total;
        int total = 8 + 4 + out_len + 4 + 4;
        int k, ol = 0;
        for (k = 0; k < g_ld_sym_count; k++)
            total += ark_strlen(g_ld_syms[k].name) + 11;
        for (k = 0; k < g_ld_dsym_count; k++)
            total += ark_strlen(g_ld_dsyms[k].name) + 11;
        if (ram_objs == 1)
            total += 2 * (ark_strlen(OBJ_RAM_START_SYM) + 11);
        if (have_text_base) total += ark_strlen(OBJ_TEXT_BASE_SYM) + 11;
        if (isa_rv32) total += ark_strlen(OBJ_ISA_RV32_SYM) + 11;
        for (k = 0; k < g_ld_reloc_count; k++)
            total += ark_strlen(g_ld_relocs[k].name) + 9;
        if (total > buf_size) {
            char b1[12], b2[12];
            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                      "the merged object would be %s bytes and the buffer holds "
                      "%s; raise ARK_LINK_BUF_SIZE and relink",
                      diag_num(b1, total), diag_num(b2, buf_size), 0,0,0,0);
            return ARK_ERR_IO;
        }

        {
            const char *hdr = "ARKOBJ2\n";
            for (k = 0; hdr[k]; k++) ob[ol++] = (unsigned char)hdr[k];
        }
        ol = obj_put_u32(ob, ol, (unsigned)out_len);
        for (k = 0; k < out_len; k++) ob[ol++] = code_buf[k];

        sym_total = g_ld_sym_count + g_ld_dsym_count;
        if (ram_objs == 1) sym_total += 2;
        if (have_text_base) sym_total += 1;
        if (isa_rv32) sym_total += 1;
        ol = obj_put_u32(ob, ol, (unsigned)sym_total);
        for (k = 0; k < g_ld_sym_count; k++)
            ol = obj_put_sym(ob, ol, g_ld_syms[k].name,
                             (unsigned)g_ld_syms[k].offset, 0,
                             g_ld_syms[k].is_weak);
        for (k = 0; k < g_ld_dsym_count; k++)
            ol = obj_put_sym(ob, ol, g_ld_dsyms[k].name, g_ld_dsyms[k].addr,
                             OBJ_SYM_TYPE_DATA, g_ld_dsyms[k].is_weak);
        if (ram_objs == 1) {
            ol = obj_put_sym(ob, ol, OBJ_RAM_START_SYM, ram_start,
                             OBJ_SYM_TYPE_RAM, 0);
            ol = obj_put_sym(ob, ol, OBJ_RAM_END_SYM, ram_end,
                             OBJ_SYM_TYPE_RAM, 0);
        }
        if (have_text_base)
            ol = obj_put_sym(ob, ol, OBJ_TEXT_BASE_SYM, (int)text_base,
                             OBJ_SYM_TYPE_TEXT, 0);
        if (isa_rv32)
            ol = obj_put_sym(ob, ol, OBJ_ISA_RV32_SYM, 0,
                             OBJ_SYM_TYPE_ISA, 0);

        ol = obj_put_u32(ob, ol, (unsigned)g_ld_reloc_count);
        for (k = 0; k < g_ld_reloc_count; k++) {
            const char *rn = g_ld_relocs[k].name;
            int nl = ark_strlen(rn) + 1;
            int j;
            ol = obj_put_u32(ob, ol, (unsigned)nl);
            for (j = 0; j < nl; j++) ob[ol++] = (unsigned char)rn[j];
            ol = obj_put_u32(ob, ol, (unsigned)g_ld_relocs[k].offset);
            ob[ol++] = (unsigned char)g_ld_relocs[k].type;
        }

        if (fs_write_file(out_path, ob, ol) != ol) {
            diag_tool(DIAG_SEV_ERROR, out_path,
                      "cannot write partial-link output object", 0,0,0,0,0,0);
            return ARK_ERR_IO;
        }
        if (opts->verbose)
            ark_log("[arkcc] -r merged %d objects -> %s (%d bytes code, %d syms, "
                    "%d relocs)\n",
                    opts->link_input_count, out_path, out_len,
                    g_ld_sym_count, g_ld_reloc_count);
    }
    return ARK_OK;
}
#endif /* ARKCC_FEATURE_PARTIAL_LINK */
static void format_epoch_utc(long long epoch, char *date_out, char *time_out) {
    static const char *mon[12] = { "Jan","Feb","Mar","Apr","May","Jun",
                                   "Jul","Aug","Sep","Oct","Nov","Dec" };
    long long days = epoch / 86400;
    long long secs = epoch % 86400;
    long long z, era, doe, yoe, y, doy, mp, d, m;
    int hh = (int)(secs / 3600);
    int mm = (int)((secs % 3600) / 60);
    int ss = (int)(secs % 60);

    /* days_from_civil 的逆：把"自 1970-01-01 的天数"还原成年月日 */
    z   = days + 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y   = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp  = (5 * doy + 2) / 153;
    d   = doy - (153 * mp + 2) / 5 + 1;
    m   = mp + (mp < 10 ? 3 : -9);
    y  += (m <= 2);

    /* date_out: "Mmm dd yyyy"（11 字符 + NUL） */
    {
        int i;
        const char *mn = mon[(int)m - 1];
        date_out[0] = mn[0]; date_out[1] = mn[1]; date_out[2] = mn[2];
        date_out[3] = ' ';
        date_out[4] = (char)('0' + (int)(d / 10));
        date_out[5] = (char)('0' + (int)(d % 10));
        date_out[6] = ' ';
        date_out[7] = (char)('0' + (int)((y / 1000) % 10));
        date_out[8] = (char)('0' + (int)((y / 100) % 10));
        date_out[9] = (char)('0' + (int)((y / 10) % 10));
        date_out[10] = (char)('0' + (int)(y % 10));
        date_out[11] = 0;
        /* C99：日若为个位，用空格代替前导 0 */
        if (d < 10) date_out[4] = ' ';
        (void)i;
    }
    time_out[0] = (char)('0' + hh / 10);
    time_out[1] = (char)('0' + hh % 10);
    time_out[2] = ':';
    time_out[3] = (char)('0' + mm / 10);
    time_out[4] = (char)('0' + mm % 10);
    time_out[5] = ':';
    time_out[6] = (char)('0' + ss / 10);
    time_out[7] = (char)('0' + ss % 10);
    time_out[8] = 0;
}
#endif

/* ------------------------------------------------------------------ */
/* Front end of one translation unit                                   */
/* ------------------------------------------------------------------ */

/* Preprocess -> lex -> parse -> sema -> AST lint stage -> irgen -> the IR pass
 * pipeline, for ONE translation unit.
 *
 * This used to be the middle of ark_compile().  It was lifted out unchanged so
 * that --ipo (src/ipo.c) can drive it once per input file: whole-program
 * compilation must run the identical front end for every unit, and a second
 * copy of this setup would drift -- the variadic/va-region macros below are
 * exactly the kind of thing a copy silently loses, and a wrong va walk is a
 * wrong answer, not a compile error.
 *
 * `shared` non-NULL means "append this unit's IR into that program instead of
 * a fresh one" (whole-program mode).  On success *out_ir receives the program
 * (NULL for -E, which has already written its output) and *out_be the selected
 * backend.  Every other return value is the failure the front end already
 * diagnosed.
 *
 * The caller owns the memory pool: ark_compile() and ark_ipo_compile() each
 * call mem_pool_reset() once before the first unit, and never between units
 * when the IR is shared. */
#ifdef XHCC
/* The wrapper owns scratch storage across every frontend early return. */
typedef struct {
    FsSpool spool;
    XhSourceReader reader;
    unsigned char window[XH_SOURCE_WINDOW_DEFAULT];
    int (*consume)(void *context, const AstNode *ast);
    void *consumer_context;
} XhFrontendStream;

static int frontend_spool_sink(void *context, const char *data, int count) {
    if (count < 0) return -1;
    return fs_spool_append((FsSpool *)context, (const unsigned char *)data, (uint32_t)count);
}

static int ark_frontend_unit_impl(const ArkOptions *opts, IrProgram *shared,
                      IrProgram **out_ir, const ArkBackend **out_be, XhFrontendStream *stream)
#else
int ark_frontend_unit(const ArkOptions *opts, IrProgram *shared,
                      IrProgram **out_ir, const ArkBackend **out_be)
#endif
{
    int src_len;
    Lexer lex;
    AstNode *ast;
    int sema_errs;
    IrProgram *ir = 0;
    const ArkBackend *be = 0;
#ifndef XHCC
    char *preprocessed;
#endif
    int i;

    if (out_ir) *out_ir = 0;
    if (out_be) *out_be = 0;

    memory_phase_begin(opts, "preprocess");
    diag_begin_tu(opts->input_path);
    preproc_reset();
#ifdef XHCC
    preproc_set_compiler_mode(opts->emulate_gcc,opts->language_c11,opts->hosted_mode,opts->undef_predefines);
    g_irgen_no_builtin=opts->no_builtin;
    g_irgen_record_sysv_abi=opts->record_sysv_abi||opts->use_sysv_abi_plan;
    g_irgen_use_sysv_abi_plan=opts->use_sysv_abi_plan;
#if ARKCC_BACKEND_X86_64
    g_xhcc_use_sysv_abi_plan=opts->use_sysv_abi_plan;
#endif
#endif
    preproc_set_main_file(opts->input_path);
    /* g_ir_cur_line is set by irgen from each AST node and read by ir_emit.
     * Nothing used to clear it, so a unit compiled after another one inherited
     * the previous unit's last line: --ipo let unit 2's prologue STORE carry
     * unit 1's line number, and `cc --pack` (several compiles in one process)
     * had the same leak.  Clearing it here is what makes `-c --obj-ir` +
     * `-link --lto` reproduce `--ipo` byte for byte, and it is right on its
     * own terms: a translation unit starts with no line. */
    g_ir_cur_line = 0;

#if ARKCC_FEATURE_BUILD_TIME
    /* __DATE__/__TIME__ 的三个来源，优先级从高到低：
     *   1. --source-date-epoch（可复现构建的标准做法）
     *   2. --build-date / --build-time（手工钉死）
     *   3. 平台层（宿主用 localtime，板端可能没有 RTC 于是固定）
     * 前两种都要经过格式校验：长度不对会让后面的代码读越界。 */
    if (opts->build_epoch > 0) {
        char bd[12], bt[9];
        format_epoch_utc(opts->build_epoch, bd, bt);
        if (!preproc_set_build_time(bd, bt)) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "--source-date-epoch produced an unusable timestamp", 0,0,0,0,0,0);
        }
    } else if (opts->build_date || opts->build_time) {
        if (!preproc_set_build_time(opts->build_date, opts->build_time)) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "--build-date expects \"Mmm dd yyyy\" and --build-time expects \"hh:mm:ss\"",
                      0,0,0,0,0,0);
        }
    }
#endif

    /* C99 6.10.2: #include "..." searches the directory of the source file
     * containing the #include directive. We add the main source file's
     * directory as the highest-priority search path so that paths like
     * #include "Drivers/.../foo.c" (relative to the .c file) resolve
     * correctly, matching gcc/armcc5 behavior. This is essential for
     * --uvprojx builds where the main .c includes HAL .c sources by
     * project-relative paths. Added FIRST so it has highest search priority. */
#ifndef XHCC
    {
#else
    if(opts->private_object) {
#endif
        const char *src = opts->input_path;
        int slen = ark_strlen(src);
        int di;
        char srcdir[512];
        for (di = slen - 1; di >= 0; di--) {
            if (src[di] == '/' || src[di] == '\\') break;
        }
        if (di > 0 && di < (int)sizeof(srcdir) - 1) {
            int j;
            for (j = 0; j <= di; j++) srcdir[j] = src[j];
            srcdir[di + 1] = 0;
            preproc_add_include_dir(srcdir);
        }
    }

    /* User-specified -I dirs (added after source dir for lower priority) */
    for (i = 0; i < opts->include_dir_count; i++) {
        preproc_add_include_dir(opts->include_dirs[i]);
    }
#ifdef XHCC
    for(i=0;i<opts->quote_include_dir_count;i++)preproc_add_quote_include_dir(opts->quote_include_dirs[i]);
    for(i=0;i<opts->system_include_dir_count;i++)preproc_add_system_include_dir(opts->system_include_dirs[i]);
#endif
#ifndef XHCC
    preproc_add_include_dir("stdlib/include");
#else
    if(opts->private_object && !opts->no_stdinc)preproc_add_include_dir("stdlib/include");
#endif

    /* --cpu/-mcpu: override default (M7) predefined macros and FPU/DSP switches based on target CPU.
     * Must be called before preproc_process so later preprocessing sees the correct
     * __TARGET_ARCH_* / __TARGET_FEATURE_DSP / __TARGET_FPU_VFP macros. */
    /* 复位为「保守值」（double<->float 走软件 __aeabi_*）。必须在下面的 -cpu 块
     * **之前**：板端同一个进程里会反复调 ark_compile()，上一次带 -cpu cortex-m7
     * 留下的 g_arm_fpu_dp=1 不能泄漏到这一次没有 -cpu 的编译里。
     * 历史缺陷：这一行原来写在下游（预处理/读源之后），把 -cpu 刚算出来的值又
     * 清回了 0 —— `-cpu cortex-m7` 看着被接受，实际仍发 BL __aeabi_f2d，
     * 在没有符号解析运行库的小程序侧就是 unresolved symbol。 */
    g_arm_fpu_dp = 0;
#if defined(XHCC) && ARKCC_BACKEND_ARM
    arm_set_target_features(0,0);
#endif
    if (opts->cpu &&
#ifdef XHCC
        !opts->program_engine &&
#endif
        (!opts->target || ark_streq(opts->target,"arm"))) {
        const CpuInfo *cpu = cpu_lookup(opts->cpu);
        if (!cpu) {
            diag_tool(DIAG_SEV_ERROR, "arkcc",
                      "unknown CPU %sq (supported: Cortex-M0/M0+/M1/M3/M4/M7/M23/M33)",
                      opts->cpu, 0,0,0,0,0);
            return ARK_ERR_ARG;
        }
        cpu_apply_predefines(cpu);
#if defined(XHCC) && ARKCC_BACKEND_ARM
        arm_set_target_features(cpu,!opts->private_object);
#endif
        /* Which FPU the ARM backend may use for double <-> float conversion:
         * only the DP variants (Cortex-M7 DP) can encode VCVT.F64.*. */
        g_arm_fpu_dp = cpu->has_fpu_dp ? 1 : 0;
#ifdef XHCC
        if(g_config.fpu_type && ark_streq(g_config.fpu_type,"fpv5-sp-d16"))g_arm_fpu_dp=0;
#endif
        /* CPUs without FPU support automatically disable hardware FPU codegen */
        if (!cpu->has_fpu) g_config.enable_fpu_hw = 0;
        if (opts->verbose) {
            ark_log("[arkcc] cpu=%s arch_m=%d dsp=%d fpu=%d\n",
                    cpu->name, cpu->arch_m, cpu->has_dsp, cpu->has_fpu);
        }
    }

#ifdef XHCC
    /* Apply user actions only after CPU, standard and package predefinitions.
     * opts owns these arrays through the synchronous frontend invocation. */
    preproc_set_command_macros(opts->macro_actions, opts->macro_action_count,
                               opts->pre_defines, opts->pre_define_count);
#else
    /* -DNAME[=VALUE]: register command-line macro defines before preprocessing.
     * Each entry is parsed: optional '=VALUE' suffix becomes the macro body;
     * without '=', the macro body is "1". */
    for (i = 0; i <
#ifdef XHCC
         (opts->macro_action_count ? opts->macro_action_count : opts->pre_define_count)
#else
         opts->pre_define_count
#endif
         ; i++) {
        const char *e = opts->pre_defines[i];
#ifdef XHCC
        if (opts->macro_action_count) {
            e = opts->macro_actions[i];
            if (e[0] == '-' && e[1] == 'U') { preproc_undef(e + 2); continue; }
            if (e[0] == '-' && e[1] == 'D') e += 2;
        }
#endif
        const char *eq = 0;
        int j;
        for (j = 0; e[j]; j++) { if (e[j] == '=') { eq = e + j; break; } }
        if (eq) {
            /* NAME=VALUE: copy NAME to a temp buffer (not pooled; lives through preproc) */
            static char name_buf[256];
            int nl = (int)(eq - e);
            int k;
            if (nl >= (int)sizeof(name_buf)) nl = (int)sizeof(name_buf) - 1;
            for (k = 0; k < nl; k++) name_buf[k] = e[k];
            name_buf[nl] = 0;
            preproc_define(name_buf, eq + 1);
        } else {
            preproc_define(e, "1");
        }
    }
#endif

    /* Variadic functions: which va-region convention the target uses.
     * <stdarg.h> has two ways to walk an argument list and they are not
     * interchangeable:
     *   * the C and x86_64 backends keep ONE 8-byte slot per argument
     *     (ordinal-indexed: irgen asks for frame+8000+8k);
     *   * the ARM and RV32I backends keep one 4-byte word per AAPCS slot,
     *     which is the caller's real layout, so a 64-bit argument is just
     *     two adjacent words (irgen's 8-byte stride is remapped there).
     * The header cannot see which backend is compiling it, so the driver
     * says so here and stdarg.h picks one walk.  Deliberately left
     * undefined for the 8-byte-slot targets: their preprocessed text stays
     * byte-identical, which is what the C-side tests compare against. */
#ifdef XHCC
    if (!opts->program_engine)
#endif
    {
        const ArkBackend *vbe = opts->target ? ark_backend_find(opts->target)
                                             : ark_backend_default();
        if (vbe && vbe->name &&
            (ark_streq(vbe->name, "arm") || ark_streq(vbe->name, "riscv32") ||
             ark_streq(vbe->name, "x86"))) {
            /* i386 cdecl belongs here too, and used to be left out: its
             * va region is the caller's own stack argument block (the backend
             * answers _ark_va_ptr with ebp+8+4*param_count), i.e. one 4-byte
             * word per argument with no holes, while <stdarg.h>'s default
             * branch advanced the cursor by 8 bytes -- so `sum(3,10,20,30)`
             * read 10, 30 and then past the end and returned 40 instead of 60,
             * with no diagnostic.  Packed word slots (below) are exactly that
             * layout. */
            preproc_define("__ARK_VA_WORD_SLOTS", "1");
            /* ...and irgen must not reserve the C backend's 8 KB slot area:
             * these backends build the region out of the caller's own words
             * (the registers/stack block, or the cdecl stack block), so
             * reserving it would only cost stack (8 KB against a 4 KB
             * mini-app task stack on the board). */
            g_ir_va_slot_region = 0;
            /* ARM Thumb-2 and RV32I can both put a >8-byte composite through
             * `...`: their va region is the caller's own argument words (the
             * four spilled registers plus the caller's stack block on ARM, the
             * eight spilled registers plus the caller's stack block on RV32I),
             * so the payload is just a few more words.  RV32I used to be
             * excluded on the claim that it has "no stack arguments" -- it
             * does: every word past a0-a7 is one, and <stdarg.h> already walks
             * those words packed.  The C/x86_64 backends keep the 8-byte slot
             * image, where irgen's inline words would be misread, so they
             * still fail the build with a diagnostic. */
            g_ir_vararg_words =
                (ark_streq(vbe->name, "arm") || ark_streq(vbe->name, "riscv32"))
                    ? 1 : 0;
        }
        /* ...and whether those word slots carry the AAPCS32 alignment holes
         * (ARM: a 64-bit argument starts on an even register / an 8-byte
         * aligned stack slot) or are packed (RV32I and i386 cdecl both number
         * argument words 0,1,2,.. with no gaps).  <stdarg.h> needs to know,
         * because "align ap to 8" is only correct where the holes exist. */
        if (vbe && vbe->name &&
            (ark_streq(vbe->name, "riscv32") || ark_streq(vbe->name, "x86")))
            preproc_define("__ARK_VA_PACKED_WORDS", "1");
        /* x86-64 is neither: its arguments arrive in registers, so the callee
         * owns the System V AMD64 register save area (176 bytes) and va_list
         * is the ABI's four-field cursor over it.  <stdarg.h> spells that
         * walk in the __ARK_VA_SYSV branch, and irgen must not reserve the
         * 8 KB slot area -- the registers are the source of the variadic tail
         * here, not a copy of the whole argument list. */
        if (vbe && vbe->name && ark_streq(vbe->name, "x86_64")) {
            preproc_define("__ARK_VA_SYSV", "1");
            g_ir_va_slot_region = 0;
        }
    }

#ifdef XHCC
    if (!opts->program_engine) {
        const ArkBackend *vbe=opts->target?ark_backend_find(opts->target):ark_backend_default();
        const XhTargetDescriptor *td=vbe?xh_target_rules_get(vbe->name):0;
        if(!td)return ARK_ERR_ARG;
        preproc_undef("__ARK_VA_WORD_SLOTS");preproc_undef("__ARK_VA_PACKED_WORDS");preproc_undef("__ARK_VA_SYSV");
        g_ir_va_slot_region=ark_streq(td->va_mode,"ordinal");
        g_ir_vararg_words=(int)td->vararg_words;
        if(ark_streq(td->va_mode,"word_aligned")||ark_streq(td->va_mode,"word_packed"))preproc_define("__ARK_VA_WORD_SLOTS","1");
        if(ark_streq(td->va_mode,"word_packed"))preproc_define("__ARK_VA_PACKED_WORDS","1");
        if(ark_streq(td->va_mode,"sysv"))preproc_define("__ARK_VA_SYSV","1");
    }
#endif
    /* --split_sections/-ffunction-sections: sync runtime switch to g_config,
     * so ARM/C backends emit a separate section before each function. */
    if (opts->split_sections) g_config.split_sections = 1;
    /* --vector-table: the ARM backend reserves the table area before assembly
     * so the image does not have to be shifted afterwards.  Set here (not in
     * the backend) because it is an option, and the backend sees only opts-free
     * state.  Zero by default: every existing command line is unchanged. */
    g_arm_vt_reserve = (opts->vector_table != 0) ? 1 : 0;

#ifndef XHCC
    {
        /* fs_read_file() truncates at ARK_SRC_BUF_SIZE-1 without saying so,
         * which turns a too-small buffer into a stream of bogus syntax errors
         * (a real 2 MB CMSIS device header reported "#37 the #endif ... is
         * missing" because the tail was never read). Report the real cause. */
        char b1[12], b2[12];
        int fsz = fs_file_size(opts->input_path);
        if (fsz >= ARK_SRC_BUF_SIZE) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "input file is %s bytes, larger than the %s-byte source "
                      "buffer; rebuild arkcc with a bigger ARK_SRC_BUF_SIZE",
                      diag_num(b1, fsz), diag_num(b2, ARK_SRC_BUF_SIZE),
                      0,0,0,0);
            return ARK_ERR_IO;
        }
    }
    src_len = fs_read_file(opts->input_path, g_src, ARK_SRC_BUF_SIZE);
    if (src_len < 0) {
        /* armcc's shape:  "no source": Error:  #5: cannot open source input
         * file "x": <reason>. The reason comes from the file layer so that it
         * describes what actually happened instead of a guess. */
        DiagLoc loc;
        loc.file = DIAG_NO_SOURCE_TEXT;
        loc.line = 0;
        loc.col  = 0;
        diag_report(5, DIAG_SEV_ERROR, &loc, "source", opts->input_path,
                    fs_last_error());
        return ARK_ERR_IO;
    }
    /* Preprocessing diagnoses against the raw text: that is what the user sees
     * in their editor, and its line numbers are the ones the directives are on. */
    diag_init(opts->input_path, g_src);
#else
    src_len = fs_file_size(opts->input_path);
    diag_init(opts->input_path, 0);
    diag_set_source_file(opts->input_path, opts->input_path);
    if (src_len < 0) {
        DiagLoc loc;
        loc.file = DIAG_NO_SOURCE_TEXT; loc.line = 0; loc.col = 0;
        diag_report(5, DIAG_SEV_ERROR, &loc, "source", opts->input_path, fs_last_error());
        return ARK_ERR_IO;
    }
#endif
    /* Tell the preprocessor which backend will emit this unit before anything
     * is expanded: headers (stdatomic.h first among them) need to know whether
     * the target has the ARM PRIMASK critical section, and the armcc
     * compatibility macros must not claim an ARM target for x86/RISC-V output. */
#ifdef XHCC
    if (opts->program_engine) preproc_set_program_target(opts->target, opts->cpu);
    else
#endif
    {
        const ArkBackend *tbe = opts->target ? ark_backend_find(opts->target)
                                             : ark_backend_default();
        if (!tbe) {
            diag_tool(DIAG_SEV_ERROR, "arkcc", "unknown target %sq", opts->target,0,0,0,0,0);
            return ARK_ERR_ARG;
        }
        preproc_set_target(tbe->name);
    }
#ifdef XHCC
    {
        const char *publication = 0;
        int pp_rc;
        if (opts->preprocess_only && !opts->dump_macros && !opts->deps_only &&
            opts->output_path && !ark_streq(opts->output_path, "-"))
            publication = opts->output_path;
        if (fs_spool_create(&stream->spool, opts->input_path, publication)) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "cannot create preprocessing temporary: %s", fs_last_error(),0,0,0,0,0);
            return ARK_ERR_IO;
        }
        pp_rc = preproc_stream_file(opts->input_path, opts->forced_includes,
                    opts->forced_include_count, frontend_spool_sink, &stream->spool, 0, 0);
        if (stream->spool.failed) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "cannot append preprocessing temporary: %s", fs_last_error(),0,0,0,0,0);
            return ARK_ERR_IO;
        }
        if (pp_rc < 0 || diag_errors() > 0) return ARK_ERR_PARSE;
        if (fs_spool_finish(&stream->spool)) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "cannot finish preprocessing temporary: %s", fs_last_error(),0,0,0,0,0);
            return ARK_ERR_IO;
        }
        diag_set_source_file(opts->input_path, stream->spool.path);
        if (xh_source_init(fs_spool_range, &stream->spool, stream->spool.size,
                           stream->window, sizeof(stream->window), &stream->reader) < 0)
            return ARK_ERR_IO;
    }
#else
    preprocessed = preproc_process(g_src);
    /* Later diagnostics use the same preprocessed lines counted by the lexer. */
    diag_set_source(preprocessed);
#endif

    /* -MMD/--depend: generate dependency file (Makefile style, gcc -MMD compatible).
     * Format: "<output>: <source> <header1> <header2> ...\n"
     * Output path is given by -MF, otherwise defaults to "<input>.d". */
    if (opts->gen_depend) {
#ifdef XHCC
        /* Capture names while PP owns them; publish ordinary dependencies only
         * after the enclosing compilation (including output write) succeeds. */
        if (opts->deps_only) return xh_write_dependencies(opts);
        if (xh_prepare_dependencies(opts) != ARK_OK) return ARK_ERR_IO;
#else
        /* 依赖文件能收多少个头文件：宿主与预处理器同源——预处理器记录多少就
         * 取多少（表按实际条数从池里分配），板端仍用 ARKCC_MAX_INC_FILES 的
         * 定长表。两处上限必须同源，否则预处理器记全了、写出来的 .d 还是被截。 */
#if ARKCC_FEATURE_DEP_FILES_DYN
        int ninc_all = preproc_included_count();
        const char **incs = (const char **)mem_pool_alloc(
            (ninc_all > 0 ? ninc_all : 1) * (int)sizeof(*incs));
        int ninc = preproc_get_included_files(incs, ninc_all);
#else
        const char *incs[ARKCC_MAX_INC_FILES];
        int ninc = preproc_get_included_files(incs, ARKCC_MAX_INC_FILES);
#endif
        char dep_path[512];
        const char *dep_target;
        /* Derive output target name: prefer -o (strip extension and add .o), otherwise <input>.o */
        char obj_name[512];
        if (opts->output_path) {
            int ol = ark_strlen(opts->output_path);
            int dot = -1; int k;
            for (k = ol - 1; k >= 0; k--) {
                if (opts->output_path[k] == '/' || opts->output_path[k] == '\\') break;
                if (opts->output_path[k] == '.') { dot = k; break; }
            }
            if (dot < 0) dot = ol;
            for (k = 0; k < dot && k < (int)sizeof(obj_name) - 3; k++) obj_name[k] = opts->output_path[k];
            obj_name[dot] = 0;
            /* Default to .o extension (unless -S outputs .s) */
            if (opts->emit_asm) {
                obj_name[dot] = '.'; obj_name[dot+1] = 's'; obj_name[dot+2] = 0;
            } else {
                obj_name[dot] = '.'; obj_name[dot+1] = 'o'; obj_name[dot+2] = 0;
            }
        } else {
            /* Derive from input_path */
            int il = ark_strlen(opts->input_path);
            int dot = -1; int k;
            for (k = il - 1; k >= 0; k--) {
                if (opts->input_path[k] == '/' || opts->input_path[k] == '\\') break;
                if (opts->input_path[k] == '.') { dot = k; break; }
            }
            if (dot < 0) dot = il;
            for (k = 0; k < dot && k < (int)sizeof(obj_name) - 3; k++) obj_name[k] = opts->input_path[k];
            obj_name[dot] = '.'; obj_name[dot+1] = 'o'; obj_name[dot+2] = 0;
        }
        /* Dependency file path: -MF specifies, otherwise <input>.d */
        if (opts->depend_file) {
            dep_target = opts->depend_file;
        } else {
            int il = ark_strlen(opts->input_path);
            int dot = -1; int k;
            for (k = il - 1; k >= 0; k--) {
                if (opts->input_path[k] == '/' || opts->input_path[k] == '\\') break;
                if (opts->input_path[k] == '.') { dot = k; break; }
            }
            if (dot < 0) dot = il;
            for (k = 0; k < dot && k < (int)sizeof(dep_path) - 3; k++) dep_path[k] = opts->input_path[k];
            dep_path[dot] = '.'; dep_path[dot+1] = 'd'; dep_path[dot+2] = 0;
            dep_target = dep_path;
        }
        /* Build dependency file content: "<obj>: <source> <h1> <h2> ...\n" */
        {
            /* 8 KB 就够写几十个头文件，于是头文件一多，.d 会被截断而构建系统
             * 不再察觉某个头文件改过。宿主按实际条数精确分配，板端保留定长。 */
#if ARKCC_FEATURE_DEP_FILES_DYN
            int dep_cap = 3;
            char *dep_buf;
            {
                int k;
                for (k = 0; obj_name[k]; k++) dep_cap++;
                for (k = 0; opts->input_path[k]; k++) dep_cap++;
                for (k = 0; k < ninc; k++) {
                    int j;
                    for (j = 0; incs[k][j]; j++) dep_cap++;
                    dep_cap++;
                }
            }
            dep_buf = (char *)mem_pool_alloc(dep_cap + 1);
#else
            static char dep_buf_store[8192] ARK_BUFFER_SECTION;
            char *dep_buf = dep_buf_store;
            int dep_cap = (int)sizeof(dep_buf_store);
#endif
            int dl = 0;
            int k;
            /* Output target */
            for (k = 0; obj_name[k] && dl < dep_cap - 1; k++) dep_buf[dl++] = obj_name[k];
            dep_buf[dl++] = ':';
            dep_buf[dl++] = ' ';
            /* Source file */
            for (k = 0; opts->input_path[k] && dl < dep_cap - 1; k++) dep_buf[dl++] = opts->input_path[k];
            /* Dependent header files */
            for (k = 0; k < ninc && dl < dep_cap - 2; k++) {
                dep_buf[dl++] = ' ';
                {
                    int j;
                    for (j = 0; incs[k][j] && dl < dep_cap - 1; j++) dep_buf[dl++] = incs[k][j];
                }
            }
            dep_buf[dl++] = '\n';
            if (fs_write_file(dep_target, (const unsigned char *)dep_buf, dl) != dl) {
                diag_tool(DIAG_SEV_WARNING, dep_target,
                          "cannot write dependency file", 0,0,0,0,0,0);
                return ARK_ERR_IO;
            }
            if (opts->verbose) ark_log("[arkcc] wrote dependency file '%s' (%d includes)\n", dep_target, ninc);
        }
#endif
    }

    /* -E preprocess only */
    if (opts->preprocess_only) {
        const char *target = opts->output_path ? opts->output_path : "-";
#ifdef XHCC
        if(opts->dump_macros)return preproc_write_macros(target)==0?ARK_OK:ARK_ERR_IO;
        if (!ark_streq(target, "-")) {
            if (fs_spool_publish(&stream->spool, target)) {
                diag_tool(DIAG_SEV_ERROR, target, "cannot publish preprocessed output: %s",
                          fs_last_error(),0,0,0,0,0);
                return ARK_ERR_IO;
            }
            return ARK_OK;
        }
        {
            unsigned char chunk[1024];
            int n;
            if (fs_spool_rewind(&stream->spool)) return ARK_ERR_IO;
            while ((n = fs_spool_read(&stream->spool, chunk, sizeof(chunk))) > 0)
                if (fs_write_file("-", chunk, n) != n) return ARK_ERR_IO;
            return n < 0 ? ARK_ERR_IO : ARK_OK;
        }
#else
        int e_len = ark_strlen(preprocessed);
        if (ark_streq(target, "-")) {
            if (fs_write_file("-", (const unsigned char *)preprocessed, e_len) != e_len)
                return ARK_ERR_IO;
            return ARK_OK;
        }
        return write_text(target, preprocessed);
#endif
    }

#ifdef XHCC
    if (opts->program_engine) {
        type_set_ptr_size(4);
        type_set_long_size(4);
        g_irgen_armcc_asm=0; g_irgen_native_asm=0; g_irgen_arm_asm_immediates=0;
        g_ir_va_slot_region=0; g_ir_vararg_words=0;
        irgen_set_64bit_slots(0); irgen_set_slot64_ptrs(0); irgen_set_complex_words(4);
    } else {
#endif
    be = opts->target ? ark_backend_find(opts->target) : ark_backend_default();
    if (!be) {
        diag_tool(DIAG_SEV_ERROR, "arkcc", "unknown target %sq",
                      opts->target ? opts->target : "(null)", 0,0,0,0,0);
        return ARK_ERR_ARG;
    }
    if (opts->verbose) ark_log("[arkcc] target=%s, source=%d bytes\n", be->name, src_len);

    /* Set pointer size for the selected backend BEFORE parsing/sema/irgen so
     * struct layout and array indexing use the correct pointer width.
     * The C backend runs on the host (8-byte pointers on 64-bit); ARM/RISC-V32
     * use 4-byte pointers; x86_64 uses 8-byte pointers. */
#ifdef XHCC
    {
        const XhTargetDescriptor *td=xh_target_rules_get(be->name);
        if(!td)return ARK_ERR_ARG;
        type_set_ptr_size((int)td->pointer_bytes);
        type_set_long_size((int)td->long_bytes);
        g_irgen_armcc_asm=(int)td->armcc_asm;
        g_irgen_native_asm=(int)td->native_asm;
        g_irgen_arm_asm_immediates=(int)td->arm_immediates;
    }
#else
    type_set_ptr_size(be->pointer_size);
#endif
    /* C 后端使用 8 字节 long long 虚拟栈槽，irgen 无需生成 32→64 位
     * widen/narrow 序列（DUP+PUSH+LT+NEG）或 64 位条件 BOR 合并。 */
#ifdef XHCC
    {const XhTargetDescriptor *td=xh_target_rules_get(be->name);if(!td)return ARK_ERR_ARG;irgen_set_64bit_slots(td->ir_word_bytes==8);}
#else
    irgen_set_64bit_slots(ark_streq(be->name, "c"));
#endif
    /* x86-64: a pointer is 8 bytes but occupies a single stack word.  Only
     * that target needs the IR_AUX_SLOT64 marker; everywhere else the flag
     * stays 0 and the emitted IR is unchanged. */
#ifdef XHCC
    {const XhTargetDescriptor *td=xh_target_rules_get(be->name);if(!td)return ARK_ERR_ARG;irgen_set_slot64_ptrs((int)td->slot64_ptrs);}
#else
    irgen_set_slot64_ptrs(ark_streq(be->name, "x86_64"));
#endif
    /* The C backend stores a complex value in one 8-byte slot; the machine
     * backends carry four 32-bit words on the expression stack. */
#ifdef XHCC
    {const XhTargetDescriptor *td=xh_target_rules_get(be->name);if(!td)return ARK_ERR_ARG;irgen_set_complex_words((int)td->complex_words);}
#else
    irgen_set_complex_words(ark_streq(be->name, "c") ? 1 : 4);
#endif
#ifdef XHCC
    }
#endif
    /* #pragma pack is applied by the lexer at the position it appears, so the
     * parser must start from the default alignment no matter what the
     * preprocessor (or a previous translation unit) left behind. */
    type_pack_reset();
    memory_phase_end(opts, "preprocess");
    memory_phase_begin(opts, "parse");
#ifdef XHCC
    { int lex_rc=lexer_init_source(&lex, &stream->reader); if(lex_rc!=ARK_OK)return lex_rc; }
#else
    lexer_init(&lex, preprocessed);
#endif
    ast = parse_program(&lex);
    memory_phase_end(opts, "parse");
#ifdef XHCC
    if (stream->reader.error < 0) {
        diag_tool(DIAG_SEV_ERROR, opts->input_path, "cannot read preprocessing temporary: %s",
                  fs_last_error(),0,0,0,0,0);
        return ARK_ERR_IO;
    }
    if(lex.error!=ARK_OK)return lex.error;
#endif
    if (!ast) return ARK_ERR_PARSE;      /* diagnostics were already printed */
    /* A frontend error means the tree we would hand to sema/codegen is not the
     * program the user wrote. armcc stops here too; continuing only adds
     * follow-on messages ("unresolved label", "cannot be lowered") that point
     * at the symptom instead of the cause. Warnings do not count. */
    if (diag_errors() > 0) return ARK_ERR_PARSE;
    memory_phase_begin(opts, "sema");
    sema_errs = sema_check(ast);
    memory_phase_end(opts, "sema");
    if (sema_errs > 0) return ARK_ERR_SEMA;
    if (diag_errors() > 0) return ARK_ERR_SEMA;
    /* AST stage of the pass pipeline: the lint passes, in the order declared
     * in src/pipeline.c, each one running only when its own switch asked for
     * it.  They emit warnings only, so they cannot change the exit code or the
     * image; with the switches off (the default) not one instruction runs. */
#ifdef XHCC
    if (progress_ast_active())
        memory_phase_begin(opts, "ast-lint");
#endif
    pipeline_run_ast(ast);
#ifdef XHCC
    if (progress_ast_active())
        memory_phase_end(opts, "ast-lint");
#endif
#ifdef XHCC
    if (stream->consume) return stream->consume(stream->consumer_context, ast);
    if(opts->syntax_only)return ARK_OK;
#endif
    {
        int diag_before_irgen = diag_errors();
        irgen_set_dynamic_stack_target(ark_streq(be->name,"arm"));
        memory_phase_begin(opts, "IR");
        ir = shared ? irgen_program_into(ast, shared) : irgen_program(ast);
#ifdef XHCC
        /* AST passes and IR lowering have finished borrowing Symbols. IR keeps
         * arena-owned names and Types, so discard only the Symbol containers. */
        sym_release();
#endif
        memory_phase_end(opts, "IR");
        if (!ir) return ARK_ERR_IRGEN;
        if (g_irgen_errors > diag_before_irgen) {
            /* IR generation could not lower part of the program; the emitted
             * code would be silently wrong, so refuse to produce an image.
             * When irgen already reported a specific diagnostic (e.g. #137) the
             * generic line adds nothing but noise, so it is only printed for
             * failures that were otherwise silent. No armcc code covers this
             * stage, hence no code. */
            if (g_irgen_errors == diag_before_irgen) {
                char nb[12];
                diag_report_msg(DIAG_SEV_ERROR, 0,
                                "%d construct(s) could not be lowered to IR",
                                diag_num(nb, g_irgen_errors), 0, 0);
            }
            return ARK_ERR_IRGEN;
        }
    }
    ir->source_file = opts->input_path;  /* Used for DWARF .file/.loc */

    /* IR stage of the pass pipeline.  Which passes run is decided by one
     * table in src/pipeline.c from (-O level, --pipeline profile, each
     * pass's own switch, the compile-time feature macro); nothing here
     * enumerates passes.  --print-pipeline prints that table. */
    /* Whole-program mode (--ipo) deliberately stops here: the pass pipeline
     * must see every translation unit at once, or "inline" would only ever
     * inline what one file contained and the merged program would then be
     * optimised a second time.  The caller (src/ipo.c) runs the pipeline once
     * over the merged program instead. */
#if ARKCC_FEATURE_OBJ_IR
    /* --obj-ir: write the unit's IR down *here*, before the pipeline mutates
     * it in place.  What travels in the object is the program the front end
     * produced, which is exactly what --ipo hands to its own single pipeline
     * run over the merged program -- that is what makes `-link --lto` and
     * `--ipo` produce the same code from the same sources.  Serialising after
     * the pipeline instead would optimise each unit twice, and the second
     * pass would then depend on how the units happened to be split. */
    if (!shared && opts->obj_ir) ir_stash_payload(ir, opts->input_path);
#endif
    if (!shared) {
        int lvl = opts->opt_level;
        if (lvl < g_config.opt_level) lvl = g_config.opt_level;
        memory_phase_begin(opts, "opt");
        pipeline_run_ir(ir, lvl, pipeline_profile());
        memory_phase_end(opts, "opt");
    }

    if (out_ir) *out_ir = ir;
    if (out_be) *out_be = be;
    return ARK_OK;
}

#ifdef XHCC
int ark_frontend_unit(const ArkOptions *opts, IrProgram *shared,
                      IrProgram **out_ir, const ArkBackend **out_be) {
    XhFrontendStream stream = {0};
    int rc, own_dependencies = !xh_dependencies_active();
    /* Direct frontend API compatibility: its success certifies only frontend
     * work. Full compilation/stage callers retain their enclosing scope. */
    if (own_dependencies) xh_dependencies_begin();
    rc = ark_frontend_unit_impl(opts, shared, out_ir, out_be, &stream);
    diag_clear_source_provider();
    xh_source_close(&stream.reader);
    fs_spool_destroy(&stream.spool);
    /* Also cover parse/sema errors, syntax-only and preprocessing exits. */
    sym_release();
    return own_dependencies ? xh_dependencies_finish(rc) : rc;
}
#endif

#ifdef XHCC
/* External programs use a bounded, explicitly owned heap, independent of the
 * frontend arena. The alignment header is private to this matched service. */
typedef struct { size_t live, peak; } XhProgramHeap;
typedef struct { void *base; size_t bytes; } XhProgramAllocation;
#define XH_PROGRAM_HEAP_MAX 1048576u
static void *program_alloc(void *user, size_t bytes, size_t alignment) {
    XhProgramHeap *heap=(XhProgramHeap *)user;
    unsigned char *base; uintptr_t address; XhProgramAllocation *header;
    if (!bytes || bytes>262144u || !alignment || (alignment&(alignment-1)) ||
        alignment>XH_ENGINE_MAX_ALIGNMENT || bytes>XH_PROGRAM_HEAP_MAX-heap->live) return 0;
    if (alignment<sizeof(void *)) alignment=sizeof(void *);
    base=(unsigned char *)malloc(bytes+alignment-1+sizeof(*header));
    if (!base) return 0;
    address=((uintptr_t)(base+sizeof(*header))+alignment-1)&~(uintptr_t)(alignment-1);
    header=(XhProgramAllocation *)(address-sizeof(*header));
    header->base=base; header->bytes=bytes;
    heap->live+=bytes; if(heap->live>heap->peak)heap->peak=heap->live;
    return (void *)address;
}
static void program_free(void *user, void *pointer, size_t bytes, size_t alignment) {
    XhProgramHeap *heap=(XhProgramHeap *)user; XhProgramAllocation *header;
    (void)bytes; (void)alignment;
    if (!pointer) return;
    header=(XhProgramAllocation *)((unsigned char *)pointer-sizeof(*header));
    heap->live-=header->bytes; free(header->base);
}
static void *program_c_alloc(void *user, size_t bytes) {return program_alloc(user,bytes,8);}
static void program_c_free(void *user, void *pointer) {program_free(user,pointer,0,0);}
static void program_diag(void *user, uint32_t code, const char *message) {
    (void)user; (void)code;
    diag_tool(DIAG_SEV_ERROR,"xhcc engine","%s",message,0,0,0,0,0);
}
typedef struct {
    const ArkOptions *opts;
    const XhEngineDesc *desc;
    XhEngineConfig config;
    XhEngineObject *object;
    XhProgramHeap *heap;
} XhProgramConsumer;
static int program_consume(void *context, const AstNode *ast) {
    XhProgramConsumer *consumer=(XhProgramConsumer *)context;
    XhEngineIrModule module; XhEngineCModule *owner=0;
    XhEngineCDiagnostic diagnostic; XhEngineStatus status;
    XhEngineCServices services={consumer->heap,program_c_alloc,program_c_free};
    int rc=ARK_ERR_IRGEN;
    if (!xh_engine_c_adapt(ast,&module,&owner,&services,&diagnostic)) {
        DiagLoc loc={consumer->opts->input_path,diagnostic.line,diagnostic.column};
        diag_report_msg(DIAG_SEV_ERROR,&loc,"program C adapter: %s",diagnostic.message,0,0);
        return ARK_ERR_IRGEN;
    }
    if (consumer->opts->syntax_only) rc=ARK_OK;
    else {
        status=xh_engine_compile(consumer->desc,&consumer->config,&module);
        if (status==XH_ENGINE_OK) rc=ARK_OK;
        else program_diag(0,(uint32_t)status,"program compilation rejected by engine contract");
    }
    xh_engine_c_module_destroy(owner);
    return rc;
}
static int compile_program_package(const ArkOptions *opts) {
    const XhPackageProgram *package=xh_package_program();
    XhProgramHeap heap={0,0}; XhEngineProgram *program=0;
    XhEngineServices services={&heap,program_alloc,program_free,program_diag};
    XhProgramConsumer consumer; XhFrontendStream stream={0};
    unsigned char *wire=0,*output=0; const XhEngineDesc *desc;
    int size,rc=ARK_ERR_ARG; uint32_t i; size_t capacity;
    memset(&consumer,0,sizeof consumer);
    if (!package || !opts->input_path || opts->preprocess_only || opts->emit_asm ||
        (!opts->compile_only&&!opts->syntax_only) || opts->private_object || opts->link_mode ||
        opts->ipo_mode || opts->obj_ir || opts->lto_link || opts->partial_link ||
        opts->vector_table || opts->split_sections || opts->debug_info ||
        opts->scatter_file || opts->linker_script || is_asm_input(opts->input_path)) {
        program_diag(0,0,"program engine supports C -c or -fsyntax-only only; assembly, linking and execution are unsupported");
        return ARK_ERR_ARG;
    }
    if (!opts->syntax_only && opts->output_path && ark_streq(opts->output_path,"-")) {
        program_diag(0,0,"program ELF output requires a file path"); return ARK_ERR_ARG;
    }
    size=fs_file_size(package->path);
    if(size<=0 || size>262144) {program_diag(0,0,"invalid or oversized program package file");goto done;}
    wire=(unsigned char *)program_alloc(&heap,(size_t)size,8);
    if(!wire || fs_read_range(package->path,0,wire,(uint32_t)size)!=size) {
        program_diag(0,0,"cannot read program package");rc=ARK_ERR_IO;goto done;
    }
    if(xh_engine_program_load(wire,(size_t)size,&services,&program)!=XH_ENGINE_OK) {
        program_diag(0,0,"invalid program package");goto done;
    }
    program_free(&heap,wire,0,0);wire=0;
    desc=xh_engine_program_descriptor(program);
    /* Package target is an opaque tool identity; desc.name identifies the
     * engine implementation, not an ISA target string. Bind through the
     * selected resource, scalar32 model, numeric ABI and declared CPU list. */
    if(!desc || !opts->target || !ark_streq(opts->target,package->target) ||
       desc->model.byte_bits!=8 || desc->model.pointer_bytes!=4 ||
       desc->model.scalar_bits!=32 || desc->model.word_bytes!=4 ||
       desc->model.little_endian!=1 ||
       xh_engine_program_abi_id(program)!=package->abi_id) {
        program_diag(0,0,"program model or numeric ABI does not match package metadata");goto done;
    }
    for(i=0;i<desc->cpu_count;i++)if(opts->cpu&&ark_streq(opts->cpu,desc->cpus[i].cpu_id))break;
    if(i==desc->cpu_count) {program_diag(0,0,"selected CPU is not declared by program");goto done;}
    if(desc->format.kind!=XH_ENGINE_FORMAT_ELF32_RELA ||
       desc->format.object_class!=XH_ENGINE_CLASS32 || desc->format.endian!=XH_ENGINE_ENDIAN_LITTLE) {
        program_diag(0,0,"program -c requires ELF32 little-endian RELA; RAW is unsupported");goto done;
    }
    consumer.opts=opts;consumer.desc=desc;consumer.heap=&heap;
    consumer.config.struct_size=sizeof consumer.config;consumer.config.api_version=XH_ENGINE_API_VERSION;
    consumer.config.target_model=desc->model;consumer.config.cpu_id=opts->cpu;
    consumer.config.output_profile=XH_ENGINE_OUTPUT_OBJECT;consumer.config.services=services;
    if(!opts->syntax_only) {
        capacity=xh_engine_program_object_capacity(program);
        if(capacity>XH_ENGINE_OBJECT_MAX_OUTPUT)capacity=XH_ENGINE_OBJECT_MAX_OUTPUT;
        if(!capacity || !(output=(unsigned char *)program_alloc(&heap,capacity,8)) ||
           xh_engine_object_open(&desc->format,&services,output,capacity,&consumer.object)!=XH_ENGINE_OK) {
            program_diag(0,0,"cannot allocate bounded program ELF output");rc=ARK_ERR_IO;goto done;
        }
        consumer.config.sink=xh_engine_object_sink(consumer.object);
    }
    mem_pool_reset();
    stream.consume=program_consume;stream.consumer_context=&consumer;
    rc=ark_frontend_unit_impl(opts,0,0,0,&stream);
    if(rc==ARK_OK&&!opts->syntax_only) {
        char path[512];const char *target=opts->output_path;
        if(!target) {if(derive_output(opts->input_path,path,sizeof path,".o")) {rc=ARK_ERR_ARG;goto done;}target=path;}
        rc=write_binary(target,output,(int)xh_engine_object_size(consumer.object));
    }
done:
    diag_clear_source_provider();xh_source_close(&stream.reader);fs_spool_destroy(&stream.spool);
    xh_engine_object_close(consumer.object);program_free(&heap,output,0,0);
    xh_engine_program_release(program);program_free(&heap,wire,0,0);
    if(opts->memory_report)ark_log("[xhcc] program requested heap peak %lu/%lu B (excludes allocation headers, runtime and frontend arena)\n",(unsigned long)heap.peak,(unsigned long)XH_PROGRAM_HEAP_MAX);
    /* The consumer has returned and its AST adapter no longer borrows sema. */
    sym_release();
    return rc;
}
#endif

#if ARKCC_FEATURE_SCATTER
/* Pointers the scatter/-T bridge installed into g_config on the previous call.
 * Non-NULL means "this value is ours, not the embedding's": the next call that
 * asks for no layout is allowed to clear it. */
static const char *g_scatter_owned = 0;
static const char *g_ldscript_owned = 0;
#endif

static int compile_assembly_input_inner(const ArkOptions *opts) {
    int asm_len;
    int code_size;
    const ArkBackend *be2;
    char *asm_text;

    be2 = opts->target ? ark_backend_find(opts->target) : ark_backend_default();
    if (!be2) {
        diag_tool(DIAG_SEV_ERROR, "arkcc", "unknown target %sq",
                  opts->target ? opts->target : "(null)", 0,0,0,0,0);
        return ARK_ERR_ARG;
    }
    mem_pool_reset();
    asm_len = fs_read_file(opts->input_path, g_asm, ARK_ASM_BUF_SIZE);
    /* Assembly-only unit: it has no .data/.bss of its own, and this path
     * never reaches codegen_arm(), which is the only writer of the four
     * window bounds.  Left alone they still hold the previous C file's
     * window, so the object would claim RAM it never declared and -link
     * would refuse it for having no patch site inside that window. */
    {
        extern void arm_reset_ram_window(void);
        arm_reset_ram_window();
    }
    if (asm_len < 0) {
        diag_tool(DIAG_SEV_ERROR, opts->input_path,
                  "cannot read source file", 0,0,0,0,0,0);
        return ARK_ERR_IO;
    }
    g_asm[asm_len] = 0;
    asm_text = g_asm;

    if (opts->emit_asm) {
        /* -S mode: output assembly text as-is */
        if (opts->output_path && !ark_streq(opts->output_path, "-") &&
            !ark_streq(opts->output_path, "nul") && !ark_streq(opts->output_path, "NUL")) {
            return write_text(opts->output_path, asm_text);
        } else if (!opts->output_path ||
                   ark_streq(opts->output_path, "-")) {
            /* Write to stdout (fs_write_file handles the "-" path) */
            if (fs_write_file("-", (const unsigned char *)asm_text, asm_len) != asm_len)
                return ARK_ERR_IO;
        }
        return ARK_OK;
    }

    /* -c wants an object, where an undefined symbol becomes a relocation;
     * a flat .bin must refuse one, because nothing will ever fill it in.
     * Only the riscv32 backend reads this flag. */
#if ARKCC_BACKEND_RISCV32
    g_rv_obj_mode = opts->compile_only ? 1 : 0;
#endif
#if ARKCC_BACKEND_X86_64
    g_x86_obj_mode = opts->compile_only ? 1 : 0;
#endif
    code_size = be2->assemble(asm_text, g_code, ARK_CODE_BUF_SIZE);
    if (code_size < 0) {
        diag_tool(DIAG_SEV_ERROR, opts->input_path, "assembly failed", 0,0,0,0,0,0);
        return ARK_ERR_ASM;
    }
    /* -c on an assembly input used to be silently ignored and still
     * produced a flat .bin, so the flag changed nothing. Emit a real
     * ARKOBJ2 object now, using the same writer as the C front end. */
    if (opts->compile_only) {
        /* An assembly input has no IR to carry, so --obj-ir is refused
         * rather than silently producing an object that claims a payload
         * it cannot have (and --lto would then reject it, far from here). */
        if (opts->obj_ir) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "--obj-ir needs a C source: an assembly input has no IR",
                      0,0,0,0,0,0);
            return ARK_ERR_ARG;
        }
        return write_ark_obj(be2, opts, asm_len, code_size, 0, 0);
    }
    if (be2->link) {
        int rc = be2->link(g_code, code_size, 0);
        if (rc < 0) return ARK_ERR_LINK;
    }
    if (opts->verbose) ark_log("[arkcc] assembled assembly input: %d bytes\n", code_size);
    {
        char outpath[512];
        const char *target;
        if (opts->output_path) {
            target = opts->output_path;
        } else {
            if (derive_output(opts->input_path, outpath, sizeof(outpath), ".bin") != 0)
                return ARK_ERR_ARG;
            target = outpath;
        }
        return write_binary(target, g_code, code_size);
    }
}

static int compile_assembly_input(const ArkOptions *opts) {
#ifdef XHCC
    char *buffer = preproc_asm_acquire();
    int rc;
    if (!buffer) return ARK_ERR_CODEGEN;
    g_asm = buffer;
    rc = compile_assembly_input_inner(opts);
    g_asm = 0;
    preproc_asm_release();
    return rc;
#else
    return compile_assembly_input_inner(opts);
#endif
}

#ifdef XHCC
static int ark_compile_impl(const ArkOptions *opts);
int ark_compile(const ArkOptions *opts) {
    int rc;
    /* Compiler globals and this publication scope are serial, non-reentrant. */
    if (xh_dependencies_active()) return ARK_ERR_ARG;
    xh_dependencies_begin();
    rc = ark_compile_impl(opts);
    return xh_dependencies_finish(rc);
}
static int ark_compile_impl(const ArkOptions *opts) {
#else
int ark_compile(const ArkOptions *opts) {
#endif
    IrProgram *ir;
    const ArkBackend *be;

    if (!opts) return ARK_ERR_ARG;
#ifdef XHCC
    if (opts->program_engine) return compile_program_package(opts);
#endif
#if defined(XHCC) && ARKCC_BACKEND_X86_64
    g_xhcc_use_sysv_abi_plan=opts->use_sysv_abi_plan;
#endif
#if defined(XHCC) && XH_WITH_LINKER
    {const ArkBackend*relbe=opts->target?ark_backend_find(opts->target):ark_backend_default();g_relocation_target=relbe?relbe->name:"arm";}
#endif
#ifdef XHCC
    { extern int g_xhcc_elf_mode, g_xhcc_listing_mode;
      g_xhcc_elf_mode = !opts->private_object;
      g_xhcc_listing_mode = opts->emit_asm; }
#endif
    if (opts->list_backends) { ark_backend_list(); return ARK_OK; }

#if ARKCC_FEATURE_SCATTER
    /* --scatter: the ARM backend and the linker both read the layout from
     * g_config alone, so an embedding that fills only ArkOptions::scatter_file
     * gets the built-in addresses (0x08000000 / 0x20020000) and emits an image
     * that cannot run where it is loaded -- silently, which is the worst kind.
     * The bridge therefore sits at the very top of ark_compile(), before the
     * -link branch returns: with it placed next to the compile-stage handling
     * the linker never saw it, and `cc -link ... --scatter x.sct` on the H743
     * produced a vector table saying SP=0x20020000 / entry=0x08001250 while
     * the shell had printed the scatter name.
     *
     * The bridge is re-evaluated on *every* call, because g_config outlives a
     * single ark_compile(): an embedding that compiles several images in one
     * session (the H743 shell does) otherwise kept the previous layout forever
     * once it had been installed -- `build` followed by `compile hello.c`
     * parsed app.sct for a request that never mentioned it.  Ownership is
     * tracked by pointer, so a caller that writes g_config.scatter_file
     * directly still works: only a value this bridge installed itself is
     * cleared when the next call asks for no layout. */
    if ((opts->scatter_file != 0) && (opts->scatter_file[0] != 0)) {
        g_config.scatter_file = opts->scatter_file;
        g_scatter_owned = opts->scatter_file;
    } else if ((g_scatter_owned != 0) &&
               (g_config.scatter_file == g_scatter_owned)) {
        g_config.scatter_file = 0;   /* drop last call's layout, keep a caller's */
        g_scatter_owned = 0;
    }
    /* Same bridge for -T: the linker reads g_config.linker_script as well, so
     * an embedding that only fills ArkOptions::linker_script had the script
     * silently ignored.  Ownership is tracked the same way. */
    if ((opts->linker_script != 0) && (opts->linker_script[0] != 0)) {
        g_config.linker_script = opts->linker_script;
        g_ldscript_owned = opts->linker_script;
    } else if ((g_ldscript_owned != 0) &&
               (g_config.linker_script == g_ldscript_owned)) {
        g_config.linker_script = 0;
        g_ldscript_owned = 0;
    }
#endif

    /* 0.8.7 --ipo: one program built from several translation units.  The
     * dispatch sits ahead of -link because the two modes read the command
     * line in different ways (sources vs objects); ark_ipo_compile() refuses
     * the combination with a diagnostic instead of picking one. */
    if (opts->ipo_mode) return ark_ipo_compile(opts);

    /* -link mode: merge multiple .ark_obj files.
     * ARKOBJ2 binary objects are linked via the binary ARM linker (code merge +
     * symbol resolution with weak-symbol precedence + relocation patching).
     * Legacy text objects are concatenated (C backend). */
    if (opts->link_mode) {
#if !defined(XHCC) || XH_WITH_LINKER
#if ARKCC_FEATURE_OBJ_IR
        /* -link --lto: recompile the merged IR instead of concatenating code.
         * It is a different job with a different input contract (every object
         * must carry a payload), so it does not share code with the machine
         * code linker below; see ark_lto_link() in src/ipo.c. */
        if (opts->lto_link) return ark_lto_link(opts);
#endif
        /* Sized like the output buffer, not 64 KB: an object bigger than the
         * read buffer used to be truncated silently and the linker then copied
         * the code size it had read from the header out of whatever followed
         * the buffer, producing a corrupt image with exit code 0 (and a
         * segfault under -v). */
#if ARKCC_PROFILE == ARKCC_PROFILE_STM32_MIN
        static char buf[ARK_LINK_BUF_SIZE] ARK_BUFFER_SECTION;
        static unsigned char out_buf[ARK_LINK_BUF_SIZE] ARK_BUFFER_SECTION;
#else
        /* Host: carve the two image-sized buffers out of the arena on first use
         * rather than into .bss. 8 MB each as static arrays put 16 MB of zeroes
         * into the executable; the pool is 64 MB and the linker owns it
         * exclusively after the reset below, so allocation is equivalent at run
         * time and costs nothing at rest.  `once` keeps a second -link in the
         * same process (not a thing today, but cheap to keep honest) from
         * allocating twice. */
        static char *buf;
        static unsigned char *out_buf;
        if (!buf) {
            buf = (char *)mem_pool_alloc(ARK_LINK_BUF_SIZE);
            out_buf = (unsigned char *)mem_pool_alloc(ARK_LINK_BUF_SIZE);
        }
#endif
        int out_len = 0;
        int is_binary = 0;
        const char *out_path;
        int li;
        /* Which relocations the object set speaks.  Resolved through the
         * backend table so an alias (-target rv32) counts as riscv32 too.  The
         * object files themselves carry the answer as a descriptor symbol; the
         * two are cross-checked below, because reading RV relocations through
         * the ARM patcher produces a corrupt image with exit code 0. */
        const ArkBackend *link_be = opts->target ? ark_backend_find(opts->target) : 0;
        int is_rv_link = (link_be && ark_streq(link_be->name, "riscv32")) ? 1 : 0;
        int ld_isa_rv32 = 0;
        /* x86_64 absolute addresses carry a load base the assembler baked in
         * (see X86_IMAGE_BASE).  A reference to a symbol this object does not
         * define is resolved here instead of there, so this side has to add
         * the same base -- measured on the self-host image: a cross-object
         * function-pointer table linked at 0x3F571F instead of 0x7F571F and
         * the image died on the first indirect call.  i386 loads at 0, so the
         * flag is false for it. */
        int is_x64_link = (link_be && ark_streq(link_be->name, "x86_64")) ? 1 : 0;

        /* The link phase allocates its symbol table, relocation table and
         * image buffer from the same bump pool the compiler uses, and this
         * branch returns before the mem_pool_reset() further down.  On the
         * host that was invisible: every run is a fresh process, so the pool
         * always started at zero.  On the board `cc --pack` runs several
         * compiles and links in one process, so the link inherited the peak
         * of the compile that preceded it and the 80 KB arena ran out at
         * link time (measured: 2 x ~450 B sources -> 'pass A aborted: memory
         * pool exhausted', pool 77400/81920 B, while the same link alone
         * needs 8.5 KB).  Nothing from the compile phase survives into the
         * linker -- it re-reads the objects -- so reset here is the fix.
         * Host reproductions cannot see this; the criterion has to come
         * from the board. */
        mem_pool_reset();

#if ARKCC_FEATURE_PARTIAL_LINK
        /* -r: merge the objects into one object instead of writing an image.
         * It runs before the format probe because it reads every input itself
         * (and refuses a non-object by name); the probe would read the first
         * one twice. */
        if (opts->partial_link)
            return ld_partial_link(opts, buf, out_buf, LD_BUF_SIZE);
#endif
        /* Detect ARKOBJ2 binary format from the first input.
         * The probe reads through `buf` -- the same buffer the linker uses for
         * every object -- instead of a small header buffer. fs_read_file() is
         * documented as truncating, but a port is allowed to refuse instead
         * (the Ark RTOS port returns -1 with "File too large"), and a small
         * probe buffer therefore failed on every real object: a 2.5 KB .obj
         * does not fit in 16 bytes, is_binary stayed 0, and -link silently
         * concatenated objects as text until "link output too large". A failed
         * probe is a read error with a reason, never "not an object". */
        {
            int pn = fs_read_file(opts->link_inputs[0], buf, LD_BUF_SIZE);
            if (pn < 0) {
                diag_tool(DIAG_SEV_ERROR, opts->link_inputs[0],
                          "cannot read link input: %s", fs_last_error(),
                          0,0,0,0,0);
                return ARK_ERR_IO;
            }
            if (pn >= 8 && buf[0]=='A' && buf[1]=='R' &&
                buf[2]=='K' && buf[3]=='O' &&
                buf[4]=='B' && buf[5]=='J' &&
                buf[6]=='2' && buf[7]=='\n')
                is_binary = 1;
        }
        out_path = opts->output_path ? opts->output_path :
                   (is_binary ? "a.out.bin" : "a.out.c");
        g_ld_image = out_path;
        diag_set_main_file(out_path);

        if (is_binary) {
            /* Binary ARM linker */
            if (opts->link_input_count > LD_MAX_OBJS) {
                char b1[12], b2[12];
                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                          "%s objects were given but this arkcc links %s; raise "
                          "ARK_LINK_MAX_OBJS and relink (the per-object RAM "
                          "window and init body would otherwise be skipped)",
                          diag_num(b1, opts->link_input_count),
                          diag_num(b2, LD_MAX_OBJS), 0,0,0,0);
                return ARK_ERR_LINK;
            }
            g_ld_sym_count = 0;
            g_ld_reloc_count = 0;
            g_ld_ram_obj_count = 0;
            ld_rt_dup_count = 0;
            { int k; for (k = 0; k < LD_MAX_OBJS; k++) {
                  g_ld_ram[k].start = 0; g_ld_ram[k].end = 0;
                  g_ld_ram[k].have_start = 0; g_ld_ram[k].have_end = 0;
                  g_ld_data_delta[k] = 0; g_ld_init_body[k] = -1;
                  g_ld_code_base[k] = 0; g_ld_text_base[k] = 0;
                  g_ld_have_text_base[k] = 0; } }
            g_ld_data_top = 0;
            ld_table_overflow = 0;
            g_ld_dsym_count = 0;
            for (li = 0; li < opts->link_input_count; li++) {
                int n = fs_read_file(opts->link_inputs[li], buf, LD_BUF_SIZE);
                const unsigned char *up = (const unsigned char *)buf;
                int pos = 8;  /* skip "ARKOBJ2\n" header */
                int base;
                if (is_rv_link) {
                    /* A riscv32 object references everything PC-relative, so it
                     * can be placed anywhere; 16 bytes keeps the section
                     * alignment the assembler applied inside it meaningful, and
                     * zero padding keeps the image free of uninitialised bytes.
                     * ARM objects stay back-to-back, exactly as before. */
                    while ((out_len & 15) && out_len < LD_BUF_SIZE)
                        out_buf[out_len++] = 0;
                }
                base = out_len;
                if (li < LD_MAX_OBJS) g_ld_code_base[li] = base;
                int code_sz, sym_cnt, reloc_cnt, si, ri;
                if (n < 0) {
                    diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                              "cannot read object file", 0,0,0,0,0,0);
                    return ARK_ERR_IO;
                }
                {
                    /* Refuse a partially read object instead of linking with
                     * whatever happened to sit after the buffer. */
                    char b1[12], b2[12];
                    int fsz = fs_file_size(opts->link_inputs[li]);
                    if (fsz < 0 || fsz > n) {
                        diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                                  "object file is %s bytes but only %s could be "
                                  "read; raise ARK_LINK_BUF_SIZE and relink",
                                  diag_num(b1, fsz), diag_num(b2, n), 0,0,0,0);
                        return ARK_ERR_IO;
                    }
                }
                /* Code size (4 bytes LE) + code body */
                code_sz = rd_le32(up + pos); pos += 4;
                if (out_len + code_sz > LD_BUF_SIZE) {
                    char b1[12], b2[12], b3[12];
                    diag_tool(DIAG_SEV_ERROR, g_ld_image,
                              "link output too large: %s bytes placed + %s from the object "
                              "does not fit the %s-byte ARK_LINK_BUF_SIZE",
                              diag_num(b1, out_len), diag_num(b2, code_sz),
                              diag_num(b3, LD_BUF_SIZE), 0,0,0);
                    return ARK_ERR_IO;
                }
                { int k; for (k = 0; k < code_sz; k++) out_buf[out_len++] = up[pos + k]; }
                pos += code_sz;
                if (opts->verbose) {
                    /* Where each object landed.  A flat image carries no symbol
                     * table, so this line plus ARKCC_DUMP_SYMS is the only way
                     * to turn an object-relative offset into an address. */
                    ark_log("[link] object %d: base 0x%X, %d bytes\n",
                            li, base, code_sz);
                }
                /* Symbol table: count + entries
                 * Each entry: name_len(4) + name(name_len) + offset(4) + type(1) + is_weak(1) */
                sym_cnt = rd_le32(up + pos); pos += 4;
                for (si = 0; si < sym_cnt; si++) {
                    char sym_name[128];
                    int name_len, sym_off, sym_weak, sym_type, k;
                    name_len = rd_le32(up + pos); pos += 4;
                    for (k = 0; k < name_len && k < (int)sizeof(sym_name) - 1; k++)
                        sym_name[k] = (char)up[pos + k];
                    sym_name[k] = 0;
                    pos += name_len;
                    sym_off = rd_le32(up + pos); pos += 4;
                    sym_type = up[pos]; pos += 1;
                    sym_weak = up[pos]; pos += 1;
                    if (sym_type == OBJ_SYM_TYPE_DATA) {
                        /* A global object this unit defines.  Its offset is
                         * an absolute address, so the code base is not added
                         * and it stays out of the code-label table. */
                        if (li < LD_MAX_OBJS)
                            ld_add_dsym(sym_name, (unsigned)sym_off, li, sym_weak);
                        continue;
                    }
                    /* RAM footprint descriptors: the offset field is an
                     * absolute address, so it must NOT get the object code
                     * base added, and it is not a resolvable label. */
                    /* --reloc-text descriptor: an absolute base, not a label
                     * and not an offset to which the code base applies. */
                    if (ark_streq(sym_name, OBJ_TEXT_BASE_SYM)) {
                        if (li < LD_MAX_OBJS) {
                            g_ld_text_base[li] = (unsigned)sym_off;
                            g_ld_have_text_base[li] = 1;
                        }
                        continue;
                    }
                    if (ark_streq(sym_name, OBJ_ISA_RV32_SYM)) {
                        ld_isa_rv32 = 1;
                        continue;
                    }
                    if (ark_streq(sym_name, OBJ_RAM_START_SYM)) {
                        if (li < LD_MAX_OBJS) {
                            g_ld_ram[li].start = (unsigned)sym_off;
                            g_ld_ram[li].have_start = 1;
                        }
                        continue;
                    }
                    if (ark_streq(sym_name, "__arkcc_init_globals") &&
                        li < LD_MAX_OBJS && g_ld_init_body[li] < 0) {
                        /* --reloc-data: remember where *this* object's init
                         * body is.  ld_add_sym below keeps only the first
                         * definition of the shared name, so the rest would
                         * never run (see the chain emitted later). */
                        g_ld_init_body[li] = base + sym_off;
                    }
                    if (ark_streq(sym_name, OBJ_RAM_END_SYM)) {
                        if (li < LD_MAX_OBJS) {
                            g_ld_ram[li].end = (unsigned)sym_off;
                            g_ld_ram[li].have_end = 1;
                        }
                        continue;
                    }
                    ld_add_sym(sym_name, base + sym_off, sym_weak);
                }
                /* Relocation table: count + entries
                 * Each entry: name_len(4) + name(name_len) + offset(4) + type(1) */
                reloc_cnt = rd_le32(up + pos); pos += 4;
                for (ri = 0; ri < reloc_cnt; ri++) {
                    char reloc_name[128];
                    int name_len, reloc_off, reloc_type, k;
                    name_len = rd_le32(up + pos); pos += 4;
                    for (k = 0; k < name_len && k < (int)sizeof(reloc_name) - 1; k++)
                        reloc_name[k] = (char)up[pos + k];
                    reloc_name[k] = 0;
                    pos += name_len;
                    reloc_off = rd_le32(up + pos); pos += 4;
                    reloc_type = up[pos]; pos += 1;
                    if (reloc_type == X86_RELOC_SELF_BASE) {
                        /* The site already holds this object's own offset for
                         * a label it defines; only the base this object was
                         * placed at is missing.  It names no symbol, so it is
                         * settled here and never enters the reloc table. */
                        int site = base + reloc_off;
                        if (site < 0 || site + 4 > out_len) {
                            char b1[12], b2[12];
                            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                      "self-base relocation offset %s is outside the "
                                      "%s-byte image; the object and its relocation "
                                      "table disagree, so no image was written",
                                      diag_num(b1, site), diag_num(b2, out_len),
                                      0,0,0,0);
                            return ARK_ERR_LINK;
                        }
                        ld_write_word(out_buf, site,
                                      (unsigned)rd_le32(out_buf + site) + (unsigned)base);
                        continue;
                    }
                    ld_add_reloc(reloc_name, base + reloc_off, reloc_type, li);
                }
            }
            if (ld_rt_dup_count > 0) {
                ark_log("[link] note: %d duplicate compiler-runtime symbols "
                        "merged (first definition kept)\n", ld_rt_dup_count);
            }
            /* The two object kinds need different relocation semantics, so a
             * set that does not match the selected target is refused here
             * rather than patched with the wrong reader. */
            if (is_rv_link && !ld_isa_rv32) {
                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                          "-target riscv32 was given but this object set carries no "
                          "%s descriptor, so it was produced for another "
                          "architecture; link it with that target instead",
                          OBJ_ISA_RV32_SYM, 0,0,0,0,0);
                return ARK_ERR_LINK;
            }
            if (!is_rv_link && ld_isa_rv32) {
                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                          "these objects were compiled for riscv32 but the link "
                          "target is not; pass -target riscv32 (the riscv32 "
                          "relocations mean something else to the ARM patcher, so "
                          "linking them here would produce a corrupt image)",
                          0,0,0,0,0,0);
                return ARK_ERR_LINK;
            }
            /* === Multi-object SRAM overlap check ===
             * -link concatenates code sections and resolves code relocations,
             * but it does not relocate .data/.bss: every object was laid out
             * from the same SRAM base (default 0x20000000, or the +RW/+ZI
             * region of the shared scatter file). Linking two objects that
             * both declare RAM objects therefore produces an image where the
             * two sets of globals alias the same addresses. That used to be
             * silent; fail loudly instead of shipping a wrong image. */
            if (g_config.enable_reloc_data) {
                /* --reloc-data: instead of refusing the link, place each
                 * object's data after the previous one and rewrite the marked
                 * addresses.  The windows recorded in g_ld_ram are updated to
                 * the new bases, so the overlap check below still runs and now
                 * passes on genuine layout, not on a bypass. */
                if (ld_relocate_data(out_buf, out_len) != 0) return ARK_ERR_LINK;
                /* Cross-object globals need the window layout computed just
                 * above, hence the second pass. */
                if (ld_resolve_data_syms(out_buf, out_len) != 0)
                    return ARK_ERR_LINK;
            } else {
                /* An object that names a global it does not define needs the
                 * cross-object resolver; without --reloc-data there is none,
                 * and the site still holds movw/movt #0. */
                int k, hits = 0;
                for (k = 0; k < g_ld_reloc_count; k++)
                    if (g_ld_relocs[k].type == ARM_RELOC_DATA_SYM) hits++;
                if (hits > 0) {
                    char b1[12];
                    diag_tool(DIAG_SEV_ERROR, g_ld_image,
                              "%s reference(s) to globals defined in another "
                              "object need --reloc-data, which is off; they "
                              "would run with address 0",
                              diag_num(b1, hits), 0,0,0,0,0);
                    return ARK_ERR_LINK;
                }
            }
            {
                int obj_a, obj_b;
                for (obj_a = 0; obj_a < LD_MAX_OBJS; obj_a++) {
                    if (!g_ld_ram[obj_a].have_start || !g_ld_ram[obj_a].have_end)
                        continue;
                    for (obj_b = obj_a + 1; obj_b < LD_MAX_OBJS; obj_b++) {
                        unsigned lo, hi;
                        if (!g_ld_ram[obj_b].have_start || !g_ld_ram[obj_b].have_end)
                            continue;
                        lo = g_ld_ram[obj_a].start > g_ld_ram[obj_b].start ?
                             g_ld_ram[obj_a].start : g_ld_ram[obj_b].start;
                        hi = g_ld_ram[obj_a].end < g_ld_ram[obj_b].end ?
                             g_ld_ram[obj_a].end : g_ld_ram[obj_b].end;
                        if (lo < hi) {
                            char b1[12], b2[12], b3[12], b4[12], b5[12], b6[12];
                            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                      "SRAM overlap between objects #%s and #%s: "
                                      "both place .data/.bss in %s..%s; the "
                                      "overlapping range is %s..%s",
                                      diag_num(b1, obj_a), diag_num(b2, obj_b),
                                      ld_hex(b3, g_ld_ram[obj_a].start),
                                      ld_hex(b4, g_ld_ram[obj_a].end),
                                      ld_hex(b5, lo), ld_hex(b6, hi));
                            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                      "-link does not relocate data sections, so "
                                      "globals from different objects would "
                                      "silently share one address; link a single "
                                      "object or merge the translation units",
                                      0,0,0,0,0,0);
                            return ARK_ERR_LINK;
                        }
                    }
                }
            }
            /* === Scatter-aware linking: fill the hole, never shift ===
             * If a scatter file (.sct or .ld) is provided, parse it to derive
             * flash_base, the RW window and initial_sp.
             *
             * arkc bakes absolute addresses into the instruction stream
             * (movw/movt pairs and literal slots); only external symbols become
             * relocations.  Prepending a 0x400-byte table and shifting the
             * image therefore moved the code but not the constants baked into
             * it: every string literal stayed 0x400 too low.  Measured, not
             * guessed -- "ARKMAKE: link ok" sat at payload +0xA1E while the
             * code held 0x08000000, and the app loaded, printed nothing and
             * exited.
             *
             * The fix is to stop moving anything: the object linked first is
             * compiled with --vector-table, so it reserves a 0x400-byte hole at
             * the front and bases its own addresses at base+0x400.  The linker
             * writes the table INTO that hole.  Code does not move, so every
             * baked address stays correct.
             *
             * That is also why every object of a multi-object link is compiled
             * against its own base (see cc_pack in the Ark RTOS port): with
             * baked addresses, an object's base is not something the linker can
             * choose afterwards. */
            {
                unsigned flash_base = 0x08000000u;
                unsigned initial_sp = 0x20020000u;
                unsigned ram_lo = 0x20000000u;
                unsigned ram_hi = 0u;
                int have_ram_win = 0;
#if ARKCC_FEATURE_SCATTER
                {
                    ScatterDesc ld_scatter;
                    ld_scatter.load_regions = 0;
                    ld_scatter.error_count = 0;
                    if (g_config.scatter_file && g_config.scatter_file[0] &&
                        scatter_parse_file(g_config.scatter_file, &ld_scatter) == 0) {
                        flash_base = scatter_get_flash_base(&ld_scatter);
                        {   ScatterExecRegion *er_rw = scatter_find_er_by_attr(&ld_scatter, SCATTER_ATTR_RW);
                            if (er_rw && er_rw->size > 0) {
                                initial_sp = er_rw->load_addr + er_rw->size;
                                ram_lo = er_rw->load_addr;
                                ram_hi = initial_sp;
                                have_ram_win = 1;
                            }
                        }
                        scatter_free(&ld_scatter);
                    } else if (g_config.linker_script && g_config.linker_script[0] &&
                               linker_script_parse_file(g_config.linker_script, &ld_scatter) == 0) {
                        flash_base = scatter_get_flash_base(&ld_scatter);
                        {   ScatterExecRegion *er_rw = scatter_find_er_by_attr(&ld_scatter, SCATTER_ATTR_RW);
                            if (er_rw && er_rw->size > 0) {
                                initial_sp = er_rw->load_addr + er_rw->size;
                                ram_lo = er_rw->load_addr;
                                ram_hi = initial_sp;
                                have_ram_win = 1;
                            }
                        }
                        scatter_free(&ld_scatter);
                    }
                }
#endif

                /* Every absolute .data/.bss address is baked into the object's
                 * instruction stream when it is compiled, so an object is only
                 * correct when the base it was compiled against IS the base the
                 * scatter puts RW at.  The linker cannot move those addresses
                 * unless the object carries --reloc-data sites, and it cannot
                 * invent them.  Until now this situation was silent as long as
                 * only one object declared RAM (the overlap check below needs
                 * two): an object compiled without --scatter keeps the default
                 * 0x20000000 window, the link moves nothing, and the image dies
                 * on the first global write -- measured on the H743, CFSR=0x82
                 * (DACCVIOL) with MMFAR=0x20000000 for a scatter whose ER_IRAM1
                 * is 0x24072000.  Check the base instead of shipping that.
                 *
                 * Only two shapes are errors:
                 *   - the window starts below the scatter's RW base (it can
                 *     never be inside the region), or
                 *   - the window is still the compiler's default 0x20000000
                 *     while the scatter puts RW somewhere else (that is exactly
                 *     "compiled without --scatter").
                 * A window above the first RW region is left alone on purpose:
                 * a scatter may put .bss in a second region (+ZI after +RW),
                 * which is legitimate and must not be rejected here.
                 */
                if (have_ram_win) {
                    int b, first = -1;
                    for (b = 0; b < LD_MAX_OBJS; b++) {
                        if (!g_ld_ram[b].have_start || !g_ld_ram[b].have_end) continue;
                        if (g_ld_ram[b].end <= g_ld_ram[b].start) continue;
                        first = b;
                        break;
                    }
                    if (first >= 0 &&
                        ((g_ld_ram[first].start < ram_lo) ||
                         ((g_ld_ram[first].start == 0x20000000u) &&
                          (ram_lo != 0x20000000u)))) {
                        char gb1[12], gb2[12], gb3[12];
                        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                  "object #%s puts .data/.bss at %s but the scatter "
                                  "file puts RW at %s: those addresses are baked "
                                  "into its code, so the image would run with "
                                  "stale ones. Recompile every object with "
                                  "--scatter <the same file> and relink (add "
                                  "--reloc-data when more than one object "
                                  "declares RAM)",
                                  diag_num(gb1, first),
                                  ld_hex(gb2, g_ld_ram[first].start),
                                  ld_hex(gb3, ram_lo), 0, 0, 0);
                        return ARK_ERR_LINK;
                    }
                }
                if (g_config.enable_reloc_data && g_ld_data_top != 0 &&
                    g_ld_data_top > initial_sp) {
                    char b1[12], b2[12];
                    diag_tool(DIAG_SEV_ERROR, g_ld_image,
                              "relocated .data/.bss ends at %s but the initial "
                              "stack pointer is %s: the link set needs more SRAM "
                              "than the scatter layout provides",
                              ld_hex(b1, g_ld_data_top), ld_hex(b2, initial_sp),
                              0,0,0,0);
                    return ARK_ERR_LINK;
                }
                /* --vector-table: the first object reserved 0x400 for us, so
                 * write the table there.  0x400 is the size codegen reserves,
                 * and the hole must still be untouched: if anything but zero
                 * sits there, the first object was built without the flag and
                 * the table would land on top of somebody's code. */
                if ((ld_find_global("Reset_Handler") >= 0) && (opts->vector_table)) {
                    int vt_size = LD_VECTOR_TABLE_ENTRIES * 4;
                    int hole_ok = (out_len >= vt_size);
                    int hk;
                    for (hk = 0; hole_ok && (hk < vt_size); hk++) {
                        if (out_buf[hk] != 0) hole_ok = 0;
                    }
                    if (!hole_ok) {
                        char b1[12], b2[12];
                        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                  "the first %s bytes of the linked image are not a "
                                  "free vector-table hole (image is %s bytes): link "
                                  "an object built with --vector-table first, or "
                                  "drop --vector-table",
                                  diag_num(b1, vt_size), diag_num(b2, out_len), 0,0,0,0);
                        return ARK_ERR_LINK;
                    }
                    ld_build_vector_table(out_buf, flash_base, initial_sp);
                    {
                        int rc = ld_init_trampoline(out_buf, &out_len,
                                                    flash_base, opts->verbose);
                        if (rc != 0) return rc;
                    }
                    if (opts->verbose) {
                        ark_log("[link] vector table written into the %d-byte hole "
                                "the first object reserved (SP=0x%08X, entry=0x%08X)\n",
                                vt_size,
                                (unsigned)rd_le32((const unsigned char *)out_buf),
                                (unsigned)(rd_le32((const unsigned char *)out_buf + 4) & ~1u));
                    }
                }
                /* No --vector-table: the image must already carry a usable table
                 * (that is what a single object built with the flag does).  Check
                 * it instead of trusting it. */
                if ((ld_find_global("Reset_Handler") >= 0) && (!opts->vector_table)) {
                    unsigned sp_w = (out_len >= 4) ?
                        (unsigned)rd_le32((const unsigned char *)out_buf) : 0u;
                    unsigned en_w = (out_len >= 8) ?
                        (unsigned)rd_le32((const unsigned char *)out_buf + 4) : 0u;
                    unsigned en_a = en_w & ~1u;
                    int why = 0;
                    if (!have_ram_win) {
                        /* No scatter: the only bound left is the default initial
                         * SP the encoder assumes, so check 0x20000000..that
                         * instead of inventing a window. */
                        ram_lo = 0x20000000u;
                        ram_hi = initial_sp;
                    }
                    if ((out_len < 8) || ((en_w & 1u) == 0u)) {
                        why = 1;    /* no Thumb entry word at all */
                    } else if ((en_a < flash_base) ||
                               ((en_a - flash_base) >= (unsigned)out_len)) {
                        why = 2;    /* entry outside the image */
                    } else if ((sp_w < ram_lo) || (sp_w > ram_hi)) {
                        why = 3;    /* stack pointer outside the RW window */
                    }
                    if (why != 0) {
                        char b1[12], b2[12], b3[12], b4[12], b5[12];
                        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                  "the linked image carries no usable vector table "
                                  "(SP=%s entry=%s; flash %s+%s, RAM from %s): "
                                  "compile the object that defines Reset_Handler "
                                  "with --vector-table, then relink",
                                  ld_hex(b1, sp_w), ld_hex(b2, en_w),
                                  ld_hex(b3, flash_base), diag_num(b4, out_len),
                                  ld_hex(b5, ram_lo), 0);
                        return ARK_ERR_LINK;
                    }
                    if (opts->verbose) {
                        ark_log("[link] objects carry the vector table: SP=0x%08X, "
                                "entry=0x%08X (flash base 0x%08X)\n",
                                sp_w, en_a, flash_base);
                    }
                    /* The trampoline is shared with the --vector-table path;
                     * see ld_init_trampoline() for why a baked-in call cannot
                     * reach every object's init body. */
                    {
                        int rc = ld_init_trampoline(out_buf, &out_len,
                                                    flash_base, opts->verbose);
                        if (rc != 0) return rc;
                    }
                    if (opts->verbose) {
                        int ri = ld_find_global("Reset_Handler");
                        if (ri >= 0)
                            ark_log("  Reset     = 0x%08X\n",
                                    flash_base + (unsigned)g_ld_syms[ri].offset);
                    }
                }
                /* Startup convention: a hand-written or generated Reset_Handler
                 * calls __arkcc_init_globals unconditionally. The body, however,
                 * is only emitted by a translation unit that owns .data/.bss, so a
                 * link whose objects have no RAM at all would stop on an unresolved
                 * symbol that means "nothing to initialise". Define it as a
                 * one-instruction stub in that case. An object that *does* declare
                 * RAM but comes without an init body is a compiler inconsistency:
                 * refuse instead of skipping its initialisation. */
                if (ld_find_global("__arkcc_init_globals") < 0) {
                    int referenced = 0;
                    int k;
                    for (k = 0; k < g_ld_reloc_count; k++) {
                        if (ark_streq(g_ld_relocs[k].name, "__arkcc_init_globals")) {
                            referenced = 1;
                            break;
                        }
                    }
                    if (referenced) {
                        for (k = 0; k < LD_MAX_OBJS; k++) {
                            if (g_ld_ram[k].have_start && g_ld_ram[k].have_end &&
                                g_ld_ram[k].start < g_ld_ram[k].end) {
                                char b1[12];
                                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                          "object #%s declares .data/.bss but carries "
                                          "no __arkcc_init_globals body; its globals "
                                          "would never be initialised - recompile it "
                                          "with the same arkc that built the link",
                                          diag_num(b1, k), 0,0,0,0,0);
                                return ARK_ERR_LINK;
                            }
                        }
                        if (out_len + 2 > LD_BUF_SIZE) {
                            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                      "no room for the __arkcc_init_globals stub; "
                                      "raise ARK_LINK_BUF_SIZE", 0,0,0,0,0,0);
                            return ARK_ERR_IO;
                        }
                        out_buf[out_len++] = 0x70;   /* BX lr - nothing to initialise */
                        out_buf[out_len++] = 0x47;
                        ld_add_sym("__arkcc_init_globals", out_len - 2, 0);
                    }
                }

                /* --reloc-data: chain every object's __arkcc_init_globals.
                 *
                 * Each object that owns .data/.bss emits its own init body, but all
                 * of them carry the same symbol name, so ld_add_sym keeps the first
                 * and the others would never run - the second object's globals would
                 * stay uninitialised while the link still reported success.  Emit a
                 * chain at the end of the image that calls each body in object order
                 * and then falls through into the one the symbol names, and point
                 * the symbol at the chain.  Nothing already placed moves: the chain
                 * is appended after the last object.
                 */
                if (g_config.enable_reloc_data) {
                    int nb = 0, b;
                    int idx = ld_find_global("__arkcc_init_globals");
                    for (b = 0; b < LD_MAX_OBJS; b++)
                        if (g_ld_init_body[b] >= 0) nb++;
                    if (idx >= 0 && nb > 1) {
                        int chain, t;
                        if ((out_len & 3) != 0) {
                            if (out_len + 2 > LD_BUF_SIZE) {
                                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                          "no room for the init chain; raise "
                                          "ARK_LINK_BUF_SIZE", 0,0,0,0,0,0);
                                return ARK_ERR_IO;
                            }
                            out_buf[out_len++] = 0xBF;   /* NOP (align to 4) */
                            out_buf[out_len++] = 0x00;
                        }
                        if (out_len + 4 * (nb + 1) + 4 > LD_BUF_SIZE) {
                            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                      "no room for the init chain; raise "
                                      "ARK_LINK_BUF_SIZE", 0,0,0,0,0,0);
                            return ARK_ERR_IO;
                        }
                        chain = out_len;
                        /* PUSH {lr} first: every body clobbers lr, so chaining by
                         * tail-jumping from one body into the next makes the chain
                         * return into itself (measured: an endless bss loop).  With
                         * lr saved once here, each body returns to the next BL and
                         * the final POP {pc} hands control back to Reset_Handler. */
                        out_buf[out_len++] = 0x00;   /* PUSH {lr} = 0xB500 */
                        out_buf[out_len++] = 0xB5;
                        for (b = 0; b < LD_MAX_OBJS; b++) {
                            if (g_ld_init_body[b] < 0) continue;
                            t = out_len;
                            /* BL T1 placeholder; ld_patch_ref fills both halves. */
                            out_buf[t]     = 0xF0;
                            out_buf[t + 1] = 0x00;
                            out_buf[t + 2] = 0xD0;
                            out_buf[t + 3] = 0x00;
                            out_len += 4;
                            ld_patch_ref(out_buf, out_len, t, g_ld_init_body[b], 1);
                        }
                        out_buf[out_len++] = 0x00;   /* POP {pc} = 0xBD00 */
                        out_buf[out_len++] = 0xBD;
                        g_ld_syms[idx].offset = chain;
                        if (opts->verbose)
                            ark_log("[link] note: %d objects own .data/.bss; "
                                    "__arkcc_init_globals now runs all %d bodies "
                                    "(chain at +0x%X)\n", nb, nb, chain);
                    }
                }

                /* --reloc-text: the scatter file has now told us where the
                 * image lands, so the absolute addresses each object baked in
                 * can be corrected.  This has to happen after the vector table
                 * is laid into its hole (it is written at flash_base, which is
                 * exactly the base the correction is measured from) and before
                 * anything else is written. */
                if (g_config.enable_reloc_text) {
                    if (ld_relocate_text(out_buf, out_len, flash_base) != 0) {
                        return ARK_ERR_LINK;
                    }
                } else {
                    /* The switches are OFF by default and the "old" addresses
                     * are a documented fallback, so this cannot be an error.
                     * It still must be said out loud: an object that was
                     * assembled for a base it no longer sits at keeps every
                     * MOVW/MOVT pair it baked for its own labels (a string
                     * literal, a function-pointer constant) pointing at the
                     * old place.  Object #0 is the only one whose base does
                     * not move; every later object is suspect.  Measured:
                     * `const char *a = "abc"; return a[0] - 80;` linked as
                     * two objects without --reloc-text returns -22 instead of
                     * 17, with no other diagnostic.  RV32 references are all
                     * PC-relative, so the warning does not apply there. */
                    int moved_no_base = 0;
                    int wi;
                    if (!ld_isa_rv32) {
                        for (wi = 1; wi < opts->link_input_count && wi < LD_MAX_OBJS; wi++) {
                            if (g_ld_code_base[wi] != 0 && !g_ld_have_text_base[wi])
                                moved_no_base++;
                        }
                    }
                    if (moved_no_base > 0) {
                        char b1[12];
                        ark_log("[link] warning: %s object(s) are placed at a "
                                "different address than they were compiled for "
                                "and carry no --reloc-text sites, so the linker "
                                "cannot check the absolute addresses baked into "
                                "them (a string literal, a function-pointer "
                                "constant); a stale one still points at the old "
                                "location. If the objects were compiled with the "
                                "same --scatter the link uses, their addresses "
                                "are already right and this warning is harmless. "
                                "Pass --reloc-text to every compile and to the "
                                "link (MANUAL 5.8).\n",
                                diag_num(b1, moved_no_base));
                    }
                }
            }
            /* Resolve cross-object relocations via find_global (strong > weak).
             * Any reference left unresolved aborts the link below: an image
             * whose references point at the wrong address still loads and still
             * runs, it just jumps somewhere else - the worst shape of "it
             * worked". Measured on the board: a mini app that forgot to define
             * its entry symbol used to link "successfully", run all four pack
             * passes, and then fail in the packing stage with an unrelated -33,
             * so the output never named the actual cause (a missing symbol). */
            {
                int ri;
                int unresolved = 0;
                for (ri = 0; ri < g_ld_reloc_count; ri++) {
                    int idx;
                    if (g_ld_relocs[ri].type == 6 ||
                        g_ld_relocs[ri].type == 12 ||
                        g_ld_relocs[ri].type == ARM_RELOC_DATA_SYM)
                        continue;  /* .arkdata / .arktext / .arkdatasym site:
                        * already patched
                        * already handled by ld_relocate_data; it names no
                        * symbol, so treating it as an unresolved reference
                        * would fail the link on a valid image. */
                    idx = ld_find_global(g_ld_relocs[ri].name);
                    if (idx >= 0 && (g_ld_relocs[ri].type == RV_RELOC_AUIPC ||
                                     g_ld_relocs[ri].type == RV_RELOC_ABS32)) {
#if ARKCC_BACKEND_RISCV32
                        /* riscv32: the site carries an instruction pair (or an
                         * address word), and the patch is computed from where
                         * it actually landed.  A site that does not hold that
                         * pattern means the object disagrees with its own
                         * relocation table, so nothing gets written. */
                        if (rv_patch_reloc(out_buf, out_len, g_ld_relocs[ri].offset,
                                           g_ld_syms[idx].offset,
                                           g_ld_relocs[ri].type,
                                           0x08000000u) != 0) {
                            char b1[12], b2[12];
                            diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                      "the riscv32 relocation at offset %s for '%s' "
                                      "does not hold the instruction pair it "
                                      "describes, or its displacement does not fit; "
                                      "no image was written",
                                      diag_num(b1, g_ld_relocs[ri].offset),
                                      g_ld_relocs[ri].name, 0,0,0,0);
                            unresolved++;
                        }
#else
                        /* This build has no riscv32 backend (the STM32 profiles
                         * trim it), so there is no patcher for these types.
                         * Feeding them to the ARM one would write Thumb
                         * encodings into a RISC-V object and exit 0. */
                        char b1[12];
                        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                  "this build has no riscv32 backend, so the "
                                  "riscv32 relocation at offset %s for '%s' "
                                  "cannot be applied; no image was written",
                                  diag_num(b1, g_ld_relocs[ri].offset),
                                  g_ld_relocs[ri].name, 0,0,0,0);
                        unresolved++;
#endif /* ARKCC_BACKEND_RISCV32 */
                    } else if (idx >= 0) {
                        int target = g_ld_syms[idx].offset;
                        /* Type 6/12/15 are image offsets already mapped by
                         * ld_relocate_data, type 5 is a displacement (the base
                         * cancels), and the ARM/Thumb branch types are all
                         * relative.  Only a stored 32-bit address needs the
                         * base added back. */
                        if (is_x64_link && (g_ld_relocs[ri].type == 4 ||
                                            g_ld_relocs[ri].type == 8))
                            target += (int)X86_IMAGE_BASE;
                        ld_patch_ref(out_buf, out_len, g_ld_relocs[ri].offset,
                                     target, g_ld_relocs[ri].type);
                    }
                    else {
                        diag_tool(DIAG_SEV_ERROR, g_ld_image,
                                  "unresolved symbol %sq", g_ld_relocs[ri].name,
                                  0,0,0,0,0);
                        unresolved++;
                    }
                }
                if (unresolved > 0)
                    return ARK_ERR_LINK;
            }
            if (ld_table_overflow > 0) {
                char b1[12], b2[12];
                diag_tool(DIAG_SEV_ERROR, g_ld_image,
                          "%s symbol/relocation entries did not fit (limit %s); "
                          "the image would be missing code or references, so "
                          "nothing was written - raise ARK_LINK_MAX_SYMS / "
                          "ARK_LINK_MAX_RELOCS and relink",
                          diag_num(b1, ld_table_overflow),
                          diag_num(b2, ARK_LINK_MAX_SYMS), 0,0,0,0);
                return ARK_ERR_LINK;
            }
            if (fs_write_file(out_path, out_buf, out_len) != out_len) {
                diag_tool(DIAG_SEV_ERROR, out_path, "cannot write link output file", 0,0,0,0,0,0);
                return ARK_ERR_IO;
            }
            if (opts->verbose) ark_log("[arkcc] linked %d objects -> %s (%d bytes, %d syms, "
                                       "%d relocs)\n",
                                       opts->link_input_count, out_path, out_len,
                                       g_ld_sym_count, g_ld_reloc_count);
            return ARK_OK;
        } else {
            /* Text concatenation (C backend) */
            for (li = 0; li < opts->link_input_count; li++) {
                int n = fs_read_file(opts->link_inputs[li], buf, LD_BUF_SIZE);
                int rem;
                const char *p;
                if (n < 0) {
                    diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                              "cannot read object file", 0,0,0,0,0,0);
                    return ARK_ERR_IO;
                }
                {
                    /* Same guard as the binary path: a truncated text object
                     * would be concatenated as if it were complete. */
                    char b1[12], b2[12];
                    int fsz = fs_file_size(opts->link_inputs[li]);
                    if (fsz < 0 || fsz > n) {
                        diag_tool(DIAG_SEV_ERROR, opts->link_inputs[li],
                                  "object file is %s bytes but only %s could be "
                                  "read; raise ARK_LINK_BUF_SIZE and relink",
                                  diag_num(b1, fsz), diag_num(b2, n), 0,0,0,0);
                        return ARK_ERR_IO;
                    }
                }
                p = buf;
                rem = n;
                if (rem >= 7 && p[0] == 'A' && p[1] == 'R' && p[2] == 'K' &&
                    p[3] == 'O' && p[4] == 'B' && p[5] == 'J' && p[6] == '\n') {
                    p += 7; rem -= 7;
                }
                if (li > 0) {
                    while (rem > 0 && (*p == '\n' || *p == '\r')) { p++; rem--; }
                }
                if (out_len + rem + 1 > LD_BUF_SIZE) {
                    char b1[12], b2[12], b3[12];
                    diag_tool(DIAG_SEV_ERROR, g_ld_image,
                              "link output too large: %s bytes already concatenated + "
                              "%s more does not fit the %s-byte ARK_LINK_BUF_SIZE",
                              diag_num(b1, out_len), diag_num(b2, rem + 1),
                              diag_num(b3, LD_BUF_SIZE), 0,0,0);
                    return ARK_ERR_IO;
                }
                { int k; for (k = 0; k < rem; k++) out_buf[out_len++] = (unsigned char)p[k]; }
                out_buf[out_len++] = '\n';
            }
            if (fs_write_file(out_path, out_buf, out_len) != out_len) {
                diag_tool(DIAG_SEV_ERROR, out_path, "cannot write link output file", 0,0,0,0,0,0);
                return ARK_ERR_IO;
            }
            if (opts->verbose) ark_log("[arkcc] linked %d objects -> %s\n", opts->link_input_count, out_path);
            return ARK_OK;
        }
#else
        diag_tool(DIAG_SEV_ERROR, "xhccn", "object linking is not compiled into this application", 0,0,0,0,0,0);
        return ARK_ERR_ARG;
#endif /* !defined(XHCC) || XH_WITH_LINKER */
    }

    if (!opts->input_path) return ARK_ERR_ARG;

    /* Detect assembly input (.s / .S / .asm / .ASM): hand it straight to the
     * backend assembler and skip the whole frontend pipeline
     * (preproc -> lex -> parse -> sema -> irgen). */
    if (is_asm_input(opts->input_path)) return compile_assembly_input(opts);

    /* Bug M2: latch ARKCC_DUMP_SYMS into the ARM backend debug flag once at
     * startup so g_arm_dump_syms is actually populated. Previously the flag
     * was dead code on host (the backend checked getenv() inline at the point
     * of use) and was never set on either profile. No-op on STM32 (getenv
     * unavailable under semihosting; flag set via UART there). */
    arm_dump_syms_init();
    mem_pool_reset();
    {
        int frc = ark_frontend_unit(opts, 0, &ir, &be);
        if (frc != ARK_OK) return frc;
        if (!ir) return ARK_OK;   /* -E / -MMD already wrote their output */
    }
    return ark_emit_program(opts, ir, be);
}

#ifdef XHCC
/* Portable stage envelope: XHIR, protocol version 1, canonical target id,
 * pointer bytes, long bytes; followed by the independently versioned ARKIR.
 * Reject a cross-target request before allocating or emitting machine code. */
static void xh_stage_u32(unsigned char*p,unsigned v){p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);p[2]=(unsigned char)(v>>16);p[3]=(unsigned char)(v>>24);}
static unsigned xh_stage_rd(const unsigned char*p){return(unsigned)p[0]|((unsigned)p[1]<<8)|((unsigned)p[2]<<16)|((unsigned)p[3]<<24);}
static unsigned xh_stage_abi(const ArkBackend*be){return(unsigned)be->abi|((unsigned)(g_config.enable_fpu_hw!=0)<<8);}
static int xh_target_id(const ArkBackend *be){return ark_streq(be->name,"arm")?1:ark_streq(be->name,"riscv32")?2:ark_streq(be->name,"x86")?3:ark_streq(be->name,"x86_64")?4:ark_streq(be->name,"c")?5:0;}
static int xh_frontend_to_ir_impl(const ArkOptions *opts,const char *ir_path);
int xh_frontend_to_ir(const ArkOptions *opts,const char *ir_path){
    int rc;
    if(xh_dependencies_active())return ARK_ERR_ARG;
    xh_dependencies_begin();
    rc=xh_frontend_to_ir_impl(opts,ir_path);
    return xh_dependencies_finish(rc);
}
static int xh_frontend_to_ir_impl(const ArkOptions *opts,const char *ir_path){
    IrProgram *ir=0;const ArkBackend *be=0;unsigned char *buf;int rc,n,cap=ARK_OBJ_BUF_SIZE;
    if(!opts||!ir_path)return ARK_ERR_ARG;mem_pool_reset();rc=ark_frontend_unit(opts,0,&ir,&be);if(rc!=ARK_OK||!ir)return rc;
    buf=mem_pool_alloc(cap);if(!buf)return ARK_ERR_IRGEN;
    buf[0]='X';buf[1]='H';buf[2]='I';buf[3]='R';xh_stage_u32(buf+4,1);xh_stage_u32(buf+8,(unsigned)xh_target_id(be));xh_stage_u32(buf+12,(unsigned)be->pointer_size);xh_stage_u32(buf+16,(unsigned)(ark_streq(be->name,"x86_64")?8:4));xh_stage_u32(buf+20,xh_stage_abi(be));xh_stage_u32(buf+24,1);xh_stage_u32(buf+28,xh_request_fingerprint());
    n=ir_serialize(ir,buf+32,cap-32,ir_path);if(n<0)return ARK_ERR_IRGEN;return write_binary(ir_path,buf,n+32);
}
int xh_backend_from_ir(const ArkOptions *opts,const char *ir_path){
    const ArkBackend *be;unsigned char *buf;IrProgram *ir;int size,n;
    if(!opts||!ir_path)return ARK_ERR_ARG;
#if ARKCC_BACKEND_X86_64
    g_xhcc_use_sysv_abi_plan=opts->use_sysv_abi_plan;
#endif
    be=opts->target?ark_backend_find(opts->target):ark_backend_default();if(!be)return ARK_ERR_ARG;
    size=fs_file_size(ir_path);if(size<48||size>ARK_OBJ_BUF_SIZE){diag_tool(DIAG_SEV_ERROR,ir_path,"invalid or oversized stage IR file",0,0,0,0,0,0);return ARK_ERR_IRGEN;}
    mem_pool_reset();buf=mem_pool_alloc(size+1);if(!buf)return ARK_ERR_IRGEN;n=fs_read_file(ir_path,(char*)buf,size+1);
    if(n!=size||buf[0]!='X'||buf[1]!='H'||buf[2]!='I'||buf[3]!='R'||xh_stage_rd(buf+4)!=1||xh_stage_rd(buf+8)!=(unsigned)xh_target_id(be)||xh_stage_rd(buf+12)!=(unsigned)be->pointer_size||xh_stage_rd(buf+16)!=(unsigned)(ark_streq(be->name,"x86_64")?8:4)||xh_stage_rd(buf+20)!=xh_stage_abi(be)||xh_stage_rd(buf+24)!=1||xh_stage_rd(buf+28)!=xh_request_fingerprint()){
        diag_tool(DIAG_SEV_ERROR,ir_path,"stage IR protocol, target or data-model mismatch",0,0,0,0,0,0);return ARK_ERR_IRGEN;
    }
    type_set_ptr_size(be->pointer_size);type_set_long_size((int)xh_stage_rd(buf+16));
    {extern int g_xhcc_elf_mode,g_xhcc_listing_mode;g_xhcc_elf_mode=!opts->private_object;g_xhcc_listing_mode=opts->emit_asm;}
#if ARKCC_BACKEND_ARM
    arm_set_target_features(0,0);
#endif
    g_arm_fpu_dp=0;if(opts->cpu&&ark_streq(be->name,"arm")){const CpuInfo*cpu=cpu_lookup(opts->cpu);if(!cpu)return ARK_ERR_ARG;
#if ARKCC_BACKEND_ARM
    arm_set_target_features(cpu,!opts->private_object);
#endif
    g_arm_fpu_dp=cpu->has_fpu_dp;if(!cpu->has_fpu)g_config.enable_fpu_hw=0;}if(g_config.fpu_type&&ark_streq(g_config.fpu_type,"fpv5-sp-d16"))g_arm_fpu_dp=0;
    ir=ir_deserialize(buf+32,size-32,ir_path);if(!ir)return ARK_ERR_IRGEN;
    /* Configuration is supplied by the request adapter; deserialization and
     * emission intentionally never call preprocessing, parsing or pipelines. */
    return ark_emit_program(opts,ir,be);
}
#endif

/* ------------------------------------------------------------------ */
/* Backend emit + assemble + write                                     */
/* ------------------------------------------------------------------ */

/* Code generation, assembly and output for a finished IR program.
 *
 * Lifted out of ark_compile() unchanged for the same reason
 * ark_frontend_unit() was: --ipo produces one program from several files and
 * must then write it out exactly the way a one-file compile does, including
 * every refusal below (unresolved symbol in a raw image, scatter parse error,
 * object vs image vs -S).  A second copy of this logic would be a second set
 * of answers to "what does this build write", and the two would drift.
 *
 * `ir` and `be` come from ark_frontend_unit(); the memory pool is untouched
 * here. */
static int emit_program_inner(const ArkOptions *opts, IrProgram *ir, const ArkBackend *be)
{
    int asm_len;
    int code_size;
#ifdef XHCC
    {
        int fi;
        for(fi=0;fi<ir->argbytes_count;fi++){
            if((ir->argbytes[fi]&IR_ARG_BYVALUE_ADDRESS) && (!opts->use_sysv_abi_plan||!ark_streq(be->name,"x86_64"))){
                diag_tool(DIAG_SEV_ERROR,opts->input_path,"by-value address arguments require verified AMD64 ABI-plan use mode",0,0,0,0,0,0);
                return ARK_ERR_CODEGEN;
            }
        }
        for(fi=0;fi<ir->func_count;fi++){
            int ii;
            for(ii=0;ii<ir->funcs[fi]->code_count;ii++){
                IrInst *instruction=&ir->funcs[fi]->code[ii];
                if(instruction->op==IR_LOAD_IDX && (instruction->aux&IR_AUX_AGGREGATE_EXACT) &&
                   (!opts->use_sysv_abi_plan || !ark_streq(be->name,"x86_64") || instruction->val<1 || instruction->val>8)){
                    diag_tool(DIAG_SEV_ERROR,opts->input_path,"exact aggregate loads require verified AMD64 ABI-plan use mode",0,0,0,0,0,0);
                    return ARK_ERR_CODEGEN;
                }
            }
        }
    }
#endif

    /* --vector-table is a property of code generation, and this function is
     * the one place every path to code generation passes through: a single
     * file, --ipo, and -link --lto.  ark_frontend_unit() also sets it (the
     * scatter validation there needs it), but --lto never runs a front-end
     * unit, so without this line the option was silently dropped on that
     * path: the image started with code where the vector table belonged, and
     * the emulator answered "reset vector has no Thumb bit". */
    g_arm_vt_reserve = (opts->vector_table != 0) ? 1 : 0;
    /* Unused static inline functions are not part of this unit's program (C99
     * 6.7.4p6), so they are removed before any code generation sees them: a
     * header helper nothing calls must not be able to fail the compile just
     * because its body names an object this unit only declares.  Every path to
     * code generation goes through here, so -S, -c, --ipo and -link --lto all
     * get the same program. */
    {
        int dropped = ir_drop_unused_inline(ir);
        if (dropped > 0 && opts->verbose) {
            ark_log("[arkcc] dropped %d unused static inline function(s)\n", dropped);
        }
    }


    /* The ARM backend loads the scatter file lazily, at the start of its own
     * code generation (it only sees g_config, never ArkOptions).  When that
     * parse fails it used to leave every base at the built-in
     * 0x08000000 / 0x20020000 and carry on -- the image linked to addresses
     * the caller never asked for, and nothing in the output said so.  Refuse
     * to emit an image from a codegen run that reported an error: the caller
     * asked for a layout, and the only honest outcomes are "placed per the
     * file" or "failed". */
    {
        int diag_before_codegen = diag_errors();
        memory_phase_begin(opts, "emit");
        asm_len = be->emit_asm(ir, g_asm, ARK_ASM_BUF_SIZE);
        memory_phase_end(opts, "emit");
        if (asm_len < 0) {
            /* Every backend returns -1 when the whole program does not
             * fit the buffer instead of handing back the prefix: a cut
             * text used to reach the assembler, which answered with a
             * nonsense mnemonic ("unknown mnemonic P") and left the
             * reader hunting a frontend bug.  Name the real knob. */
            if (diag_errors() == diag_before_codegen) {
                char b1[12];
                diag_tool(DIAG_SEV_ERROR, opts->input_path,
                          "the %s backend's output is larger than the "
                          "%s-byte assembly buffer (ARK_ASM_BUF_SIZE); "
                          "rebuild with a bigger buffer -- nothing was "
                          "written, because the text would have been cut "
                          "mid-instruction",
                          be->name, diag_num(b1, ARK_ASM_BUF_SIZE),
                          0,0,0,0);
            }
            return ARK_ERR_CODEGEN;
        }
        if (diag_errors() > diag_before_codegen) {
            if (g_config.scatter_file && g_config.scatter_file[0]) {
                /* Factual, no blame: this branch runs on ANY codegen error, and
                 * the old wording ("the requested layout ... could not be
                 * applied") pointed at the layout even when the layout was
                 * fine. Measured: a variadic definition refused by the ARM
                 * backend produced this line right after the real diagnostic,
                 * which sends the reader after a non-existent .sct problem. */
                diag_tool(DIAG_SEV_ERROR, opts->input_path,
                          "nothing was written: codegen stopped on an error "
                          "above, so the layout in %s was never applied "
                          "(there is no fallback to the built-in "
                          "0x08000000 / 0x20020000)",
                          g_config.scatter_file, 0,0,0,0,0);
            }
            return ARK_ERR_CODEGEN;
        }
    }
    g_asm[asm_len] = 0;

    /* -c mode: write an ARKOBJ2 object instead of a flat binary. */
    if (opts->compile_only) {
        /* --obj-ir appends the unit's IR after the symbol and relocation
         * tables, so it only means something for a backend that writes those
         * tables at all.  The c backend's "object" is the generated C text
         * with an empty table: -link --lto could never use it, and appending
         * a payload would just make an already unlinkable file bigger. */
        if (opts->obj_ir && !ark_streq(be->name, "arm") &&
            !ark_streq(be->name, "x86") && !ark_streq(be->name, "x86_64") &&
            !ark_streq(be->name, "riscv32")) {
            diag_tool(DIAG_SEV_ERROR, opts->input_path,
                      "--obj-ir needs an object backend (arm/x86/x86_64/riscv32): "
                      "the '%s' backend writes text, not a linkable object",
                      be->name, 0, 0, 0, 0, 0);
            return ARK_ERR_ARG;
        }
        int code_len = asm_len;
        if (ark_streq(be->name, "arm") || ark_streq(be->name, "x86") ||
            ark_streq(be->name, "x86_64") ||
            ark_streq(be->name, "riscv32")) {
            /* riscv32 used to fall through with code_len = asm_len, i.e. the
             * object body was the assembly text -- an "object" nothing could
             * link. It has a real assembler now, so the object carries the
             * machine code at the layout its -link path lays out. */
#if ARKCC_BACKEND_RISCV32
            g_rv_obj_mode = 1;
#ifdef XHCC
            {extern int g_rv_elf_mode;g_rv_elf_mode = !opts->private_object;}
#endif
#endif
#if ARKCC_BACKEND_X86_64
            g_x86_obj_mode = 1;
#endif
            memory_phase_begin(opts, "assemble");
            code_len = be->assemble(g_asm, g_code, ARK_CODE_BUF_SIZE);
            memory_phase_end(opts, "assemble");
            if (code_len < 0) {
                diag_tool(DIAG_SEV_ERROR, opts->input_path, "assembly failed", 0,0,0,0,0,0);
                return ARK_ERR_ASM;
            }
        }
        {
            /* The payload was serialised before the pipeline ran (see
             * ark_frontend_unit); here it is only copied out. */
            int plen = 0;
            const unsigned char *pdata = opts->obj_ir ? ir_stashed_payload(&plen) : 0;
#if ARKCC_FEATURE_OBJ_IR
            if (opts->obj_ir && !pdata) {
                diag_tool(DIAG_SEV_ERROR, opts->input_path,
                          "--obj-ir was requested but no IR payload was produced",
                          0,0,0,0,0,0);
                return ARK_ERR_IO;
            }
#endif
            int rc;
            memory_phase_begin(opts, "object");
            rc = write_ark_obj(be, opts, asm_len, code_len, pdata, plen);
            memory_phase_end(opts, "object");
            return rc;
        }
    }

    if (opts->emit_asm) {
        if (opts->output_path && !ark_streq(opts->output_path, "-") &&
            !ark_streq(opts->output_path, "nul") && !ark_streq(opts->output_path, "NUL")) {
            int rc = write_text(opts->output_path, g_asm);
            if (rc != ARK_OK) return rc;
        } else if (opts->output_path && (ark_streq(opts->output_path, "nul") || ark_streq(opts->output_path, "NUL"))) {
            /* Discard output */
        } else {
            /* Write to stdout (fs_write_file handles the "-" path) */
            if (fs_write_file("-", (const unsigned char *)g_asm, asm_len) != asm_len)
                return ARK_ERR_IO;
        }
#if ARKCC_FEATURE_SCATTER
        /* If the user supplied a scatter .sct or a GNU ld .ld file, emit the
         * converted counterpart next to the assembly output. This lets a user
         * feed arkcc an .sct and get a matching .ld for arm-none-eabi-ld, or
         * feed an .ld and get a .sct for armlink. The converted file name is
         * <output_without_ext>.ld or <output_without_ext>.sct respectively. */
        if (opts->scatter_file || opts->linker_script) {
            ScatterDesc sd;
            sd.load_regions = 0;
            sd.error_count = 0;
            if (opts->scatter_file &&
                scatter_parse_file(opts->scatter_file, &sd) == 0) {
                /* .sct -> .ld */
                static char ld_buf[8192] ARK_BUFFER_SECTION;
                int ln = scatter_to_ld_script(&sd, ld_buf, (int)sizeof(ld_buf) - 1);
                if (ln > 0) {
                    char ld_path[512];
                    const char *out_base = opts->output_path ? opts->output_path : opts->input_path;
                    if (derive_output(out_base, ld_path, sizeof(ld_path), ".ld") == 0) {
                        write_text(ld_path, ld_buf);
                        if (opts->verbose) ark_log("[arkcc] wrote linker script %s\n", ld_path);
                    }
                }
                scatter_free(&sd);
            } else if (opts->linker_script &&
                       linker_script_parse_file(opts->linker_script, &sd) == 0) {
                /* .ld -> .sct */
                static char sct_buf[8192] ARK_BUFFER_SECTION;
                int sn = scatter_to_sct_file(&sd, sct_buf, (int)sizeof(sct_buf) - 1);
                if (sn > 0) {
                    char sct_path[512];
                    const char *out_base = opts->output_path ? opts->output_path : opts->input_path;
                    if (derive_output(out_base, sct_path, sizeof(sct_path), ".sct") == 0) {
                        write_text(sct_path, sct_buf);
                        if (opts->verbose) ark_log("[arkcc] wrote scatter file %s\n", sct_path);
                    }
                }
                scatter_free(&sd);
            }
        }
#endif
        return ARK_OK;
    }

#if ARKCC_BACKEND_RISCV32
    g_rv_obj_mode = 0;    /* a raw image has no linker: unresolved is fatal */
#endif
#if ARKCC_BACKEND_X86_64
    g_x86_obj_mode = 0;
#endif
    memory_phase_begin(opts, "assemble");
    code_size = be->assemble(g_asm, g_code, ARK_CODE_BUF_SIZE);
    memory_phase_end(opts, "assemble");
    if (code_size < 0) {
        diag_tool(DIAG_SEV_ERROR, "arkcc", "assembly failed", 0,0,0,0,0,0);
        return ARK_ERR_ASM;
    }
    /* A raw image has no linker behind it, so a reference the assembler could
     * not resolve keeps its F000 D000 placeholder -- which decodes as a branch
     * to +0x0C000000, i.e. an image that faults outside itself while the
     * compile still exits 0.  Refuse instead.  (-c keeps the reference as a
     * relocation and -link resolves it, so this check is only for .bin.) */
#if ARKCC_BACKEND_ARM
    if (ark_streq(be->name, "arm")) {
        extern int arm_get_unresolved_count(void);
        extern const char *arm_get_unresolved_name(void);
        int unresolved = arm_get_unresolved_count();
        if (unresolved > 0) {
            char b1[12];
            const char *first = arm_get_unresolved_name();
            diag_tool(DIAG_SEV_ERROR, "arkcc",
                      "%s reference(s) cannot be resolved in a single-file image "
                      "(first: %sq); compile with -c and link the objects, or "
                      "define them in this translation unit",
                      diag_num(b1, unresolved),
                      first ? first : "?", 0,0,0,0);
            return ARK_ERR_ASM;
        }
    }
#endif
#if ARKCC_BACKEND_X86_64
    /* Same contract for the two x86 targets.  resolve_refs_x leaves a label it
     * cannot find as an all-zero disp32, so a call to it becomes a call to +0:
     * the image re-enters itself and spins while arkcc exits 0.  A raw image
     * has no linker to fix that up, so refuse instead of shipping it. */
    if (ark_streq(be->name, "x86") || ark_streq(be->name, "x86_64")) {
        extern int   x86_get_reloc_count(void);
        extern const char *x86_get_reloc_name(int idx);
        int unresolved = x86_get_reloc_count();
        if (unresolved > 0) {
            char b1[12];
            const char *first = x86_get_reloc_name(0);
            diag_tool(DIAG_SEV_ERROR, "arkcc",
                      "%s reference(s) cannot be resolved in a single-file image "
                      "(first: %sq); compile with -c and link the objects, or "
                      "define them in this translation unit",
                      diag_num(b1, unresolved),
                      first ? first : "?", 0,0,0,0);
            return ARK_ERR_ASM;
        }
    }
#endif
    if (be->link) {
        int rc = be->link(g_code, code_size, 0);
        if (rc < 0) return ARK_ERR_LINK;
        if (rc > 0) code_size = rc;  /* backend may expand code (e.g. vector table) */
    }
    if (opts->verbose) ark_log("[arkcc] assembled: %d bytes\n", code_size);

    {
        char outpath[512];
        const char *target;
        if (opts->output_path) {
            target = opts->output_path;
        } else {
            const char *ext = ".bin";
            if (ark_streq(be->name, "c")) ext = ".gen.c";
            if (derive_output(opts->input_path, outpath, sizeof(outpath), ext) != 0) {
                diag_tool(DIAG_SEV_ERROR, "arkcc", "failed to derive output name", 0,0,0,0,0,0);
                return ARK_ERR_ARG;
            }
            target = outpath;
        }
        return write_binary(target, g_code, code_size);
    }
}

/* A single owner releases the workspace after every inner return, including
 * codegen/assembly/write failures and direct programmatic emission. */
int ark_emit_program(const ArkOptions *opts, IrProgram *ir, const ArkBackend *be) {
#ifdef XHCC
    char *buffer = preproc_asm_acquire();
    int rc;
    if (!buffer) return ARK_ERR_CODEGEN;
    g_asm = buffer;
    rc = emit_program_inner(opts, ir, be);
    g_asm = 0;
    preproc_asm_release();
    return rc;
#else
    return emit_program_inner(opts, ir, be);
#endif
}

int ark_compile_and_run(const char *path) {
    ArkOptions o;
    int i;
    o.input_path = path;
    o.output_path = 0;
    o.emit_asm = 0;
    o.verbose = 1;
    o.target = 0;
    for (i = 0; i < ARK_PP_MAX_INC_DIRS; i++) o.include_dirs[i] = 0;
    o.include_dir_count = 0;
    o.list_backends = 0;
    o.compile_only = 0;
    o.preprocess_only = 0;
    o.link_mode = 0;
    for (i = 0; i < ARK_LINK_MAX_OBJS; i++) o.link_inputs[i] = 0;
    o.link_input_count = 0;
    o.opt_level = 0;
    o.debug_info = 0;
    o.no_unused_warn = 0;
    o.cpu = 0;
    o.gen_depend = 0;
    o.depend_file = 0;
    o.split_sections = 0;
    o.scatter_file = 0;
    o.linker_script = 0;
    for (i = 0; i < 64; i++) o.pre_defines[i] = 0;
    o.pre_define_count = 0;
    o.uvprojx = 0;
    o.print_pipeline = 0;
    o.ipo_mode = 0;
    for (i = 0; i < ARK_LINK_MAX_OBJS; i++) o.ipo_inputs[i] = 0;
    o.ipo_input_count = 0;
    o.obj_ir = 0;
    o.lto_link = 0;
    /* Fields added after this function was written.  `ArkOptions o;` is stack
     * memory: leaving one out is not "default 0", it is "whatever the caller
     * left there".  partial_link/vector_table/build_* were missed in exactly
     * that way; a stale vector_table flips whether the image carries a vector
     * table, and a stale partial_link turns a plain link into a -r merge. */
    o.partial_link = 0;
    o.vector_table = 0;
    o.build_date = 0;
    o.build_time = 0;
    o.build_epoch = 0;
    return ark_compile(&o);
}
