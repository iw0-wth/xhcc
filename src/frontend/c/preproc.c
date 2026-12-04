/* Ark C Compiler - preproc
 * C preprocessor implementation.
 *   - Object-like macros: #define NAME body
 *   - Function-like macros: #define MAX(a,b) (...)
 *   - Conditional compilation: #if/#ifdef/#ifndef/#elif/#else/#endif
 *   - #undef / #error / #warning / #pragma and other directives
 *   - #include "x.h" or <x.h>, nested up to 8 levels
 *   - Predefined macros: __FILE__, __LINE__, __ARK_CC__, __STDC__, __ARK_VERSION__
 *
 * Design notes ("rescan" refers to macro re-scanning):
 *   - Macro expansion uses a stop-set/blue-paint mechanism to avoid infinite
 *     recursion; # and ## operators are applied during expansion.
 *   - #if expressions support integer constant evaluation including
 *     defined(X)/defined X, &&/||/!, and arithmetic on intmax_t.
 *   - Stringification/token-pasting honor C99 6.10.3.x rules.
 */
#include "preproc.h"
#include "xh_pp_stream.h"
#include "xh_source_reader.h"
#include "memory.h"
#include "platform.h"
#include "flash_fs.h"
#include "config.h"
#include "arkcc_config.h"
#include "type.h"   /* type_set_pack/type_get_pack drive #pragma pack handling. */
#ifdef XHCC
#include "xh_target_rules.h"
#endif
#include "diag.h"   /* codes, caret positioning, summary line. */
#ifdef XHCC
#include <stdio.h>
#endif

/* PP_BUF_SIZE and PP_MAX_INC_DEPTH come from arkcc_config.h (profile-aware).
 * STM32 profile: 64KB output / 8 include depth.
 * Host profile: 4MB output / 32 include depth. */
/* Per-include file content buffer. Kept out of the memory pool (a static 2D
 * array indexed by include depth) so that many #include directives no longer
 * exhaust the bump allocator. STM32 vendor headers (e.g. stm32f401xe.h) can
 * exceed 600 KB, so the host profile uses a 1 MB buffer per include depth.
 * Override via -DPP_INC_BUF=<bytes> if a larger header is needed. */
#ifndef PP_INC_BUF
# if ARKCC_PROFILE == ARKCC_PROFILE_STM32_MIN
#   define PP_INC_BUF  (16 * 1024)        /* 16 KB per include for STM32.
                                           * The 8 KB this used to be was sized for the
                                           * old layout, where these buffers lived in the
                                           * 512 KB AXI SRAM; they sit in the 32 MB SDRAM
                                           * now, so the cost is 8 depth levels * 16 KB of
                                           * UNINIT SDRAM and no flash.  8 KB could not
                                           * hold the compiler's own <stdarg.h> (9.8 KB),
                                           * so a self-hosted build could not include it. */
# else
#   define PP_INC_BUF  (1024 * 1024)      /* 1 MB per include for host */
# endif
#endif
/* Search-path table. The host gets ARK_PP_MAX_INC_DIRS (128) because real
 * projects pass many -I; the board keeps 16 and can be trimmed further with
 * -DARK_PP_MAX_INC_DIRS. Overflow is reported, never silently dropped. */
#define PP_MAX_INC_DIRS  ARK_PP_MAX_INC_DIRS
#define PP_PACK_STACK    32

#if ARKCC_FEATURE_TRIGRAPH
/* Trigraph translation: C99 defines 9 trigraph sequences (each 3 bytes -> 1).
 * ??=  #      ??(  [      ??/  \      ??)  ]
 * ??'  ^      ??<  {      ??>  }      ??!  |
 * ??-  ~
 * Enabled only when g_config.enable_trigraph is set.
 *
 * Because trigraphs are 3 input bytes per 1 output byte, in-place translation
 * is always safe (output is never longer than input). We use a write pointer
 * that may lag behind the read pointer; the source buffer is NUL-terminated. */
static int apply_trigraphs(char *src) {
    char *w = src;
    const char *p = src;
    while (*p) {
        if (p[0] == '?' && p[1] == '?') {
            char r = 0;
            switch (p[2]) {
                case '=': r = '#';  break;
                case '(': r = '[';  break;
                case '/': r = '\\'; break;
                case ')': r = ']';  break;
                case '\'': r = '^'; break;
                case '<': r = '{';  break;
                case '>': r = '}';  break;
                case '!': r = '|';  break;
                case '-': r = '~';  break;
                default:  r = 0;    break;
            }
            if (r) { *w++ = r; p += 3; continue; }
        }
        *w++ = *p++;
    }
    *w = 0;
    return (int)(w - src);
}
#endif


/* File mode owns only bounded frames and scratch; legacy memory fragments keep
 * their original interface. Sink state is installed only for the public call. */
/* Conservative observer: only a whole-file #ifndef/#define wrapper qualifies.
 * It consumes the same sequential logical units, never retains file content. */
typedef struct PpGuardScan {
    int state, depth, prefix, directive, length, block, line_comment;
    int slash, star, quote, escape;
    char guard[64], line[160];
} PpGuardScan;
#define PP_GUARD_CACHE_MAX 128
typedef struct PpGuardEntry { char *path, *guard; } PpGuardEntry;
static PpGuardEntry pp_guard_cache[PP_GUARD_CACHE_MAX];
static int pp_guard_count;

typedef struct PpStreamFrame {
    PpGuardScan guard_scan;
    XhSourceReader reader;
    unsigned char window[XH_PP_STREAM_WINDOW];
    char path[512];
    char text[XH_PP_STREAM_SCRATCH];
    int block_comment, line_comment, quote, escape, balance;
    int directive, start, line, failed, raw_pending, long_whitespace, whitespace_known;
    uint32_t origin;
    int unit_line_prefix, physical_nonspace;
    int splice_count, spliced;
    uint16_t splice_positions[1024];
} PpStreamFrame;
#ifdef XHCC
/* Preprocessing and an explicit assembly lease are mutually exclusive.
 * The union preserves every PP depth slot even when ASM is smaller than PP.
 * Neither persistent macro storage nor memory output borrow this workspace.
 * Retain the legacy section placement for board linker scripts. */
static union {
    char legacy[PP_MAX_INC_DEPTH][PP_INC_BUF];
    PpStreamFrame frames[PP_MAX_INC_DEPTH + 1];
    char assembly[ARK_ASM_BUF_SIZE];
} pp_workspace ARK_BUFFER_SECTION;
#define g_inc_bufs pp_workspace.legacy
#define pp_stream_frames pp_workspace.frames
#else
static char g_inc_bufs[PP_MAX_INC_DEPTH][PP_INC_BUF] ARK_BUFFER_SECTION;
static PpStreamFrame pp_stream_frames[PP_MAX_INC_DEPTH + 1];
#endif
/* This is a synchronous recursion guard, not a thread synchronization lock.
 * Diagnostic callbacks can themselves attempt reentry: report only once while
 * reporting a rejection, without changing the active preprocessing state. */
static int pp_busy, pp_busy_diagnosing;
#ifdef XHCC
static int pp_asm_owned;
uintptr_t preproc_asm_address(void) {
    return (uintptr_t)(void *)pp_workspace.assembly;
}
char *preproc_asm_acquire(void) {
    if (pp_busy || pp_asm_owned) {
        if (!pp_busy_diagnosing) {
            pp_busy_diagnosing = 1;
            diag_tool(DIAG_SEV_ERROR, "preprocessor",
                      "assembly workspace requested while workspace is active", 0,0,0,0,0,0);
            pp_busy_diagnosing = 0;
        }
        return 0;
    }
    pp_asm_owned = 1;
    return pp_workspace.assembly;
}
void preproc_asm_release(void) {
    pp_asm_owned = 0;
}
#endif
static char pp_busy_empty[1];
static int pp_reject_busy(void) {
#ifdef XHCC
    if (!pp_busy && !pp_asm_owned) return 0;
#else
    if (!pp_busy) return 0;
#endif
    if (!pp_busy_diagnosing) {
        pp_busy_diagnosing = 1;
        diag_tool(DIAG_SEV_ERROR, "preprocessor",
                  "preprocessor API called while workspace is active", 0, 0, 0, 0, 0, 0);
        pp_busy_diagnosing = 0;
    }
    return 1;
}
static int pp_stream_mode, pp_stream_failed;
static XhPpSink pp_stream_sink;
static void *pp_stream_context;
static XhPpMap pp_stream_map;
static void *pp_stream_map_context;
static uint32_t pp_stream_emitted;
static char pp_stream_output[XH_PP_STREAM_WINDOW];
static int pp_stream_output_length;
static int pp_stream_flush(void) {
    if(!pp_stream_output_length || pp_stream_failed)return pp_stream_failed ? -1 : 0;
    if(pp_stream_sink(pp_stream_context,pp_stream_output,pp_stream_output_length)<0){pp_stream_failed=1;return -1;}
    pp_stream_output_length=0;return 0;
}
static PpStreamFrame *pp_stream_current;
static int pp_stream_emit(const char *data, int length) {
    if (pp_stream_failed) return -1;
    if (pp_stream_map && pp_stream_current)
        pp_stream_map(pp_stream_map_context, pp_stream_emitted,
            pp_stream_current->path, pp_stream_current->origin, pp_stream_current->line);
    { int i;
      for(i=0;i<length;i++) {
          if(pp_stream_output_length==XH_PP_STREAM_WINDOW && pp_stream_flush()<0)return -1;
          pp_stream_output[pp_stream_output_length++]=data[i];
      }
    }
    pp_stream_emitted += (uint32_t)length;
    return 0;
}
typedef struct Macro {
    char         *name;
    char         *body;
    int           is_func;
    int           is_variadic;  /* C99 variadic macro (...): __VA_ARGS__ captures trailing args. */
    char        **params;
    int           param_count;
    int           def_line;     /* 定义所在行；重定义告警要用它指出前一处定义 */
    struct Macro *next;
} Macro;

static Macro *g_macros;
#ifdef XHCC
int preproc_write_macros(const char *path) {
    char line[4096]; Macro *m;
    /* Output each record independently: no second full preprocessed buffer. */
    for (m = g_macros; m; m = m->next) {
        int n=0, i, j;
#define XH_PUTC(c) do { if(n >= (int)sizeof(line)-1) return -1; line[n++]=(c); } while(0)
#define XH_PUTS(s) do { const char *q=(s); while(*q) XH_PUTC(*q++); } while(0)
        XH_PUTS("#define "); XH_PUTS(m->name);
        if (m->is_func) {
            XH_PUTC('(');
            for(i=0;i<m->param_count;i++){ if(i)XH_PUTC(',');XH_PUTS(m->params[i]); }
            if(m->is_variadic){if(m->param_count)XH_PUTC(',');XH_PUTS("...");}
            XH_PUTC(')');
        }
        XH_PUTC(' '); XH_PUTS(m->body?m->body:""); XH_PUTC('\n');
        (void)j;
        /* The first record truncates; later records append via stdio below. */
        {
            FILE *fp;
            if (!path || ark_streq(path,"-")) fp=stdout;
            else fp=fopen(path,m==g_macros?"wb":"ab");
            if(!fp)return -1;
            i=(int)fwrite(line,1,(size_t)n,fp);
            if(fp==stdout){if(fflush(fp))return -1;}
            else if(fclose(fp))return -1;
            if(i!=n)return -1;
        }
#undef XH_PUTS
#undef XH_PUTC
    }
    return 0;
}
#endif
static int    g_inc_depth;
static const char *g_inc_dirs[PP_MAX_INC_DIRS];
static int    g_inc_dir_count;
#ifdef XHCC
static const char *xh_quote_dirs[PP_MAX_INC_DIRS], *xh_system_dirs[PP_MAX_INC_DIRS];
static int xh_quote_count, xh_system_count, xh_forced_lookup;
static int xh_gcc_mode, xh_c11_mode, xh_hosted_mode, xh_undef_mode;
static const char *const *xh_macro_actions, *const *xh_macro_defines;
static int xh_macro_action_count, xh_macro_define_count;
void preproc_set_command_macros(const char *const *actions, int action_count,
                                const char *const *defines, int define_count) {
    xh_macro_actions = actions; xh_macro_action_count = action_count;
    xh_macro_defines = defines; xh_macro_define_count = define_count;
}
void preproc_set_compiler_mode(int gcc_mode, int c11, int hosted, int undefines) {
    xh_gcc_mode=gcc_mode; xh_c11_mode=c11; xh_hosted_mode=hosted; xh_undef_mode=undefines;
}
void preproc_add_quote_include_dir(const char *dir) {
    if (xh_quote_count >= PP_MAX_INC_DIRS) ark_abort("too many quote include paths");
    xh_quote_dirs[xh_quote_count++] = dir;
}
void preproc_add_system_include_dir(const char *dir) {
    if (xh_system_count >= PP_MAX_INC_DIRS) ark_abort("too many system include paths");
    xh_system_dirs[xh_system_count++] = dir;
}
#endif
static char   g_main_file[256];
/* Track included files for dependency emission (-MMD). When a header resolves
 * to a path already recorded, we skip re-include via the include guard path. */
/* 上限由板级/宿主的 ARKCC_MAX_INC_FILES 决定（见 arkcc_config.h）。
 * 超出时不再静默丢弃：只告警一次，说明依赖文件会不完整。 */
#ifndef PP_MAX_INC_FILES
#   define PP_MAX_INC_FILES ARKCC_MAX_INC_FILES
#endif
#if ARKCC_FEATURE_DEP_FILES_DYN
/* Host: the dependency list grows by doubling, so there is no "too many
 * headers" failure at all -- the only cost is a realloc into the arena.
 * Board: a fixed table (ARKCC_MAX_INC_FILES) plus one warning on overflow. */
static const char **g_inc_files;
static int          g_inc_file_cap;
#else
static const char  *g_inc_files[PP_MAX_INC_FILES];
#endif
static int         g_inc_file_count;
#ifdef XHCC
static unsigned char *xh_dep_system;
static int xh_dep_capacity, xh_current_system, xh_lookup_system;
int preproc_dependency_is_system(int index) {
    return index >= 0 && index < g_inc_file_count && xh_dep_system ? xh_dep_system[index] : 0;
}
#endif
static int         g_inc_file_overflow;   /* 已告警过超限 */

/* #pragma pack(push/pop) stack for struct alignment control. */
static int    g_pack_stack[PP_PACK_STACK];
static int    g_pack_top;
/* Recursion guard for macro expansion. */
static int    g_macro_depth;
/* C99 6.10.3.4 "blue paint": a macro that is currently being expanded is
 * painted so it does not re-expand itself; the stop-set is a per-expansion
 * list of macro names that must not be re-expanded. */
#define PP_BLUE_STACK 64
static const char *g_blue_stack[PP_BLUE_STACK];

/* Rescan scratch buffer for function-like macro expansion.
 *
 * This used to be a `char temp[16384]` local inside process().  process()
 * recurses once per nested rescan (g_macro_depth may reach 64), so every
 * nesting level cost another 16 KB of *stack*: four levels already need 64 KB.
 * On the STM32H743 board build that overflowed the 72 KB shell-task stack --
 * measured PSP 64 bytes *below* the stack bottom, with the compiler's double
 * constants left at the bottom of the deepest frame -- and the earlier 40 KB
 * stack survived only by silently writing past its own bottom into the .bss
 * that follows it.
 *
 * The buffer is now taken from the memory pool (external SDRAM on the board)
 * and cached per *live process() invocation* -- one slot per nesting level of
 * process(), which is exactly the lifetime the stack array used to have.  It
 * must NOT be keyed on g_macro_depth: expand_func_macro() calls process() for
 * a substituted argument with the caller's own `out` (that is the temp buffer
 * of the invocation it runs in), and that nested process() can start another
 * expansion while the caller's temp is still half-written.  Keying both on the
 * same macro depth made them share one buffer -- MULTI(1,2) then came out as
 * "1 + 1 + 1 + ..." instead of "1 + 2".
 *
 * The cache is invalidated whenever the pool is rewound (mem_pool_generation()):
 * a stale pointer would otherwise alias whatever the next translation unit put
 * at the base of the pool.
 *
 * Growth is not silent: an expansion that would overflow its buffer is
 * reported as an error instead of emitting a truncated token stream. */
#ifndef PP_RESCAN_BUF_SIZE
#   define PP_RESCAN_BUF_SIZE   16384
#endif
/* Slots are only allocated when a nesting level actually expands a macro, so
 * the pool cost is (live levels) x 16 KB well below this bound.  Exceeding the
 * bound is an error, never a silent share of someone else's buffer. */
#define PP_RESCAN_MAX_SLOTS  128
static int pp_rescan_capacity(void) { return pp_stream_mode ? XH_PP_STREAM_SCRATCH : PP_RESCAN_BUF_SIZE; }
static char *g_rescan_buf[PP_RESCAN_MAX_SLOTS];
/* One aggregate argument buffer per live process(), never bytes x arg count. */
static char *pp_stream_args[PP_RESCAN_MAX_SLOTS];
#define PP_MACRO_MAX_ARGS 64
static int   g_rescan_gen = -1;   /* pool generation the cache belongs to */
static int   g_rescan_top;        /* live process() nesting levels */
static int   g_buf_dropped;       /* buf_putc() had to drop a byte */
static int   g_rescan_err_seen;   /* overflow already reported once */

/* Reserve one slot for a process() invocation; released on its exit. */
static int pp_scratch_reserve(void) {
    if (g_rescan_top >= PP_RESCAN_MAX_SLOTS) return -1;
    return g_rescan_top++;
}

static void pp_scratch_release(void) {
    if (g_rescan_top > 0) g_rescan_top--;
}

/* Scratch buffer for slot `slot`.  Returns 0 when the slot is out of range;
 * the caller must then report an error rather than use somebody else's data. */
static char *pp_rescan_buf(int slot) {
    int gen = mem_pool_generation();
    int i;
    if (gen != g_rescan_gen) {
        for (i = 0; i < PP_RESCAN_MAX_SLOTS; i++) {
            g_rescan_buf[i] = 0;
            pp_stream_args[i] = 0;
        }
        g_rescan_gen = gen;
    }
    if (slot < 0 || slot >= PP_RESCAN_MAX_SLOTS) return 0;
    if (g_rescan_buf[slot] == 0) {
        g_rescan_buf[slot] = (char *)mem_pool_alloc(pp_rescan_capacity());
    }
    return g_rescan_buf[slot];
}

static int         g_blue_top;

static int is_blue_painted(const char *name) {
    int i;
    for (i = 0; i < g_blue_top; i++)
        if (ark_streq(g_blue_stack[i], name)) return 1;
    return 0;
}

static int is_alpha(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alnum(char c) { return is_alpha(c) || is_digit(c); }
static int is_hex(char c) {
    return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return c - 'A' + 10;
}

static Macro *find_macro(const char *name) {
    Macro *m;
    for (m = g_macros; m; m = m->next) {
        if (ark_streq(m->name, name)) return m;
    }
    return 0;
}

static void remove_macro(const char *name) {
    Macro **pp = &g_macros;
    while (*pp) {
        if (ark_streq((*pp)->name, name)) { *pp = (*pp)->next; return; }
        pp = &(*pp)->next;
    }
}

/* pp_diag_msg 定义在本文件的诊断节（约 400 行处），而重定义检查必须在
 * 宏表函数附近才能用到 find_macro，所以这里先给一个原型。 */
static void pp_diag_msg(int line, int col, DiagSeverity sev, const char *msg,
                        const char *a0, const char *a1);

/* Record one included file for -MMD. */
static void dep_file_record(const char *path) {
#ifdef XHCC
    if (g_inc_file_count >= xh_dep_capacity) {
        int next = xh_dep_capacity ? xh_dep_capacity * 2 : 32;
        xh_dep_system = (unsigned char *)mem_realloc(xh_dep_system, xh_dep_capacity, next);
        xh_dep_capacity = next;
    }
    xh_dep_system[g_inc_file_count] = (unsigned char)xh_lookup_system;
#endif
#if ARKCC_FEATURE_DEP_FILES_DYN
    if (g_inc_file_count == g_inc_file_cap) {
        int ncap = g_inc_file_cap ? g_inc_file_cap * 2 : 32;
        /* mem_realloc copies when the array is not the newest allocation, so
         * this is safe even though headers were allocated in between. */
        g_inc_files = (const char **)mem_realloc((void *)g_inc_files,
                        g_inc_file_cap * (int)sizeof(*g_inc_files),
                        ncap * (int)sizeof(*g_inc_files));
        g_inc_file_cap = ncap;
    }
    g_inc_files[g_inc_file_count++] = mem_strdup(path);
#else
    if (g_inc_file_count < PP_MAX_INC_FILES) {
        g_inc_files[g_inc_file_count++] = mem_strdup(path);
    } else if (!g_inc_file_overflow) {
        char cap_s[12];
        /* 静默丢弃会让 -MMD 生成的依赖文件缺项，构建系统就不会在某个头文件
         * 改动后重编。 */
        g_inc_file_overflow = 1;
        pp_diag_msg(__LINE__, 0, DIAG_SEV_WARNING,
                    "more than %s included files; the dependency file (-MMD) "
                    "will be incomplete (host builds grow this table instead)",
                    diag_num(cap_s, PP_MAX_INC_FILES), 0);
    }
#endif
}

#if ARKCC_FEATURE_MACRO_REDEF_CHECK
/* C99 6.10.3p2：同名宏可以重定义，前提是「形式（对象宏/函数宏）、形参表、
 * 替换列表」完全相同；任一不同都是约束违反，必须告警。arkc 之前直接覆盖，
 * 于是 `#define N 1` 之后又来一句 `#define N 2`，只有后者生效且没有任何提示。
 * 这里只报事实，不借 armcc 的错误号——没有实测到 armcc 的编号，就不能编一个。 */
static void check_macro_redef(int line, int col, const char *name, int is_func,
                              int is_variadic, char **params, int pc,
                              const char *body) {
    Macro *m = find_macro(name);
    int same = 1;
    int i;
    if (!m) return;
    if (m->is_func != is_func || m->is_variadic != is_variadic) {
        same = 0;
    } else if (is_func && m->param_count != pc) {
        same = 0;
    } else if (is_func) {
        for (i = 0; i < pc; i++) {
            if (!m->params[i] || !params[i] || !ark_streq(m->params[i], params[i])) {
                same = 0;
                break;
            }
        }
    }
    if (same && !ark_streq(m->body ? m->body : "", body ? body : "")) same = 0;
    if (!same) {
        char ln[12];
        pp_diag_msg(line, col, DIAG_SEV_WARNING,
                    "incompatible redefinition of macro \"%s\" (previous definition at line %s)",
                    name, diag_num(ln, m->def_line));
    }
}
#endif

/* 把字符追加到宏替换文本缓冲。
 *   body  初始指向调用方栈上的 small 缓冲；超出容量后本函数把它换成内存池
 *         里的更大缓冲，并把旧内容拷过去。
 *   heap  记录池缓冲的首地址（0 表示仍在用栈缓冲），供 mem_realloc 使用。
 * 返回 0 表示已达到硬上限（ARKCC_MACRO_BODY_MAX 或编译期关闭了动态扩容），
 * 调用方应当截断并告警。 */
static int body_put(char **body, int *len, int *cap, char **heap, char ch) {
    if (*len >= *cap - 1) {
#if ARKCC_FEATURE_MACRO_BODY_DYN
        int nc;
        char *nb;
        if (*cap >= ARKCC_MACRO_BODY_MAX) return 0;
        nc = (*cap) * 2;
        if (nc > ARKCC_MACRO_BODY_MAX) nc = ARKCC_MACRO_BODY_MAX;
        if (*heap) {
            nb = (char *)mem_realloc(*heap, *cap, nc);
        } else {
            int i;
            nb = (char *)mem_pool_alloc(nc);
            for (i = 0; i < *len; i++) nb[i] = (*body)[i];
            *heap = nb;
        }
        *body = nb;
        *cap  = nc;
#else
        (void)heap;
        return 0;
#endif
    }
    (*body)[(*len)++] = ch;
    return 1;
}

static void add_object_macro_at(const char *name, const char *body, int def_line) {
    Macro *m = (Macro *)mem_pool_alloc(sizeof(Macro));
    m->name = mem_strdup(name);
    m->body = mem_strdup(body ? body : "");
    m->is_func = 0;
    m->is_variadic = 0;
    m->params = 0;
    m->param_count = 0;
    m->def_line = def_line;
    m->next = g_macros;
    g_macros = m;
}

static void add_object_macro(const char *name, const char *body) {
    add_object_macro_at(name, body, 0);
}

static void add_func_macro_at(const char *name, char **params, int pc,
                               int is_variadic, const char *body, int def_line) {
    Macro *m = (Macro *)mem_pool_alloc(sizeof(Macro));
    m->name = mem_strdup(name);
    m->body = mem_strdup(body ? body : "");
    m->is_func = 1;
    m->is_variadic = is_variadic;
    m->params = params;
    m->param_count = pc;
    m->def_line = def_line;
    m->next = g_macros;
    g_macros = m;
}

static void add_func_macro(const char *name, char **params, int pc,
                           int is_variadic, const char *body) {
    add_func_macro_at(name, params, pc, is_variadic, body, 0);
}

static void buf_putc(char *buf, int *plen, int cap, char c) {
    if (pp_stream_mode && !buf) { pp_stream_emit(&c, 1); return; }
    if (*plen + 1 >= cap) { g_buf_dropped = 1; return; }
    buf[(*plen)++] = c;
}

static void buf_puts(char *buf, int *plen, int cap, const char *s) {
    while (*s) buf_putc(buf, plen, cap, *s++);
}

/* Append the stringified form of a macro argument (C99 6.10.3.2 `#` operator):
 * leading/trailing whitespace is deleted, each interior whitespace run becomes
 * one space, and every " or \ is escaped so the result is a valid string
 * literal body. Whitespace inside a character/string literal that appears in
 * the argument is preserved verbatim.
 * Without this, a macro whose replacement list starts on the continuation line
 * (`#define M(a,b) \<newline>    do{...}while(0)`) surfaced that leading
 * indentation inside the quoted result, so XSTR(M(1,2))[0] was ' ' not 'd'. */
static void buf_put_stringified(char *buf, int *plen, int cap, const char *s) {
    int pending_space = 0;
    int emitted = 0;
    char open_quote = 0;
    const char *p = s;
    if (!s) return;
    for (; *p; p++) {
        char c = *p;
        if (open_quote) {
            if (c == '\\' || c == '"') buf_putc(buf, plen, cap, '\\');
            buf_putc(buf, plen, cap, c);
            if (c == open_quote) open_quote = 0;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            pending_space = 1;
            continue;
        }
        if (pending_space && emitted) buf_putc(buf, plen, cap, ' ');
        pending_space = 0;
        if (c == '"' || c == '\'') open_quote = c;
        if (c == '"' || c == '\\') buf_putc(buf, plen, cap, '\\');
        buf_putc(buf, plen, cap, c);
        emitted = 1;
    }
}

/* Format a signed int into the output buffer. */
static void emit_int(char *buf, int *plen, int cap, int v) {
    char tmp[16];
    int n = 0;
    int i;
    int neg = 0;
    unsigned u;
    if (v < 0) { neg = 1; u = (unsigned)(-v); } else u = (unsigned)v;
    if (u == 0) tmp[n++] = '0';
    while (u) { tmp[n++] = (char)('0' + (int)(u % 10)); u /= 10; }
    if (neg) buf_putc(buf, plen, cap, '-');
    for (i = n - 1; i >= 0; i--) buf_putc(buf, plen, cap, tmp[i]);
}

void preproc_reset(void) {
    if (pp_reject_busy()) return;
    pp_stream_failed = 0;
    pp_guard_count = 0;
    g_macros = 0;
#ifdef XHCC
    xh_macro_actions = 0; xh_macro_defines = 0;
    xh_macro_action_count = 0; xh_macro_define_count = 0;
#endif
    g_inc_depth = 0;
    g_inc_dir_count = 0;
#ifdef XHCC
    xh_quote_count = xh_system_count = 0;
    xh_dep_system = 0; xh_dep_capacity = 0; xh_current_system = xh_lookup_system = 0;
#endif
    g_main_file[0] = 0;
    g_inc_file_count = 0;
#if ARKCC_FEATURE_DEP_FILES_DYN
    /* The list lives in the bump allocator, which preproc_reset's caller wipes
     * between translation units; keep no pointer into it. */
    g_inc_files = 0;
    g_inc_file_cap = 0;
#endif
    g_macro_depth = 0;
    g_blue_top = 0;
    type_pack_reset();
}

/* Public API used by cpu.c (built-in macro definitions): defines NAME as body.
 * Removes any prior definition first to keep the last value assigned. */
void preproc_define(const char *name, const char *body) {
    remove_macro(name);
    add_object_macro(name, body);
}

void preproc_undef(const char *name) {
    remove_macro(name);
}

void preproc_add_include_dir(const char *dir) {
    if (g_inc_dir_count < PP_MAX_INC_DIRS) {
        g_inc_dirs[g_inc_dir_count++] = mem_strdup(dir);
        return;
    }
    /* Dropping a search path silently produces "cannot open source input file"
     * for a header that is right there, which is the worst possible symptom:
     * the message names the wrong cause. Say what actually happened. */
    {
        char b1[12];
        diag_tool(DIAG_SEV_ERROR, "arkcc",
                  "more than %s -I search paths were given; raise "
                  "ARK_PP_MAX_INC_DIRS and rebuild arkcc",
                  diag_num(b1, PP_MAX_INC_DIRS), 0,0,0,0,0);
    }
}

/* Target identity. Kept as state on the preprocessor (not read from g_config at
 * use time) because the board build runs several targets in one process: a
 * previous ARM compile must not leave __arm__ behind for the next RISC-V one. */
static int  g_target_id = 0;                 /* 0 = arm (default backend) */
static const char *g_target_name = "arm";

#ifdef XHCC
static const char *g_program_cpu;
void preproc_set_program_target(const char *target, const char *cpu) {
    g_target_id = 5;
    g_target_name = target;
    g_program_cpu = cpu;
}
#endif

void preproc_set_target(const char *backend_name) {
    const char *n = (backend_name && backend_name[0]) ? backend_name : "arm";
    g_target_name = n;
    if      (ark_streq(n, "arm"))     g_target_id = 0;
    else if (ark_streq(n, "x86"))     g_target_id = 1;
    else if (ark_streq(n, "x86_64"))  g_target_id = 2;
    else if (ark_streq(n, "riscv32")) g_target_id = 3;
    else if (ark_streq(n, "c"))       g_target_id = 4;
    else                              g_target_id = 0;  /* unknown: keep arm */
}

void preproc_set_main_file(const char *path) {
    int n = ark_strlen(path);
    int i;
    if (n >= (int)sizeof(g_main_file)) n = (int)sizeof(g_main_file) - 1;
    for (i = 0; i < n; i++) g_main_file[i] = path[i];
    g_main_file[n] = 0;
}

/* ---------------------------------------------------------------------------
 * Diagnostics
 *
 * The preprocessor diagnoses in the file it is *currently* reading, which is
 * not always the translation unit: an #include switches it for the duration of
 * the nested process() call. The position of the directive under inspection is
 * therefore file-scope state here, shared with the expression evaluator (a
 * separate function, which has to point the caret at the operator that divided
 * by zero).
 *
 * Columns are 1-based and measured against the source line, because the caret
 * line in diag.c replays the same line. A column of 0 means "not established"
 * (the text was joined from several lines, or it came from a macro body); the
 * IDE style then omits it rather than printing a made-up number.
 * ------------------------------------------------------------------------- */
static const char *g_pp_file;        /* file being read; 0 = the main file */
static const char *g_pp_line_start;  /* first byte of the current line */
static int         g_pp_line;        /* 1-based line number inside g_pp_file */
static const char *g_pp_expr_base;   /* text handed to the expression evaluator */
static int         g_pp_expr_len;
static int         g_pp_expr_col;    /* column of g_pp_expr_base[0]; 0 = unknown */

/* 1-based column of `q` on the current line. Callers pass the position armcc
 * points at, which for directive-level errors is usually one past the last
 * character it consumed. */
static int pp_col(const char *q) {
    return (int)(q - g_pp_line_start) + 1;
}

static void pp_diag(int line, int col, int code, DiagSeverity sev,
                    const char *a0, const char *a1, const char *a2) {
    DiagLoc loc;
    loc.file = g_pp_file;
    loc.line = line;
    loc.col  = col;
    diag_report(code, sev, &loc, a0, a1, a2);
}

/* Conditions armcc has no code for (arkc limits such as the include depth, and
 * the macro size caps) are reported without a number instead of borrowing a
 * neighbouring one. */
static void pp_diag_msg(int line, int col, DiagSeverity sev, const char *msg,
                        const char *a0, const char *a1) {
    DiagLoc loc;
    loc.file = g_pp_file;
    loc.line = line;
    loc.col  = col;
    diag_report_msg(sev, &loc, msg, a0, a1, 0);
}

/* Report a truncated expansion once per compile.  No armcc diagnostic number
 * exists for an arkc capacity limit, so this uses the unnumbered channel. */
static void pp_report_expand_overflow(const char *name) {
    char cap_s[12];
    if (g_rescan_err_seen) return;
    g_rescan_err_seen = 1;
    pp_diag_msg(g_pp_line, 0, DIAG_SEV_ERROR,
                "macro '%s' expands past %s bytes (ARKCC_MACRO_EXPAND_MAX)",
                name ? name : "?", diag_num(cap_s, pp_rescan_capacity()));
}

/* Every nesting level of process() needs its own rescan buffer; running out of
 * slots is an internal limit (no armcc number to borrow), reported rather than
 * worked around by sharing a buffer. */
static void pp_report_scratch_exhausted(void) {
    char cap_s[12];
    if (g_rescan_err_seen) return;
    g_rescan_err_seen = 1;
    pp_diag_msg(g_pp_line, 0, DIAG_SEV_ERROR,
                "macro expansion nested past %s levels (ARKCC_PP_RESCAN_SLOTS)",
                diag_num(cap_s, PP_RESCAN_MAX_SLOTS), 0);
}

/* === #1-D: the last line of a file ends without a newline =================
 *
 * Measured on armcc 5.06u7 against the fixtures in tests/diag_baseline/
 * (eofnewline*.c): the location is that file's last line, the caret sits one
 * cell past its end, and the message carries the -D suffix because it is a
 * warning. The rules below are the measurements, not an interpretation:
 *   - a file ending in '\n' or '\r' is clean (a CRLF file ends in '\n');
 *   - an empty file is clean (there is no last line to end);
 *   - the translation unit and every header are checked alike, each once:
 *     armcc skips a guarded header outright, so a header reached twice in one
 *     translation unit is reported once (we key on the path we already read).
 *
 * `file` is the name to attribute the warning to (NULL: the translation unit).
 * `text` is NUL-terminated: the file layer and the include reader both
 * terminate what they hand over.
 */
static void pp_check_final_newline(const char *text, const char *file) {
    const char *p = text;
    const char *last = text;
    int line = 1;

    if (!text || !*text) return;
    while (*p) {
        if (*p == '\n') { line++; last = p + 1; }
        p++;
    }
    if (p[-1] == '\n' || p[-1] == '\r') return;
    diag_report_no_final_newline(1, file, line, last);
}

/* Has this exact path already been read in this translation unit? Used only to
 * keep #1-D to one report per file (see pp_check_final_newline). */
static int pp_file_already_read(const char *path) {
    int i;
    for (i = 0; i < g_inc_file_count; i++) {
        if (ark_streq(g_inc_files[i], path)) return 1;
    }
    return 0;
}

/* Point the caret machinery at the expression about to be evaluated.
 * `start` is where expression text begins on the source line; `spliced` records
 * that the text was joined from several lines, which makes a text offset unable
 * to name a column. */
static void pp_expr_begin(const char *expr, const char *start, int spliced) {
    g_pp_expr_base = expr;
    g_pp_expr_len  = ark_strlen(expr);
    g_pp_expr_col  = spliced ? 0 : pp_col(start);
}

/* Column of a byte inside the expression being evaluated, or 0 when it cannot
 * be derived (see pp_expr_begin). A macro body evaluated inline lives in a
 * different buffer, so an offset outside [base, base+len) is not ours. */
static int pp_expr_col(const char *at) {
    if (!at || !g_pp_expr_base || g_pp_expr_col <= 0) return 0;
    if (at < g_pp_expr_base || at >= g_pp_expr_base + g_pp_expr_len) return 0;
    return g_pp_expr_col + (int)(at - g_pp_expr_base);
}

/* A header that does not fit in `cap` used to be truncated in silence: the
 * tail of a big CMSIS header holds its closing #endif, so the only symptom was
 * "#37 the #endif for this directive is missing" with the caret at the top of
 * the file. Report the real cause and return READ_INCLUDE_CUT so the caller
 * does not also blame a missing file.
 *   >= 0  bytes read
 *   -1    not found anywhere
 *   -2    found but larger than the buffer (already reported) */
#define READ_INCLUDE_CUT (-2)

static char xh_resolved_include[PP_MAX_INC_DEPTH + 1][512];
#ifndef XHCC
static int xh_current_system, xh_lookup_system, xh_forced_lookup;
#endif
static int read_include_one(const char *name, char *buf, int cap) {
    int rd;
    if (pp_stream_mode) rd = fs_file_size(name);
    else rd = fs_read_file(name, buf, cap);
    if (rd < 0) return -1;
    if (!pp_stream_mode && fs_file_size(name) > rd) {
        char b1[12], b2[12];
        pp_diag_msg(g_pp_line, 1, DIAG_SEV_ERROR,
                    "include file is %s bytes, larger than the %s-byte "
                    "include buffer; rebuild arkcc with a bigger PP_INC_BUF",
                    diag_num(b1, fs_file_size(name)), diag_num(b2, cap));
        return READ_INCLUDE_CUT;
    }
    {
        int n = ark_strlen(name), k;
        if (n >= 512) return READ_INCLUDE_CUT;
        for (k = 0; k <= n; ++k) xh_resolved_include[g_inc_depth][k] = name[k];
    }
    return rd;
}

/* Read an include file by name; search include dirs if not found.
 * -1 on miss, READ_INCLUDE_CUT on a file that did not fit. */
static int read_include(const char *name, char *buf, int cap, int quoted) {
    int rd;
#ifdef XHCC
    xh_lookup_system = xh_current_system;
    if (xh_forced_lookup) {
        rd = read_include_one(name, buf, cap);
        if (rd != -1) return rd;
    }
#endif
#ifdef XHCC
    if (quoted) {
        const char *parent = g_pp_file ? g_pp_file : g_main_file;
        int k, last = -1, nl = ark_strlen(name);
        char relative[512];
        for (k = 0; parent[k]; ++k) if (parent[k] == '/' || parent[k] == '\\') last = k;
        if (last >= 0 && last + 1 + nl < 512 && name[0] != '/' && name[0] != '\\') {
            for (k = 0; k <= last; ++k) relative[k] = parent[k];
            for (k = 0; k <= nl; ++k) relative[last + 1 + k] = name[k];
            rd = read_include_one(relative, buf, cap);
            if (rd != -1) return rd;
        } else if (last < 0) {
            /* A source named simply "file.c" lives in the current directory. */
            rd=read_include_one(name,buf,cap);
            if(rd!=-1)return rd;
        }
    }
#endif
#ifdef XHCC
    if (name[0] == '/' || name[0] == '\\' || (name[0] && name[1] == ':')) {
        rd = read_include_one(name, buf, cap);
        if (rd != -1) return rd;
    }
#else
    rd = read_include_one(name, buf, cap);
    if (rd != -1) return rd;
#endif
    {
        int i;
#ifdef XHCC
        int total = g_inc_dir_count + xh_system_count + (quoted ? xh_quote_count : 0);
        for (i = 0; i < total; i++) {
            const char *dir;
            int index = i;
            if (quoted && index < xh_quote_count) dir = xh_quote_dirs[index];
            else {
                if (quoted) index -= xh_quote_count;
                dir = index < g_inc_dir_count ? g_inc_dirs[index] : xh_system_dirs[index - g_inc_dir_count];
                if (index >= g_inc_dir_count) xh_lookup_system = 1;
            }
#else
        for (i = 0; i < g_inc_dir_count; i++) {
            const char *dir = g_inc_dirs[i];
#endif
            char path[512];
            int dl = ark_strlen(dir);
            int nl = ark_strlen(name);
            int k;
            if (dl + 1 + nl + 1 > (int)sizeof(path)) continue;
            for (k = 0; k < dl; k++) path[k] = dir[k];
            path[dl] = '/';
            for (k = 0; k < nl; k++) path[dl + 1 + k] = name[k];
            path[dl + 1 + nl] = 0;
            rd = read_include_one(path, buf, cap);
            if (rd != -1) return rd;
        }
    }
    return -1;
}

/* Remove only /./ components: do not collapse .., symlinks or mount roots. */
static void pp_guard_path(const char *src, char *dst) {
    int n=0;
    while (src[0]=='.' && src[1]=='/') src+=2;
    while (*src && n<511) {
        if (src[0]=='/' && src[1]=='.' && src[2]=='/') { src+=2; continue; }
        dst[n++]=*src++;
    }
    dst[n]=0;
}
static int pp_guard_skip(const char *path) {
    char key[512]; int i;
    pp_guard_path(path,key);
    for(i=0;i<pp_guard_count;i++)
        if(ark_streq(key,pp_guard_cache[i].path))
            return find_macro(pp_guard_cache[i].guard)!=0;
    return 0;
}
static void pp_guard_save(const char *path, const char *guard) {
    char key[512]; int i;
    pp_guard_path(path,key);
    for(i=0;i<pp_guard_count;i++)if(ark_streq(key,pp_guard_cache[i].path))return;
    if(pp_guard_count==PP_GUARD_CACHE_MAX)return;
    pp_guard_cache[pp_guard_count].path=mem_strdup(key);
    pp_guard_cache[pp_guard_count].guard=mem_strdup(guard);
    pp_guard_count++;
}
static int pp_guard_space(int c) { return c==' ' || c=='\t' || c=='\r' || c=='\n'; }
static void pp_guard_directive(PpGuardScan *g) {
    const char *p=g->line; char cmd[16], id[64]; int n=0;
    while(pp_guard_space(*p))p++;
    while(is_alpha(*p) && n<15)cmd[n++]=*p++;
    cmd[n]=0;
    while(pp_guard_space(*p))p++;
    n=0;
    if(is_alpha(*p))while(is_alnum(*p) && n<63)id[n++]=*p++;
    id[n]=0;
    while(pp_guard_space(*p))p++;
    if(g->state==0) {
        if(!ark_streq(cmd,"ifndef") || !n || *p) {g->state=-1;return;}
        for(n=0;id[n];n++)g->guard[n]=id[n];g->guard[n]=0;
        g->state=1;g->depth=1;
    } else if(g->state==1) {
        if(!ark_streq(cmd,"define") || !ark_streq(id,g->guard) || *p)g->state=-1;
        else g->state=2;
    } else if(g->state==2) {
        if(ark_streq(cmd,"if") || ark_streq(cmd,"ifdef") || ark_streq(cmd,"ifndef"))g->depth++;
        else if(ark_streq(cmd,"endif")) {
            if(--g->depth==0) {
                /* The outer #endif itself must contain no extra tokens. */
                const char *q=g->line;
                while(pp_guard_space(*q))q++;
                while(is_alpha(*q))q++;
                while(pp_guard_space(*q))q++;
                g->state=*q ? -1 : 3;
            }
        } else if(g->depth==1 && (ark_streq(cmd,"else") || ark_streq(cmd,"elif")))g->state=-1;
    } else g->state=-1;
}
static void pp_guard_token(PpGuardScan *g, int c) {
    if(c=='\n') {
        if(g->directive && g->state>=0) {
            g->line[g->length]=0;pp_guard_directive(g);
        }
        g->directive=0;g->length=0;g->prefix=1;return;
    }
    if(g->directive) {
        if(g->length<(int)sizeof(g->line)-1)g->line[g->length++]=(char)c;
        else {
            /* In the wrapped body only the directive keyword affects nesting.
             * Long macro replacements/conditional expressions need no storage.
             * Keep the entire outer endif observable so trailing tokens cannot
             * disappear behind this bounded prefix. */
            const char *q=g->line;
            char cmd[16]; int n=0;
            g->line[g->length]=0;
            while(pp_guard_space(*q))q++;
            while(is_alpha(*q) && n<15)cmd[n++]=*q++;
            cmd[n]=0;
            if(g->state!=2 || (ark_streq(cmd,"endif") && g->depth==1))g->state=-1;
        }
        return;
    }
    if(g->prefix && pp_guard_space(c))return;
    if(g->prefix && c=='#') {g->directive=1;g->prefix=0;return;}
    if(!pp_guard_space(c)) {
        g->prefix=0;
        if(g->state!=2)g->state=-1;
    }
}
static void pp_guard_feed(PpGuardScan *g, const char *p) {
    if(g->state<0)return;
    while(*p && g->state>=0) {
        int c=(unsigned char)*p++;
        if(g->block) {
            if(g->star && c=='/') {g->block=0;g->star=0;}
            else g->star=c=='*';
            if(c=='\n')pp_guard_token(g,c);
            continue;
        }
        if(g->line_comment) {
            if(c=='\n') {g->line_comment=0;pp_guard_token(g,c);} continue;
        }
        if(g->quote) {
            pp_guard_token(g,c);
            if(g->escape)g->escape=0;
            else if(c=='\\')g->escape=1;
            else if(c==g->quote)g->quote=0;
            continue;
        }
        if(g->slash) {
            g->slash=0;
            if(c=='*') {g->block=1;pp_guard_token(g,' ');continue;}
            if(c=='/') {g->line_comment=1;pp_guard_token(g,' ');continue;}
            pp_guard_token(g,'/');
        }
        if(c=='/') {g->slash=1;continue;}
        if(c=='"' || c=='\'')g->quote=c;
        pp_guard_token(g,c);
    }
}

/* === Integer constant expression evaluator (C99 6.10.1). === */
static const char *expr_p;
static long long eval_expr(int min_prec);

/* Whitespace and comments are both "space" to the preprocessor expression
 * evaluator (C99 6.10.1 evaluates the directive's token sequence, and a
 * comment is not a token).  Without the comment cases a trailing comment on
 * a #if line reads as a division whose right operand is '*': a bogus #39. */
static void skip_ws_p(void) {
    for (;;) {
        while (*expr_p == ' ' || *expr_p == '\t' || *expr_p == '\r' ||
               *expr_p == '\n') expr_p++;
        if (expr_p[0] == '/' && expr_p[1] == '*') {
            const char *p = expr_p + 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) p++;
            expr_p = (*p) ? p + 2 : p;
            continue;
        }
        if (expr_p[0] == '/' && expr_p[1] == '/') {
            const char *p = expr_p + 2;
            while (*p && *p != '\n') p++;
            expr_p = p;
            continue;
        }
        break;
    }
}

static long long parse_primary(void) {
    long long v = 0;
    skip_ws_p();
    if (*expr_p == '(') {
        expr_p++;
        v = eval_expr(0);
        skip_ws_p();
        if (*expr_p == ')') expr_p++;
        return v;
    }
    if (*expr_p == '!') {
        expr_p++;
        return !parse_primary();
    }
    if (*expr_p == '-') { expr_p++; return -parse_primary(); }
    if (*expr_p == '+') { expr_p++; return parse_primary(); }
    if (*expr_p == '~') { expr_p++; return ~parse_primary(); }
    if (is_digit(*expr_p)) {
        /* C99 integer literal: 0x hex / 0 octal / decimal.
         * We use long long arithmetic and assume INTMAX_MAX range per
         * C99 6.10.1, since #if evaluates in intmax_t. */
        if (*expr_p == '0' && (expr_p[1] == 'x' || expr_p[1] == 'X')) {
            expr_p += 2;
            while (is_hex(*expr_p)) {
                v = v * 16 + hex_val(*expr_p);
                expr_p++;
            }
        } else if (*expr_p == '0' && expr_p[1] >= '0' && expr_p[1] <= '7') {
            expr_p++;
            while (*expr_p >= '0' && *expr_p <= '7') {
                v = v * 8 + (*expr_p - '0');
                expr_p++;
            }
        } else {
            while (is_digit(*expr_p)) { v = v * 10 + (*expr_p - '0'); expr_p++; }
        }
        /* Consume u/U/l/L suffix. */
        while (*expr_p == 'u' || *expr_p == 'U' || *expr_p == 'l' || *expr_p == 'L') expr_p++;
        return v;
    }
    if (is_alpha(*expr_p)) {
        const char *st = expr_p;
        char nm[64];
        int nlen = 0;
        while (is_alnum(*expr_p)) {
            if (nlen < 63) nm[nlen++] = *expr_p;
            expr_p++;
        }
        nm[nlen] = 0;
        if (ark_streq(nm, "defined")) {
            int paren = 0;
            char arg[64];
            int alen = 0;
            skip_ws_p();
            if (*expr_p == '(') { paren = 1; expr_p++; skip_ws_p(); }
            while (is_alnum(*expr_p) && alen < 63) { arg[alen++] = *expr_p++; }
            arg[alen] = 0;
            skip_ws_p();
            if (paren && *expr_p == ')') expr_p++;
            return find_macro(arg) ? 1 : 0;
        }
        /* Undefined identifier evaluates to 0 per C99 6.10.1. */
        {
            Macro *m = find_macro(nm);
            if (m && !m->is_func) {
                /* Object macro: inline-expand its body and recurse. */
                const char *save = expr_p;
                long long rv;
                expr_p = m->body;
                rv = eval_expr(0);
                expr_p = save;
                return rv;
            }
        }
        (void)st;
        return 0;
    }
    return 0;
}

static long long eval_expr(int min_prec) {
    long long lhs = parse_primary();
    for (;;) {
        int prec = -1, op = 0;
        const char *op_pos;
        skip_ws_p();
        op_pos = expr_p;   /* caret target for division-by-zero */
        if (expr_p[0] == '&' && expr_p[1] == '&') { prec = 1; op = 1; }
        else if (expr_p[0] == '|' && expr_p[1] == '|') { prec = 0; op = 2; }
        else if (expr_p[0] == '=' && expr_p[1] == '=') { prec = 2; op = 3; }
        else if (expr_p[0] == '!' && expr_p[1] == '=') { prec = 2; op = 4; }
        else if (expr_p[0] == '<' && expr_p[1] == '=') { prec = 3; op = 7; }
        else if (expr_p[0] == '>' && expr_p[1] == '=') { prec = 3; op = 8; }
        else if (expr_p[0] == '<' && expr_p[1] == '<') { prec = 3; op = 13; }
        else if (expr_p[0] == '>' && expr_p[1] == '>') { prec = 3; op = 14; }
        else if (expr_p[0] == '&') { prec = 3; op = 15; }
        else if (expr_p[0] == '|') { prec = 1; op = 16; }
        else if (expr_p[0] == '^') { prec = 2; op = 17; }
        else if (expr_p[0] == '<') { prec = 3; op = 5; }
        else if (expr_p[0] == '>') { prec = 3; op = 6; }
        else if (expr_p[0] == '+') { prec = 4; op = 9; }
        else if (expr_p[0] == '-') { prec = 4; op = 10; }
        else if (expr_p[0] == '*') { prec = 5; op = 11; }
        else if (expr_p[0] == '/') { prec = 5; op = 12; }
        else if (expr_p[0] == '%') { prec = 5; op = 18; }
        if (prec < min_prec) break;
        if (op == 1 || op == 2 || op == 3 || op == 4 || op == 7 || op == 8 ||
            op == 13 || op == 14) expr_p += 2;
        else expr_p++;
        {
            long long rhs = eval_expr(prec + 1);
            switch (op) {
                case 1:  lhs = lhs && rhs; break;
                case 2:  lhs = lhs || rhs; break;
                case 3:  lhs = lhs == rhs; break;
                case 4:  lhs = lhs != rhs; break;
                case 5:  lhs = lhs <  rhs; break;
                case 6:  lhs = lhs >  rhs; break;
                case 7:  lhs = lhs <= rhs; break;
                case 8:  lhs = lhs >= rhs; break;
                case 9:  lhs = lhs +  rhs; break;
                case 10: lhs = lhs -  rhs; break;
                case 11: lhs = lhs *  rhs; break;
                case 12:
                    if (rhs == 0) {
                        pp_diag(g_pp_line, pp_expr_col(op_pos), 39,
                                DIAG_SEV_ERROR, 0, 0, 0);
                        lhs = 0;
                    } else lhs = lhs / rhs;
                    break;
                case 13: lhs = lhs << rhs; break;
                case 14: lhs = lhs >> rhs; break;
                case 15: lhs = lhs &  rhs; break;
                case 16: lhs = lhs |  rhs; break;
                case 17: lhs = lhs ^  rhs; break;
                case 18:
                    if (rhs == 0) {
                        /* Measured: armcc has a separate code for "%" (#179)
                         * and points the caret at the "%". */
                        pp_diag(g_pp_line, pp_expr_col(op_pos), 179,
                                DIAG_SEV_ERROR, 0, 0, 0);
                        lhs = 0;
                    } else lhs = lhs % rhs;
                    break;
                default: break;
            }
        }
    }
    return lhs;
}

static int eval_pp_expr(const char *s) {
    expr_p = s;
    return eval_expr(0) ? 1 : 0;
}

/* Current source line counter; updated during pre-processing for __LINE__. */
static int g_cur_line;
/* Macro-expansion recursion flag (used to limit depth). */
static int g_macro_expand;
/* C99 __DATE__/__TIME__: cached once in preproc_process via ark_get_date_time
 * so that all references in the same translation unit return a stable value. */
static char g_build_date[12];
static char g_build_time[9];
/* 用户指定的覆盖值（--build-date/--build-time/--source-date-epoch）。空串表示
 * 没有覆盖，此时沿用平台层的 ark_get_date_time。 */
static char g_build_date_override[12];
static char g_build_time_override[9];

#if ARKCC_FEATURE_BUILD_TIME
/* 校验并保存覆盖值。日期形如 "Nov  6 2026"（11 字符），时间 "12:34:56"（8 字符）。
 * 只做格式校验，不校验日期是否真实存在——把 2 月 30 日写进去是用户的事，
 * 但长度或分隔符不对会让后面的代码误读，必须挡住。 */
int preproc_set_build_time(const char *date, const char *time) {
    int i;
    if (date) {
        int n = ark_strlen(date);
        if (n != 11) return 0;
        if (date[3] != ' ' || date[6] != ' ') return 0;
        if (date[7] == 0 || date[8] == 0) return 0;
        for (i = 0; i < 11; i++) g_build_date_override[i] = date[i];
        g_build_date_override[11] = 0;
    }
    if (time) {
        int n = ark_strlen(time);
        if (n != 8) return 0;
        if (time[2] != ':' || time[5] != ':') return 0;
        for (i = 0; i < 8; i++) g_build_time_override[i] = time[i];
        g_build_time_override[8] = 0;
    }
    return 1;
}
#endif

static void process(const char *src, char *out, int *out_len, int out_cap,
                    int is_file);

/* One aggregate byte buffer per live process() keeps outer arguments stable
 * during nested rescans. Byte storage never multiplies by argument count. */
static const char *parse_macro_args(const char *p, char **args, int *parg_count,
                                    int max_args, const char *macro_name) {
    int paren = 1, n = 0, used = 0, slot = g_rescan_top - 1;
    int quote = 0, escaped = 0;
    char *storage;
    *parg_count = 0;
    if (*p != '(') return p;
    if (slot < 0 || slot >= PP_RESCAN_MAX_SLOTS) {
        pp_report_scratch_exhausted(); return p;
    }
    if (!pp_stream_args[slot])
        pp_stream_args[slot] = (char *)mem_pool_alloc(XH_PP_STREAM_SCRATCH);
    storage = pp_stream_args[slot]; args[0] = storage; p++;
    while (*p) {
        char c = *p++;
        int delimiter = 0;
        if (quote) {
            if (escaped) escaped = 0;
            else if (c == '\\') escaped = 1;
            else if (c == quote) quote = 0;
        } else if (c == '/' && (*p == '*' || *p == '/')) {
            int block = *p++ == '*';
            if (block) {
                while (*p && !(p[0] == '*' && p[1] == '/')) p++;
                if (*p) p += 2;
            } else while (*p && *p != '\n') p++;
            c = ' ';
        } else if (c == '"' || c == '\'') quote = c;
        else if (c == '(') paren++;
        else if (c == ')') { paren--; delimiter = paren == 0; }
        else if (c == ',' && paren == 1) delimiter = 1;
        if (delimiter) {
            if (used >= XH_PP_STREAM_SCRATCH) goto byte_limit;
            storage[used++] = 0; n++;
            if (paren == 0) { *parg_count = n; return p; }
            if (n >= max_args) {
                char limit[12]; pp_stream_failed = 1;
                pp_diag_msg(g_pp_line, 0, DIAG_SEV_ERROR,
                    "macro argument exceeds count limit: macro '%s' requires more than %s arguments",
                    macro_name, diag_num(limit, max_args));
                return p;
            }
            args[n] = storage + used;
            while (*p == ' ' || *p == '\t') p++;
            continue;
        }
        if (used >= XH_PP_STREAM_SCRATCH - 1) goto byte_limit;
        storage[used++] = c;
    }
    pp_stream_failed = 1;
    pp_diag_msg(g_pp_line, 0, DIAG_SEV_ERROR,
                "unterminated macro argument list for '%s'", macro_name, 0);
    return p;
byte_limit:
    {
        char limit[12]; pp_stream_failed = 1;
        pp_diag_msg(g_pp_line, 0, DIAG_SEV_ERROR,
            "macro arguments exceed %s bytes of aggregate storage for '%s'",
            diag_num(limit, XH_PP_STREAM_SCRATCH), macro_name);
    }
    return p;
}

/* Paste operands use unexpanded tokens with argument-edge whitespace removed.
 * Ordinary substitution is prescanned; the caller rescans the complete result. */
static void pp_put_raw_argument(const char *arg, char *out, int *len, int cap) {
    const char *end;
    while (*arg == ' ' || *arg == '\t' || *arg == '\r' || *arg == '\n') arg++;
    end = arg + ark_strlen(arg);
    while (end > arg && (end[-1] == ' ' || end[-1] == '\t' ||
                         end[-1] == '\r' || end[-1] == '\n')) end--;
    while (arg < end) buf_putc(out, len, cap, *arg++);
}

/* Substitute macro body using the params (matched by name) and the actual args.
 * For variadic macros, args[param_count..] are concatenated into __VA_ARGS__. */
static void expand_func_macro(Macro *m, char **args, int argc,
                              char *out, int *out_len, int out_cap) {
    const char *p = m->body;
    int paste_right = 0;
    while (*p) {
        if (*p == '#' && p[1] == '#') {
            paste_right = 1;
            /* token concatenation */
            const char *after_hash;
            p += 2;
            /* Trim trailing whitespace in the output buffer. */
            while (*out_len > 0 && (out[*out_len - 1] == ' ' || out[*out_len - 1] == '\t'))
                (*out_len)--;
            while (*p == ' ' || *p == '\t') p++;
            /* GNU extension: ,##__VA_ARGS__ deletes the comma when __VA_ARGS__ is empty. */
            after_hash = p;
            if (m->is_variadic &&
                after_hash[0] == '_' && after_hash[1] == '_' &&
                after_hash[2] == 'V' && after_hash[3] == 'A' &&
                after_hash[4] == '_' && after_hash[5] == 'A' &&
                after_hash[6] == 'R' && after_hash[7] == 'G' &&
                after_hash[8] == 'S' && after_hash[9] == '_' &&
                after_hash[10] == '_') {
                /* __VA_ARGS__ is empty. */
                if (argc <= m->param_count) {
                    /* Strip the leading comma (GNU comma-deletion). */
                    while (*out_len > 0 && (out[*out_len - 1] == ' ' || out[*out_len - 1] == '\t'))
                        (*out_len)--;
                    if (*out_len > 0 && out[*out_len - 1] == ',')
                        (*out_len)--;
                    p += 11;  /* consume __VA_ARGS__ */
                    continue;
                }
            }
            continue;
        }
        if (*p == '#' && p[1] != '#') {
            /* Whitespace between # and its parameter is permitted. */
            const char *q = p + 1;
            char nm[64];
            int nl = 0;
            while (*q == ' ' || *q == '\t') q++;
            while (is_alnum(*q) && nl < 63) { nm[nl++] = *q++; }
            nm[nl] = 0;
            /* Try to match a parameter name. */
            {
                int i;
                int found = -1;
                for (i = 0; i < m->param_count; i++)
                    if (ark_streq(m->params[i], nm)) { found = i; break; }
                if (found >= 0 && found < argc) {
                    buf_putc(out, out_len, out_cap, '"');
                    buf_put_stringified(out, out_len, out_cap, args[found]);
                    buf_putc(out, out_len, out_cap, '"');
                    p = q;
                    continue;
                }
            }
            buf_putc(out, out_len, out_cap, *p++);
            continue;
        }
        if (is_alpha(*p)) {
            const char *st = p;
            char nm[64];
            int nl = 0;
            int matched = -1;
            int i, raw;
            const char *next;
            while (is_alnum(*p) && nl < 63) { nm[nl++] = *p++; }
            nm[nl] = 0;
            /* Either adjacent ## suppresses argument prescan (C99 6.10.3.1). */
            next = p;
            while (*next == ' ' || *next == '\t') next++;
            raw = paste_right || (next[0] == '#' && next[1] == '#');
            paste_right = 0;
            /* C99 variadic: __VA_ARGS__ references all args after the named ones. */
            if (m->is_variadic && ark_streq(nm, "__VA_ARGS__")) {
                int vi;
                for (vi = m->param_count; vi < argc; vi++) {
                    if (vi > m->param_count)
                        buf_puts(out, out_len, out_cap, ", ");
                    if (raw) pp_put_raw_argument(args[vi], out, out_len, out_cap);
                    else process(args[vi], out, out_len, out_cap, 0);
                }
                continue;
            }
            for (i = 0; i < m->param_count; i++)
                if (ark_streq(m->params[i], nm)) { matched = i; break; }
            if (matched >= 0 && matched < argc) {
                if (raw) pp_put_raw_argument(args[matched], out, out_len, out_cap);
                else process(args[matched], out, out_len, out_cap, 0);
            } else {
                int k;
                for (k = 0; k < nl; k++) buf_putc(out, out_len, out_cap, st[k]);
            }
            continue;
        }
        if (*p == '"' || *p == '\'') {
            char q = *p;
            buf_putc(out, out_len, out_cap, *p++);
            while (*p && *p != q) {
                if (*p == '\\' && p[1]) {
                    buf_putc(out, out_len, out_cap, *p++);
                }
                buf_putc(out, out_len, out_cap, *p++);
            }
            if (*p) buf_putc(out, out_len, out_cap, *p++);
            continue;
        }
        buf_putc(out, out_len, out_cap, *p++);
    }
}

static int handle_if(const char *expr_text) {
    return eval_pp_expr(expr_text) ? 1 : 0;
}

/* #pragma diag_suppress <n>[, <n>...]  and  #pragma diag_default <n>...
 * armcc also has diag_warning / diag_error, which *change* a message's
 * severity; arkc does not implement severity remapping, so those are left
 * alone rather than half-honoured. */
static void handle_pragma_diag(const char *r) {
    char word[32];
    int n = 0;
    int suppress;

    while (*r && is_alnum(*r) && n < 31) word[n++] = *r++;
    word[n] = 0;
    if (ark_streq(word, "diag_suppress")) suppress = 1;
    else if (ark_streq(word, "diag_default")) suppress = 0;
    else return;

    for (;;) {
        while (*r == ' ' || *r == '\t' || *r == ',') r++;
        if (*r < '0' || *r > '9') break;
        {
            int code = 0;
            while (*r >= '0' && *r <= '9') { code = code * 10 + (*r - '0'); r++; }
            if (suppress) diag_pragma_suppress(code);
            else          diag_pragma_default(code);
        }
    }
}


/* Translation phases 1/2 precede lexical chunking. Lookahead is <=3 raw
 * bytes. A splice is represented by a space for legacy byte compatibility. */
static int pp_stream_char(PpStreamFrame *f) {
    unsigned char a,b,c;
    int r = xh_source_consume(&f->reader,&a);
    if (r == XH_SOURCE_EOF) return -1;
    if (r < 0 || !a) { f->failed=1; return -1; }
#if ARKCC_FEATURE_TRIGRAPH
    if (g_config.enable_trigraph && a=='?' &&
        xh_source_peek(&f->reader,0,&b)==1 && b=='?' &&
        xh_source_peek(&f->reader,1,&c)==1) {
        const char *keys="=(/)'<>!-", *vals="# [\\]^{ }|~";
        int k; (void)vals;
        for(k=0;keys[k];k++) if(c==(unsigned char)keys[k]) {
            static const char replacements[]={'#','[','\\',']','^','{','}','|','~'};
            xh_source_consume(&f->reader,&b); xh_source_consume(&f->reader,&c);
            a=(unsigned char)replacements[k]; break;
        }
    }
#endif
    if(a=='\\' && xh_source_peek(&f->reader,0,&b)==1 &&
       (b=='\n' || (b=='\r' && xh_source_peek(&f->reader,1,&c)==1 && c=='\n'))) {
        xh_source_consume(&f->reader,&b);
        if(b=='\r') xh_source_consume(&f->reader,&c);
        f->spliced=1;
        return ' ';
    }
    return a;
}
/* Read one logical unit. Macro invocations remain balanced across physical
 * lines; comments can return many chunks without ever filling a logical line.
 * Directive comments are replaced by one space while being consumed. */
static int pp_stream_fill(PpStreamFrame *f) {
    int n=0, c, prev=f->start, only_ws=1, closed_comment=0;
    f->origin=f->reader.offset; f->line=(int)f->reader.line;
    f->unit_line_prefix=f->physical_nonspace;
    f->directive=0;f->splice_count=0;f->spliced=0;
    while((c=f->raw_pending ? f->raw_pending : pp_stream_char(f))>=0) {
        closed_comment=0;
        f->raw_pending=0;
        if(f->spliced) {
            if(f->splice_count>=1024){f->failed=2;break;}
            f->splice_positions[f->splice_count++]=(uint16_t)n;f->spliced=0;
        }
        if(c!=' ' && c!='\t' && c!='\r')f->whitespace_known=0;
        if(f->long_whitespace && (c==' ' || c=='\t' || c=='\r'))continue;
        if(f->long_whitespace)f->long_whitespace=0;
        if(n>=XH_PP_STREAM_SCRATCH-2 && !f->directive) {
            if(only_ws && !f->quote && !f->balance && !f->block_comment && !f->line_comment) {
                /* A whitespace run is not a token. Inspect its bounded-storage
                 * tail before emitting: directive indentation must disappear
                 * exactly as it does in the memory preprocessor. */
                uint32_t offset=f->reader.offset;unsigned char next=(unsigned char)c;
                if(f->whitespace_known){f->raw_pending=c;break;}
                while(next==' ' || next=='\t' || next=='\r') {
                    int status=xh_source_read_byte(&f->reader,offset,&next);
                    if(status!=XH_SOURCE_OK)break;
                    offset++;
                }
                if(next=='#') {
                    n=0;f->long_whitespace=1;
                    if(c==' ' || c=='\t' || c=='\r')continue;
                    f->long_whitespace=0;
                } else { f->whitespace_known=1;f->raw_pending=c;break; }
            }
            else if(f->block_comment || f->line_comment) { f->raw_pending=c; break; }
            else { f->failed=2; break; }
        }
        if(c=='\n' || c=='\r')f->physical_nonspace=0;
        else if(c!=' ' && c!='\t')f->physical_nonspace=1;
        if(f->line_comment) {
            if(c=='\n') { f->line_comment=0; }
        } else if(f->block_comment) {
            if(prev=='*' && c=='/') { f->block_comment=0; closed_comment=1; }
            /* A closing comment slash cannot start a new comment opener. */
            if(f->directive) { prev=closed_comment ? 0 : c; continue; }
        } else if(f->quote) {
            if(f->escape) f->escape=0;
            else if(c=='\\') f->escape=1;
            else if(c==f->quote) f->quote=0;
        } else {
            if(c=='#' && only_ws) {
                f->directive=1;
                /* Indentation is discarded by directive processing anyway;
                 * it must not consume the directive's semantic scratch. */
                if(n>XH_PP_STREAM_SCRATCH/2)n=0;
            }
            if(c=='"' || c=='\'') f->quote=c;
            if(prev=='/' && (c=='*' || c=='/')) {
                if(c=='*')f->block_comment=1;
                else f->line_comment=1;
                if(f->directive) {
                    if(n)n--;
                    f->text[n++]=' ';
                    /* Neither opener byte belongs to the comment's content. */
                    prev=0;
                    continue;
                }
            }
            if(c=='(') f->balance++;
            if(c==')' && f->balance>0) f->balance--;
        }
        if(c!=' ' && c!='\t' && c!='\r') only_ws=0;
        if(f->directive && (f->block_comment || f->line_comment)) {
            prev=c; continue;
        }
        if(n>=XH_PP_STREAM_SCRATCH-2) { f->failed=2; break; }
        f->text[n++]=(char)c;
        prev=c;
        if(closed_comment && !f->directive && !f->balance)break;
        if(c=='\n' && !f->block_comment && !f->quote &&
           (f->directive || f->balance==0)) {
            int j=n-1,k=0;char name[64];Macro *m;
            if(f->directive){f->balance=0;break;}
            while(j>=0 && (f->text[j]==' ' || f->text[j]=='\t' || f->text[j]=='\r' || f->text[j]=='\n'))j--;
            while(j>=0 && is_alnum(f->text[j]))j--;
            j++;
            while(j<n && is_alnum(f->text[j]) && k<63)name[k++]=f->text[j++];
            name[k]=0;m=find_macro(name);
            /* Keep a possible function macro and its following argument list
             * together across a newline (including object aliases). */
            if(m) {
                unsigned char b;uint32_t look=0;
                while(look<XH_PP_STREAM_WINDOW && xh_source_peek(&f->reader,look,&b)==1 &&
                    (b==' ' || b=='\t' || b=='\r' || b=='\n'))look++;
                if(look<XH_PP_STREAM_WINDOW && xh_source_peek(&f->reader,look,&b)==1 && b=='(')continue;
            }
            break;
        }
    }
    f->start=(f->block_comment || f->line_comment) ? prev : 0;
    f->text[n]=0;
    {
        const char *observed=f->text;
        if(f->origin==0 && (unsigned char)observed[0]==0xef &&
            (unsigned char)observed[1]==0xbb && (unsigned char)observed[2]==0xbf)observed+=3;
        pp_guard_feed(&f->guard_scan,observed);
    }
    return n;
}
static void pp_stream_run(const char *path, char *out, int *out_len, int cap);
/* Main processing entry point.
 *
 * is_file separates a real file from a macro body being rescanned: only a real
 * file has a file identity, line numbers of its own, and can be left with an
 * unclosed #if at its end. */
static void process(const char *src, char *out, int *out_len, int out_cap,
                    int is_file) {
    PpStreamFrame *stream = (pp_stream_mode && is_file && !src) ? pp_stream_current : 0;
    const char *p = stream ? stream->text : src;
    const char *outer_file = g_pp_file;   /* the file our caller was reading */
    /* One scratch slot per live process() invocation (see pp_rescan_buf). */
    int scratch = pp_scratch_reserve();
    /* Skip UTF-8 BOM (EF BB BF) if present at start of file. */
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }
    /* Conditional compilation stack: tracks both taken state and skip mask. */
    int cond_stack[32];
    int cond_taken[32];   /* parent already-taken mask for skipping branches */
    int cond_line[32];    /* line of the #if that opened each level */
    int cond_else[32];    /* an #else was already seen at this level */
    int cond_top = 0;
    int active = 1;
    int saved_line = g_cur_line;
    int line_no = stream ? stream->line : 1;

#define ACTIVE() (active)

    for (;;) {
        if (!*p && stream) {
            if (!pp_stream_fill(stream)) break;
            p=stream->text; line_no=stream->line;
        }
        if (!*p || pp_stream_failed) break;
        /* C99 phase 2: line continuation (backslash-newline) is removed
         * before any other processing. This applies to all code, not just
         * macro definitions (e.g. multi-line if statements in HAL sources). */
        if (*p == '\\' && (p[1] == '\n' || (p[1] == '\r' && p[2] == '\n'))) {
            p += (p[1] == '\r') ? 3 : 2;
            line_no++;
            if (ACTIVE()) buf_putc(out, out_len, out_cap, ' ');
            continue;
        }

        /* Detect directive lines (lines whose first non-ws char is '#'). */
        const char *line_start = p;
        const char *q;
        int is_pp_line = 0;
        if (is_file) { g_pp_line_start = line_start; g_pp_line = line_no; }
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#') {
            is_pp_line = 1;
            if(stream) {
                const char *before=line_start;
                while(before>stream->text && before[-1]!='\n' && before[-1]!='\r') {
                    before--;
                    if(*before!=' ' && *before!='\t') {is_pp_line=0;break;}
                }
                if(before==stream->text && stream->unit_line_prefix)is_pp_line=0;
                if(!is_pp_line)p=line_start;
            }
        } else {
            p = line_start;
        }

        if (is_pp_line) {
            char cmd[16];
            int n = 0;
            q = p + 1;
            while (*q == ' ' || *q == '\t') q++;
            while (*q && is_alpha(*q) && n < 15) cmd[n++] = *q++;
            cmd[n] = 0;
            while (*q == ' ' || *q == '\t') q++;

            if (ark_streq(cmd, "define") && ACTIVE()) {
                char name[64];
                int nl = 0;
                int is_fn = 0;
                int is_variadic = 0;
                char **params = 0;
                int pc = 0;
                int pc_cap = 0;
                char  body_small[4096];
                char *body = body_small;
                char *body_heap = 0;
                int   bcap = (int)sizeof(body_small);
                int   bl = 0;
                int   truncated = 0;
                const char *name_start = q;   /* 重定义告警的插入记号要指向宏名 */
                while (*q && is_alnum(*q) && nl < 63) name[nl++] = *q++;
                name[nl] = 0;
                if (nl == 0) {
                    pp_diag(g_pp_line, pp_col(q), 40, DIAG_SEV_ERROR, 0, 0, 0);
                }
                if (*q == '(') {
                    is_fn = 1;
                    q++;
                    for (;;) {
                        char pname[64];
                        int pl = 0;
                        while (*q == ' ' || *q == '\t') q++;
                        if (*q == ')') { q++; break; }
                        /* C99 variadic: ... declares __VA_ARGS__. */
                        if (*q == '.' && q[1] == '.' && q[2] == '.') {
                            q += 3;
                            is_variadic = 1;
                            while (*q == ' ' || *q == '\t') q++;
                            if (*q == ')') q++;
                            break;
                        }
                        while (*q && is_alnum(*q) && pl < 63) pname[pl++] = *q++;
                        pname[pl] = 0;
                        if (pl > 0) {
                            if (pc >= pc_cap) {
                                int nc = pc_cap ? pc_cap * 2 : 4;
                                params = (char **)mem_realloc(params, pc_cap * (int)sizeof(char*), nc*(int)sizeof(char*));
                                pc_cap = nc;
                            }
                            params[pc++] = mem_strdup(pname);
                        }
                        while (*q == ' ' || *q == '\t') q++;
                        if (*q == ',') { q++; continue; }
                        if (*q == ')') { q++; break; }
                        break;
                    }
                }
                while (*q == ' ' || *q == '\t') q++;
                while (*q && *q != '\n') {
                    /* Line continuation via trailing backslash-newline.
                     * Handle both Unix (\n) and Windows (\r\n) line endings. */
                    if (*q == '\\' && (q[1] == '\n' || (q[1] == '\r' && q[2] == '\n'))) {
                        q += (q[1] == '\r') ? 3 : 2;
                        line_no++;
                        if (!body_put(&body, &bl, &bcap, &body_heap, ' ')) { truncated = 1; break; }
                        continue;
                    }
                    /* Literal contents are not comment openers. */
                    if (*q == '"' || *q == '\'') {
                        char literal_quote = *q;
                        if (!body_put(&body, &bl, &bcap, &body_heap, *q++)) { truncated=1; break; }
                        while (*q && *q != '\n') {
                            char literal_char = *q++;
                            if (!body_put(&body, &bl, &bcap, &body_heap, literal_char)) { truncated=1; break; }
                            if (literal_char == '\\' && *q) {
                                if (!body_put(&body, &bl, &bcap, &body_heap, *q++)) { truncated=1; break; }
                            } else if (literal_char == literal_quote) break;
                        }
                        if (truncated) break;
                        continue;
                    }
                    /* Strip comments from macro body (C99 phase 3: comments -> space).
                     * Without this, a body like "1 / star comment star /" would leave
                     * the slash-star sequence in the body, which eval_pp_expr later
                     * mis-reads as division-by-star, making the macro evaluate to 0. */
                    if (*q == '/' && q[1] == '*') {
                        q += 2;
                        while (*q && !(*q == '*' && q[1] == '/')) {
                            if (*q == '\n') line_no++;
                            q++;
                        }
                        if (*q == '*' && q[1] == '/') q += 2;
                        if (!body_put(&body, &bl, &bcap, &body_heap, ' ')) { truncated = 1; break; }
                        continue;
                    }
                    if (*q == '/' && q[1] == '/') {
                        /* Line comment: rest of line is comment */
                        break;
                    }
                    if (!body_put(&body, &bl, &bcap, &body_heap, *q++)) { truncated = 1; break; }
                }
                if (truncated) {
                    char cap_s[12];
                    /* 这是 arkc 自己的容量上限，没有 armcc 编号可借。 */
                    pp_diag_msg(g_pp_line, 0, DIAG_SEV_WARNING,
                                "macro '%s' body truncated at %s bytes (ARKCC_MACRO_BODY_MAX)",
                                nl > 0 ? name : "?", diag_num(cap_s, ARKCC_MACRO_BODY_MAX));
                }
                /* If macro body was truncated (exceeded buffer), consume the rest of
                 * the macro definition (including line continuations) to avoid emitting
                 * the remaining body as regular code. */
                while (*q) {
                    if (*q == '\\' && (q[1] == '\n' || (q[1] == '\r' && q[2] == '\n'))) {
                        q += (q[1] == '\r') ? 3 : 2;
                        line_no++;
                        continue;
                    }
                    if (*q == '\n') break;
                    q++;
                }
                while (bl > 0 && (body[bl-1] == ' ' || body[bl-1] == '\t' || body[bl-1] == '\r')) bl--;
                body[bl] = 0;
                if (nl > 0) {
#if ARKCC_FEATURE_MACRO_REDEF_CHECK
                    /* 注意：要在 add_* 之前调用，否则比的是自己。 */
                    check_macro_redef(g_pp_line, pp_col(name_start), name, is_fn,
                                      is_variadic, params, pc, body);
#endif
                    if (is_fn) add_func_macro_at(name, params, pc, is_variadic, body, g_pp_line);
                    else add_object_macro_at(name, body, g_pp_line);
                }
            }
            else if (ark_streq(cmd, "undef") && ACTIVE()) {
                char name[64];
                int nl = 0;
                while (*q && is_alnum(*q) && nl < 63) name[nl++] = *q++;
                name[nl] = 0;
                if (nl > 0) remove_macro(name);
                else pp_diag(g_pp_line, pp_col(q), 40, DIAG_SEV_ERROR, 0, 0, 0);
            }
            else if (ark_streq(cmd, "include") && ACTIVE()) {
                char path[256];
                int pl = 0;
                char quote;
                if (*q != '"' && *q != '<') {
                    /* Measured: "#13: expected a file name" with the caret one
                     * past the end of the directive. */
                    pp_diag(g_pp_line, pp_col(q), 13, DIAG_SEV_ERROR, 0, 0, 0);
                } else {
                    quote = (*q == '<') ? '>' : '"';
                    q++;
                    while (*q && *q != quote && pl < 255) path[pl++] = *q++;
                    path[pl] = 0;
                    if (*q == quote) q++;
                    if (pp_stream_mode) {
                        int rd=read_include(path,0,0,quote=='"');
                        if(rd<0) pp_diag(g_pp_line,pp_col(q),5,DIAG_SEV_ERROR,"source",path,fs_last_error());
                        else {
                            const char *caller=g_pp_file;
                            int saved_system=xh_current_system;
                            char resolved[512]; int ri;
                            for(ri=0;ri<512;ri++){resolved[ri]=xh_resolved_include[g_inc_depth][ri];if(!resolved[ri])break;}
                            dep_file_record(resolved);
                            if(!pp_guard_skip(resolved)) {
                                if(g_inc_depth>=PP_MAX_INC_DEPTH) {
                                    char d1[12],d2[12];
                                    pp_diag_msg(g_pp_line,pp_col(q),DIAG_SEV_ERROR,
                                        "include nested too deeply (%s levels, limit %s)",
                                        diag_num(d1,g_inc_depth),diag_num(d2,PP_MAX_INC_DEPTH));
                                } else {
                                    xh_current_system=xh_lookup_system;
                                    g_inc_depth++;pp_stream_run(resolved,out,out_len,out_cap);g_inc_depth--;
                                }
                            }
                            xh_current_system=saved_system;g_pp_file=caller;
                        }
                    } else if (g_inc_depth >= PP_MAX_INC_DEPTH) {
                        char d1[12], d2[12];
                        pp_diag_msg(g_pp_line, pp_col(q), DIAG_SEV_ERROR,
                                    "include nested too deeply (%s levels, limit %s)",
                                    diag_num(d1, g_inc_depth),diag_num(d2, PP_MAX_INC_DEPTH));
                    } else {
                        char *inc_buf = g_inc_bufs[g_inc_depth];
                        int rd = read_include(path, inc_buf, PP_INC_BUF, quote == '"');
                        if (rd == READ_INCLUDE_CUT) {
                            /* read_include already reported the size; adding
                             * "cannot open source input file" here would name
                             * the wrong cause. */
                        } else if (rd < 0) {
                            /* Same code and shape as a missing main input file,
                             * with the caret one past the closing quote and the
                             * reason from the file layer (measured). */
                            pp_diag(g_pp_line, pp_col(q), 5, DIAG_SEV_ERROR,
                                    "source", path, fs_last_error());
                        } else {
                            /* #1-D belongs to the file, not to this
                             * inclusion: a header read twice in one
                             * translation unit is reported once (measured:
                             * a guarded header is reported once by armcc). */
#if ARKCC_FEATURE_EOF_NL_WARN
                            if (!pp_file_already_read(path))
                                pp_check_final_newline(inc_buf, path);
#endif
                            /* Record include for -MMD dependency output. The
                             * path is mem_strdup'ed because the buffer goes out
                             * of scope after this block exits. */
#ifdef XHCC
                            dep_file_record(xh_resolved_include[g_inc_depth]);
#else
                            dep_file_record(path);
#endif
                            {
                                /* Diagnostics inside the header name the header,
                                 * not the translation unit. `path` outlives the
                                 * nested call, and the pointer is only used while
                                 * a diagnostic is being emitted. */
                                const char *caller_file = g_pp_file;
#ifdef XHCC
                                int saved_system = xh_current_system;
                                xh_current_system = xh_lookup_system;
                                g_pp_file = xh_resolved_include[g_inc_depth];
#else
                                g_pp_file = path;
#endif
                                g_inc_depth++;
                                process(inc_buf, out, out_len, out_cap, 1);
                                g_inc_depth--;
                                g_pp_file = caller_file;
#ifdef XHCC
                                xh_current_system = saved_system;
#endif
                            }
                        }
                    }
                }
            }
            else if (ark_streq(cmd, "if")) {
                int v = 0;
                char expr[512];
                int el = 0;
                const char *expr_start = q;
                int spliced = 0;
                /* '\r' ends the line too: sources here are CRLF, and letting it
                 * into the expression would make an empty one look non-empty. */
                while (*q && *q != '\n' && *q != '\r' && el < 511) {
                    /* Line continuation: backslash-newline joins lines */
                    if (*q == '\\' && (q[1] == '\n' || (q[1] == '\r' && q[2] == '\n'))) {
                        q += (q[1] == '\r') ? 3 : 2;
                        line_no++;
                        expr[el++] = ' ';
                        spliced = 1;
                        continue;
                    }
                    expr[el++] = *q++;
                }
                expr[el] = 0;
                while (el > 0 && (expr[el - 1] == ' ' || expr[el - 1] == '\t'))
                    expr[--el] = 0;
                if (el == 0) {
                    /* Measured: "#29: expected an expression" at the end of the
                     * directive line. The group still opens, so a missing
                     * #endif is reported separately. */
                    pp_diag(g_pp_line, pp_col(q), 29, DIAG_SEV_ERROR, 0, 0, 0);
                }
                pp_expr_begin(expr, expr_start, spliced);
                if (cond_top < 32) {
                    cond_stack[cond_top] = ACTIVE();
                    cond_else[cond_top] = 0;
                    cond_line[cond_top] = g_pp_line;
                    if (ACTIVE()) {
                        v = handle_if(expr);
                        cond_taken[cond_top] = v;
                        active = v;
                    } else {
                        cond_taken[cond_top] = 1; /* already inactive: pretend taken so else is skipped */
                    }
                    cond_top++;
                }
            }
            else if (ark_streq(cmd, "ifdef") || ark_streq(cmd, "ifndef")) {
                int neg = ark_streq(cmd, "ifndef");
                char name[64];
                int nl = 0;
                while (*q && is_alnum(*q) && nl < 63) name[nl++] = *q++;
                name[nl] = 0;
                if (nl == 0) {
                    pp_diag(g_pp_line, pp_col(q), 40, DIAG_SEV_ERROR, 0, 0, 0);
                }
                if (cond_top < 32) {
                    cond_stack[cond_top] = ACTIVE();
                    cond_else[cond_top] = 0;
                    cond_line[cond_top] = g_pp_line;
                    if (ACTIVE()) {
                        int defined = find_macro(name) ? 1 : 0;
                        int v = neg ? !defined : defined;
                        cond_taken[cond_top] = v;
                        active = v;
                    } else {
                        cond_taken[cond_top] = 1;
                    }
                    cond_top++;
                }
            }
            else if (ark_streq(cmd, "elif")) {
                /* The expression is collected even when the branch is already
                 * dead: armcc still checks the directive there, and reports an
                 * empty one as a warning rather than an error. */
                char expr[512];
                int el = 0;
                const char *expr_start = q;
                int spliced = 0;
                /* '\r' ends the line too: sources here are CRLF, and letting it
                 * into the expression would make an empty one look non-empty. */
                while (*q && *q != '\n' && *q != '\r' && el < 511) {
                    if (*q == '\\' && (q[1] == '\n' || (q[1] == '\r' && q[2] == '\n'))) {
                        q += (q[1] == '\r') ? 3 : 2;
                        line_no++;
                        expr[el++] = ' ';
                        spliced = 1;
                        continue;
                    }
                    expr[el++] = *q++;
                }
                expr[el] = 0;
                while (el > 0 && (expr[el - 1] == ' ' || expr[el - 1] == '\t'))
                    expr[--el] = 0;
                pp_expr_begin(expr, expr_start, spliced);

                if (cond_top == 0) {
                    pp_diag(g_pp_line, 2, 36, DIAG_SEV_ERROR, 0, 0, 0);
                } else if (cond_else[cond_top - 1]) {
                    pp_diag(g_pp_line, 2, 38, DIAG_SEV_ERROR, 0, 0, 0);
                    active = 0;
                } else if (cond_taken[cond_top - 1]) {
                    if (el == 0) {
                        pp_diag(g_pp_line, pp_col(q), 29, DIAG_SEV_WARNING,
                                0, 0, 0);
                    }
                    active = 0;
                } else if (cond_stack[cond_top - 1]) {
                    int v;
                    if (el == 0) {
                        pp_diag(g_pp_line, pp_col(q), 29, DIAG_SEV_ERROR,
                                0, 0, 0);
                    }
                    v = handle_if(expr);
                    cond_taken[cond_top - 1] = v;
                    active = v;
                } else {
                    active = 0;
                }
            }
            else if (ark_streq(cmd, "else")) {
                if (cond_top == 0) {
                    pp_diag(g_pp_line, 2, 36, DIAG_SEV_ERROR, 0, 0, 0);
                } else if (cond_else[cond_top - 1]) {
                    pp_diag(g_pp_line, 2, 38, DIAG_SEV_ERROR, 0, 0, 0);
                } else {
                    int outer = cond_stack[cond_top - 1];
                    cond_else[cond_top - 1] = 1;
                    if (cond_taken[cond_top - 1]) active = 0;
                    else if (outer) { cond_taken[cond_top - 1] = 1; active = 1; }
                    else active = 0;
                }
            }
            else if (ark_streq(cmd, "endif")) {
                if (cond_top > 0) {
                    cond_top--;
                    active = cond_stack[cond_top];
                } else {
                    pp_diag(g_pp_line, 2, 36, DIAG_SEV_ERROR, 0, 0, 0);
                }
            }
            else if (ark_streq(cmd, "error") && ACTIVE()) {
                char msg[256]; int ml = 0;
                while (*q && *q != '\n' && *q != '\r' && ml < 255) msg[ml++] = *q++;
                msg[ml] = 0;
                /* Measured: the caret sits at column 2 (just past the '#'),
                 * and the text is the rest of the line. */
                pp_diag(g_pp_line, 2, 35, DIAG_SEV_ERROR, msg, 0, 0);
            }
            else if (ark_streq(cmd, "warning") && ACTIVE()) {
                char msg[256]; int ml = 0;
                while (*q && *q != '\n' && *q != '\r' && ml < 255) msg[ml++] = *q++;
                msg[ml] = 0;
                pp_diag(g_pp_line, 2, 1215, DIAG_SEV_WARNING, msg, 0, 0);
            }
            else if (ark_streq(cmd, "pragma")) {
                /* Pragma dispatch. q points right after "pragma"; we look at the
                 * next token ("pack", "location", etc.) and forward accordingly.
                 * Recognized pragmas: pack/location/anon_unions/once/O*.
                 * #pragma location=addr is rewritten as a __at(addr) prefix so
                 *   the parser sees it as a declaration attribute. */
                const char *r = q;
                if (r[0] == 'p' && r[1] == 'a' && r[2] == 'c' && r[3] == 'k' &&
                    (r[4] == '(' || r[4] == ' ' || r[4] == '\t')) {
                    /* Hand the line through verbatim instead of applying it
                     * here.  Layout happens at PARSE time, so applying it in
                     * the preprocessor made every struct in the file see the
                     * last pragma's value: `#pragma pack(push,1) ... pop`
                     * around a struct gave sizeof 8 instead of 5.  The lexer
                     * applies the directive where it appears (type.c:
                     * type_pragma_pack). */
                    const char *z = line_start;
                    while (*z && *z != '\n' && *z != '\r') {
                        buf_putc(out, out_len, out_cap, *z);
                        z++;
                    }
                }
                /* #pragma location=addr: rewrite as __at(N) so the parser
                 *   picks it up as a declaration attribute on the next
                 *   declaration. We accept decimal and 0x.. hex forms. */
#if ARKCC_FEATURE_ARMCC_PRAGMA
                else if (r[0] == 'l' && r[1] == 'o' && r[2] == 'c' &&
                         r[3] == 'a' && r[4] == 't' && r[5] == 'i' &&
                         r[6] == 'o' && r[7] == 'n') {
                    const char *t2 = r + 8;
                    while (*t2 == ' ' || *t2 == '\t' || *t2 == '=') t2++;
                    if (*t2) {
                        unsigned addr = 0;
                        int got = 0;
                        if (t2[0] == '0' && (t2[1] == 'x' || t2[1] == 'X')) {
                            t2 += 2;
                            while ((*t2 >= '0' && *t2 <= '9') ||
                                   (*t2 >= 'a' && *t2 <= 'f') ||
                                   (*t2 >= 'A' && *t2 <= 'F')) {
                                int d;
                                if (*t2 <= '9') d = *t2 - '0';
                                else if (*t2 <= 'F') d = *t2 - 'A' + 10;
                                else d = *t2 - 'a' + 10;
                                addr = addr * 16 + (unsigned)d;
                                t2++; got = 1;
                            }
                        } else {
                            while (*t2 >= '0' && *t2 <= '9') {
                                addr = addr * 10 + (unsigned)(*t2 - '0');
                                t2++; got = 1;
                            }
                        }
                        if (got) {
                            /* Emit "__at(addr) " as a parser-visible prefix;
                             * decimal form avoids lexer NUM parsing ambiguity. */
                            buf_puts(out, out_len, out_cap, "__at(");
                            emit_int(out, out_len, out_cap, (int)addr);
                            buf_puts(out, out_len, out_cap, ") ");
                        }
                    }
                }
                /* Silently ignored armcc pragmas: arkcc does not implement
                 *   diag_warning / diag_error
                 *   arm / thumb (arkcc always emits Thumb-2)
                 *   import(__use_no_semihosting)
                 *   push / pop pragma stack (only #pragma pack uses a stack)
                 *   O0/O1/O2/O3/Ospace/Otime/optimize
                 * We emit a comment in the output to preserve line numbers. */
                else if (r[0] == 'd' && r[1] == 'i' && r[2] == 'a' && r[3] == 'g' && r[4] == '_') {
                    handle_pragma_diag(r);
                }
                else if (ark_streq(r, "arm") || ark_streq(r, "thumb")) {
                    /* #pragma arm / #pragma thumb */
                }
                else if (r[0] == 'i' && r[1] == 'm' && r[2] == 'p' && r[3] == 'o' &&
                         r[4] == 'r' && r[5] == 't') {
                    /* #pragma import(...) */
                }
                else if (ark_streq(r, "push") || ark_streq(r, "pop")) {
                    /* #pragma push / #pragma pop: armcc pragma stack. Only
                     * #pragma pack has a real stack; others are ignored. */
                }
                else if ((r[0] == 'O' && (r[1] == 0 || r[1] == ' ' || r[1] == '\t')) ||
                         (r[0] == 'O' && (r[1] == 's' || r[1] == 't')) ||
                         (r[0] == 'o' && r[1] == 'p' && r[2] == 't' && r[3] == 'i' &&
                          r[4] == 'm' && r[5] == 'i' && r[6] == 'z' && r[7] == 'e')) {
                    /* #pragma O0/O1/O2/O3/Ospace/Otime/optimize */
#endif /* ARKCC_FEATURE_ARMCC_PRAGMA */
                }
            }
            else if (ark_streq(cmd, "line")) {
                /* #line: accepted and ignored (no line remapping yet). */
            }
            else if (cmd[0] && ACTIVE()) {
                /* armcc rejects directives it does not know; a bare '#' (null
                 * directive) is legal C and stays silent. Measured: the caret
                 * sits at column 2 and the id keeps the -D tag even though the
                 * message is reported as an error. */
                pp_diag(g_pp_line, 2, 11, DIAG_SEV_ERROR, 0, 0, 0);
            }
            // skip to EOL, but properly consume multi-line slash-star comments
            // that started on the directive line (e.g. ARM HAL style
            //   #endif slash-star LSI_VALUE star-slash slash-star-bang-bla multi-line star-slash
            // Without this, an unclosed slash-star on the directive line would
            // leak the comment body into the output as raw text.
            {
                while (*q) {
                    if (*q == '/' && q[1] == '*') {
                        q += 2;
                        while (*q && !(*q == '*' && q[1] == '/')) {
                            if (*q == '\n') line_no++;
                            q++;
                        }
                        if (*q) q += 2;
                    } else if (*q == '/' && q[1] == '/') {
                        while (*q && *q != '\n') q++;
                        break;
                    } else if (*q == '\n') {
                        break;
                    } else {
                        q++;
                    }
                }
            }
            if (*q == '\n') { q++; line_no++; }
            p = q;
            buf_putc(out, out_len, out_cap, '\n'); /* preserve directive line */
            continue;
        }

        /* String/char literals: copy verbatim so macro tokens inside are not
         * re-expanded and so we honor line counting inside multi-line strings. */
        if (*p == '"' || *p == '\'') {
            char qc = *p;
            if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
            p++;
            while (*p && *p != qc) {
                if (*p == '\\' && p[1]) {
                    if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
                    p++;
                }
                if (*p == '\n') line_no++;
                if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
                p++;
            }
            if (*p) {
                if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
                p++;
            }
            continue;
        }

        if (*p == '/' && p[1] == '/') {
            for (;;) {
                if (!*p && stream) { if(!pp_stream_fill(stream))break;p=stream->text; }
                if(!*p || *p=='\n')break;
                if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
                p++;
            }
            continue;
        }
        if (*p == '/' && p[1] == '*') {
            if (ACTIVE()) { buf_putc(out, out_len, out_cap, *p); buf_putc(out, out_len, out_cap, p[1]); }
            p += 2;
            for (;;) {
                if (!*p && stream) { if (!pp_stream_fill(stream)) break; p=stream->text; }
                if (!*p || (*p == '*' && p[1] == '/')) break;
                if (stream && *p=='*' && !p[1]) {
                    if(ACTIVE())buf_putc(out,out_len,out_cap,*p);
                    if(!pp_stream_fill(stream)){p=stream->text;break;}
                    p=stream->text;
                    if(*p=='/') { if(ACTIVE())buf_putc(out,out_len,out_cap,*p); p++; break; }
                    continue;
                }
                if (*p == '\n') line_no++;
                if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
                p++;
            }
            if (*p) {
                if (ACTIVE()) { buf_putc(out, out_len, out_cap, *p); buf_putc(out, out_len, out_cap, p[1]); }
                p += 2;
            }
            continue;
        }

        /* Identifier: try macro expansion. */
        if (is_alpha(*p)) {
            const char *st = p;
            char name[64];
            int len = 0;
            Macro *m;
            while (is_alnum(*p) && len < 63) { name[len++] = *p++; }
            name[len] = 0;
            if (!ACTIVE()) continue;
            /* C99 _Pragma("string"): equivalent to #pragma string. We currently
             * strip the _Pragma(...) form so the parser does not have to handle
             * it; only #pragma is dispatched above. Notably this drops GCC
             * diagnostic pragmas and _Pragma("pack(1)") style pack directives;
             * the latter is rare because most code uses #pragma pack(1)
             * directly, which handle_pragma_pack already handles. */
            if (ark_streq(name, "_Pragma")) {
                const char *r = p;
                while (*r == ' ' || *r == '\t' || (stream && (*r=='\n' || *r=='\r'))) r++;
                if (*r == '(') {
                    int paren = 1;
                    r++;
                    /* Skip the parenthesized _Pragma argument up to matching ')'. */
                    while (*r && paren > 0) {
                        if (*r == '"') {
                            r++;
                            while (*r && *r != '"') {
                                if (*r == '\\' && r[1]) r += 2;
                                else r++;
                            }
                            if (*r) r++;
                        } else {
                            if (*r == '(') paren++;
                            else if (*r == ')') { paren--; if (paren == 0) { r++; break; } }
                            if (paren > 0) r++;
                        }
                    }
                    p = r;
                }
                continue;
            }
            /* armcc-style __asm void fn(){...}: copy the function body verbatim
             * because the inline-asm body contains tokens like "    #42" that
             * the macro expander would otherwise mis-handle as directives. */
            if (ark_streq(name, "__asm")) {
                /* Emit "__asm" verbatim and let the lexer/parser handle it. */
                int i;
                for (i = 0; i < len; i++) buf_putc(out, out_len, out_cap, st[i]);
                /* Look ahead for a function signature (...) ending in '{' and,
                 * if found, copy the entire braced body verbatim to avoid any
                 * expansion of operators/directives inside. */
                {
                    const char *r = p;
                    int saw_lparen = 0, saw_rparen = 0;
                    while (*r && *r != '{' && *r != ';' && *r != '"' && *r != '\'') {
                        if (*r == '(') saw_lparen = 1;
                        if (*r == ')') saw_rparen = 1;
                        r++;
                    }
                    if (*r == '{' && saw_lparen && saw_rparen) {
                        /* Copy up to '{', then copy through the matching '}' verbatim. */
                        while (p < r) {
                            if (*p == '\n') line_no++;
                            buf_putc(out, out_len, out_cap, *p);
                            p++;
                        }
                        /* Now *p == '{'; emit it and copy the brace-balanced body. */
                        buf_putc(out, out_len, out_cap, *p);
                        p++;
                        {
                            int depth = 1;
                            while (depth > 0) {
                                /* A file-pull unit may end anywhere inside the
                                 * asm body. Keep its verbatim/brace state alive
                                 * across refills so # immediates never reenter
                                 * the C directive dispatcher. */
                                if(!*p && stream) {
                                    if(!pp_stream_fill(stream))break;
                                    p=stream->text;
                                }
                                if(!*p)break;
                                if (*p == '{') depth++;
                                else if (*p == '}') {
                                    depth--;
                                    if (depth == 0) {
                                        buf_putc(out, out_len, out_cap, *p);
                                        p++;
                                        break;
                                    }
                                }
                                if (*p == '\n') line_no++;
                                buf_putc(out, out_len, out_cap, *p);
                                p++;
                            }
                        }
                        continue;
                    }
                }
                continue;
            }
            /* Predefined macros. */
            if (ark_streq(name, "__LINE__")) {
                if(stream) {
                    int si,physical=line_no;
                    for(si=0;si<stream->splice_count;si++)if(stream->splice_positions[si]<(uint16_t)(st-stream->text))physical++;
                    emit_int(out,out_len,out_cap,physical);
                } else emit_int(out, out_len, out_cap, line_no);
                continue;
            }
            if (ark_streq(name, "__FILE__")) {
                buf_putc(out, out_len, out_cap, '"');
                buf_puts(out, out_len, out_cap, g_main_file);
                buf_putc(out, out_len, out_cap, '"');
                continue;
            }
            /* Constant predefined macros use the ordinary table so command
             * -D/-U and -undef affect expansion as well as #if/defined. */
            /* C99 6.10.8: __DATE__ is "Mmm dd yyyy"; __TIME__ is "hh:mm:ss". */
            if (ark_streq(name, "__DATE__")) {
                buf_putc(out, out_len, out_cap, '"');
                buf_puts(out, out_len, out_cap, g_build_date);
                buf_putc(out, out_len, out_cap, '"');
                continue;
            }
            if (ark_streq(name, "__TIME__")) {
                buf_putc(out, out_len, out_cap, '"');
                buf_puts(out, out_len, out_cap, g_build_time);
                buf_putc(out, out_len, out_cap, '"');
                continue;
            }
            m = find_macro(name);
            if (m && is_blue_painted(name)) {
                /* C99 blue paint: do not re-expand a macro already being expanded. */
                m = 0;
            }
            if (m) {
                if (m->is_func) {
                    const char *r = p;
                    while (*r == ' ' || *r == '\t' || (stream && (*r=='\n' || *r=='\r'))) r++;
                    if (*r == '(') {
                        char *args[PP_MACRO_MAX_ARGS] = {0};
                        int argc = 0;
                        char *temp = pp_rescan_buf(scratch);
                        int temp_len = 0;
                        int drop0 = g_buf_dropped;
                        r = parse_macro_args(r, args, &argc, PP_MACRO_MAX_ARGS, m->name);
                        if (pp_stream_failed) { p = r; continue; }
                        if (temp == 0) {
                            pp_report_scratch_exhausted();
                            p = r;
                            continue;
                        }
                        /* Substitute into a temp buffer first. */
                        expand_func_macro(m, args, argc, temp, &temp_len, pp_rescan_capacity() - 1);
                        temp[temp_len] = 0;
                        /* C99 6.10.3.4: rescan the substituted token sequence
                         * for further macro expansion. The blue-paint stop-set
                         * is pushed during rescan to prevent infinite recursion;
                         * the rescan also lets nested macros expand. */
                        if (g_macro_depth < 64) {
                            const char *saved_blue = 0;
                            if (g_blue_top < PP_BLUE_STACK) {
                                g_blue_stack[g_blue_top] = m->name;
                                saved_blue = g_blue_stack[g_blue_top];
                                g_blue_top++;
                            }
                            g_macro_depth++;
                            process(temp, out, out_len, out_cap, 0);
                            g_macro_depth--;
                            if (g_blue_top > 0 && g_blue_stack[g_blue_top - 1] == saved_blue) {
                                g_blue_top--;
                            }
                        } else {
                            buf_puts(out, out_len, out_cap, temp);
                        }
                        if (g_buf_dropped != drop0) {
                            pp_report_expand_overflow(m->name);
                        }
                        if(stream){const char *lp=p;while(lp<r){if(*lp++=='\n')line_no++;}}
                        p = r;
                        continue;
                    } else {
                        /* Function-like macro without trailing (): emit verbatim. */
                        int i;
                        for (i = 0; i < len; i++) buf_putc(out, out_len, out_cap, st[i]);
                        continue;
                    }
                }
                /* Object-like macro: rescan the body for further expansion.
                 *
                 * C99 6.10.3.4p1 rescans the replacement list *together with
                 * the rest of the source file*, so with
                 *     #define REAL(x) ((x)+1)
                 *     #define ALIAS REAL
                 *     ALIAS(2)
                 * the argument list belongs to REAL. Expanding the body on its
                 * own left the parentheses behind and turned ALIAS(2) into a
                 * call to a function named REAL (unresolved at link time).
                 * A body that is exactly one identifier is the shape vendor HAL
                 * headers use for clock-source aliases
                 * (__HAL_RCC_GET_I2C1_SOURCE -> __HAL_RCC_GET_I2C123_SOURCE),
                 * so follow such a chain and, when it ends at a function-like
                 * macro whose argument list follows in the input, expand it
                 * here. Any other body is expanded alone, as before. */
                {
                    Macro *fm = m;
                    int hops = 0;
                    while (fm && !fm->is_func && hops < 8) {
                        char idb[128];
                        int n = 0;
                        const char *b = fm->body;
                        Macro *next;
                        while (*b == ' ' || *b == '\t') b++;
                        while (is_alnum(*b) && n < (int)sizeof(idb) - 1) idb[n++] = *b++;
                        while (*b == ' ' || *b == '\t') b++;
                        idb[n] = 0;
                        if (n == 0 || *b != 0 || !is_alpha(idb[0])) break;
                        if (is_blue_painted(idb)) break;
                        next = find_macro(idb);
                        if (!next || next == fm) break;
                        fm = next;
                        hops++;
                    }
                    if (fm && fm != m && fm->is_func) {
                        const char *r2 = p;
                        while (*r2 == ' ' || *r2 == '\t' || (stream && (*r2=='\n' || *r2=='\r'))) r2++;
                        if (*r2 == '(') {
                            char *args[PP_MACRO_MAX_ARGS] = {0};
                            int argc = 0;
                            char *temp = pp_rescan_buf(scratch);
                            int temp_len = 0;
                            int drop0 = g_buf_dropped;
                            const char *saved_blue = 0;
                            r2 = parse_macro_args(r2, args, &argc, PP_MACRO_MAX_ARGS, fm->name);
                            if (pp_stream_failed) { p = r2; continue; }
                            if (temp == 0) {
                                pp_report_scratch_exhausted();
                                p = r2;
                                continue;
                            }
                            expand_func_macro(fm, args, argc, temp, &temp_len,
                                              pp_rescan_capacity() - 1);
                            temp[temp_len] = 0;
                            if (g_macro_depth < 64) {
                                if (g_blue_top < PP_BLUE_STACK) {
                                    g_blue_stack[g_blue_top] = fm->name;
                                    saved_blue = g_blue_stack[g_blue_top];
                                    g_blue_top++;
                                }
                                g_macro_depth++;
                                process(temp, out, out_len, out_cap, 0);
                                g_macro_depth--;
                                if (g_blue_top > 0 &&
                                    g_blue_stack[g_blue_top - 1] == saved_blue)
                                    g_blue_top--;
                            } else {
                                buf_puts(out, out_len, out_cap, temp);
                            }
                            if (g_buf_dropped != drop0) {
                                pp_report_expand_overflow(fm->name);
                            }
                            if(stream){const char *lp=p;while(lp<r2){if(*lp++=='\n')line_no++;}}
                            p = r2;
                            continue;
                        }
                    }
                }
                if (g_macro_depth < 64) {
                    const char *saved_blue = 0;
                    if (g_blue_top < PP_BLUE_STACK) {
                        g_blue_stack[g_blue_top] = m->name;
                        saved_blue = g_blue_stack[g_blue_top];
                        g_blue_top++;
                    }
                    g_macro_depth++;
                    process(m->body, out, out_len, out_cap, 0);
                    g_macro_depth--;
                    if (g_blue_top > 0 && g_blue_stack[g_blue_top - 1] == saved_blue) {
                        g_blue_top--;
                    }
                } else {
                    buf_puts(out, out_len, out_cap, m->body);
                }
                continue;
            }
            {
                int i;
                for (i = 0; i < len; i++) buf_putc(out, out_len, out_cap, st[i]);
            }
            continue;
        }

        if (*p == '\n') line_no++;
        if (ACTIVE()) buf_putc(out, out_len, out_cap, *p);
        p++;
    }
    /* An #if left open when the file ends. Measured: armcc reports the
     * innermost open directive first and then walks outwards, each at column 2
     * of the #if line that opened it. */
    while (is_file && cond_top > 0) {
        cond_top--;
        pp_diag(cond_line[cond_top], 2, 37, DIAG_SEV_ERROR, 0, 0, 0);
    }
    g_pp_file = outer_file;
    g_cur_line = saved_line;
    pp_scratch_release();
}

#ifdef XHCC
static const char *const *xh_forced_files;
static int xh_forced_count;
char *preproc_process_forced(const char *src, const char *const *files, int count) {
    char *result;
    if (pp_reject_busy()) return pp_busy_empty;
    xh_forced_files = files; xh_forced_count = count;
    result = preproc_process(src);
    xh_forced_files = 0; xh_forced_count = 0;
    return result;
}
#endif
static int pp_initialize(void) {
    /* Note: preproc_reset() is called by compiler.c before each translation unit. */
    g_cur_line = 1;
    g_macro_expand = 1;
    /* Cache build date/time once per translation unit so all __DATE__/__TIME__
     * references return the same value (C99 6.10.8.1). */
#if ARKCC_FEATURE_BUILD_TIME
    if (g_build_date_override[0]) {
        int i;
        for (i = 0; i < 11; i++) g_build_date[i] = g_build_date_override[i];
        g_build_date[11] = 0;
    } else {
        ark_get_date_time(g_build_date, g_build_time);
    }
    if (g_build_time_override[0]) {
        int i;
        for (i = 0; i < 8; i++) g_build_time[i] = g_build_time_override[i];
        g_build_time[8] = 0;
    }
#else
    ark_get_date_time(g_build_date, g_build_time);
#endif
    /* Predefined ARM Compiler 5 (armcc) macros so existing MDK/STM32 source
     * files compile unchanged. User code may #undef these to override.
     *
     * __FILE__/__LINE__ are dynamic and are handled inline in the expander, so
     * they must NOT get a macro entry (the body would be frozen at parse time).
     *
     * __STDC__ / __ARK_CC__ / __ARK_VERSION__ are constants, and they need a
     * macro-table entry **in addition to** the inline special case: the expander
     * checks the name first and substitutes inline, but #ifdef and #if look the
     * name up in this table only. Without an entry `#ifdef __STDC__` was false
     * and `#if __STDC__` evaluated to 0 (measured 2026-11-06), which silently
     * sends every guarded code path down the wrong branch — a conformance bug
     * (C99 6.10.8.1: __STDC__ is predefined to 1), not a style issue. */
    if (!find_macro("__STDC__"))            add_object_macro("__STDC__", "1");
    if (!find_macro("__ARK_CC__"))          add_object_macro("__ARK_CC__", "1");
    if (!find_macro("__ARK_VERSION__"))     add_object_macro("__ARK_VERSION__", "\"" ARK_VERSION "\"");
    if (!find_macro("__arm__"))             add_object_macro("__arm__", "1");
    if (!find_macro("__thumb__"))           add_object_macro("__thumb__", "2");
    /* armcc 5 also accepts the no-underscore forms of __arm/__thumb. */
    if (!find_macro("__arm"))               add_object_macro("__arm", "1");
    if (!find_macro("__thumb"))             add_object_macro("__thumb", "2");
    if (!find_macro("__ARMCC_VERSION"))     add_object_macro("__ARMCC_VERSION", "5060750");
    /* armcc 5 also defines __CC_ARM (selector used by CMSIS cmsis_compiler.h
     * to distinguish armcc 4/5 from armclang 6+ which only sets __ARMCC_VERSION). */
    if (!find_macro("__CC_ARM"))            add_object_macro("__CC_ARM", "1");
    if (!find_macro("__TARGET_ARCH_7_M"))   add_object_macro("__TARGET_ARCH_7_M", "1");
    if (!find_macro("__TARGET_ARCH_7E_M"))  add_object_macro("__TARGET_ARCH_7E_M", "1");
    if (!find_macro("__TARGET_FPU_VFP"))    add_object_macro("__TARGET_FPU_VFP", "1");
    if (!find_macro("__BIG_ENDIAN"))        add_object_macro("__BIG_ENDIAN", "0");
    if (!find_macro("__LITTLE_ENDIAN__"))   add_object_macro("__LITTLE_ENDIAN__", "1");
    if (!find_macro("__sizeof_int"))        add_object_macro("__sizeof_int", "4");
    /* Pointer width follows the backend that will emit the code; a constant 4
     * is a wrong answer for x86_64 (see the target block below). */
    if (!find_macro("__sizeof_ptr"))
        add_object_macro("__sizeof_ptr", "4");
    /* C99 conformance: arkcc implements a C99 freestanding subset, so hosted=0
     * even on host builds (we provide our own libc subset for STM32). */
    if (!find_macro("__STDC_VERSION__"))    add_object_macro("__STDC_VERSION__", "199901L");
    if (!find_macro("__STDC_HOSTED__"))     add_object_macro("__STDC_HOSTED__", "0");
    /* C99 <stddef.h> derives these types; arkcc defines size_t as unsigned int,
     * ptrdiff_t as int, and wchar_t as unsigned int, matching STM32 widths. */
    if (!find_macro("__SIZE_TYPE__"))       add_object_macro("__SIZE_TYPE__", "unsigned int");
    if (!find_macro("__PTRDIFF_TYPE__"))    add_object_macro("__PTRDIFF_TYPE__", "int");
    if (!find_macro("__WCHAR_TYPE__"))      add_object_macro("__WCHAR_TYPE__", "unsigned int");
    /* armcc 5 is based on EDG front-end and uses APCS interwork ABI. __EDG__
     * is defined for EDG-based compilers (armcc 5 is one). __APCS_INTERWORK
     * is set for ARM/Thumb interworking support (always enabled in our config). */
    if (!find_macro("__EDG__"))             add_object_macro("__EDG__", "1");
    if (!find_macro("__APCS_INTERWORK"))    add_object_macro("__APCS_INTERWORK", "1");
    /* Target identity macros: exactly one __ARKCC_TARGET_* is defined so a
     * header can pick its implementation without guessing, and on a non-ARM
     * target the armcc compatibility macros added above are withdrawn -- saying
     * "__CC_ARM is defined" while emitting x86_64 is a wrong answer, and a
     * stdatomic.h that keyed off __arm__ would emit MRS on RISC-V. */
    preproc_undef("__ARKCC_TARGET_ARM");
    preproc_undef("__ARKCC_TARGET_X86");
    preproc_undef("__ARKCC_TARGET_X86_64");
    preproc_undef("__ARKCC_TARGET_RISCV32");
    preproc_undef("__ARKCC_TARGET_C");
    preproc_undef("__ARKCC_TARGET_NAME");
    if (g_target_id == 0)      add_object_macro("__ARKCC_TARGET_ARM", "1");
    else if (g_target_id == 1) add_object_macro("__ARKCC_TARGET_X86", "1");
    else if (g_target_id == 2) add_object_macro("__ARKCC_TARGET_X86_64", "1");
    else if (g_target_id == 3) add_object_macro("__ARKCC_TARGET_RISCV32", "1");
    else if (g_target_id == 4) add_object_macro("__ARKCC_TARGET_C", "1");
    {
        /* "arm", "x86", "x86_64", "riscv32" or "c" as a string literal. */
        static const char *quoted[5] = {
            "\"arm\"", "\"x86\"", "\"x86_64\"", "\"riscv32\"", "\"c\""
        };
        if (g_target_id >= 0 && g_target_id < 5)
            add_object_macro("__ARKCC_TARGET_NAME", quoted[g_target_id]);
    }
    if (g_target_id == 2) preproc_define("__sizeof_ptr", "8");
    if (g_target_id != 0) {
        /* -cpu / armcc compatibility macros only describe an ARM target. */
        preproc_undef("__arm__");
        preproc_undef("__thumb__");
        preproc_undef("__arm");
        preproc_undef("__thumb");
        preproc_undef("__ARMCC_VERSION");
        preproc_undef("__CC_ARM");
        preproc_undef("__TARGET_ARCH_7_M");
        preproc_undef("__TARGET_ARCH_7E_M");
        preproc_undef("__TARGET_FPU_VFP");
        preproc_undef("__EDG__");
        preproc_undef("__APCS_INTERWORK");
    }

#ifdef XHCC
    preproc_define("__XHCC__", "1");
    preproc_define("__STDC_VERSION__", xh_c11_mode ? "201112L" : "199901L");
    preproc_define("__STDC_HOSTED__", xh_hosted_mode ? "1" : "0");
    preproc_define("__SIZE_TYPE__", g_target_id == 2 ? "unsigned long" : "unsigned int");
    preproc_define("__PTRDIFF_TYPE__", g_target_id == 2 ? "long" : "int");
    if (xh_gcc_mode) {
        preproc_undef("__ARMCC_VERSION"); preproc_undef("__CC_ARM");
        preproc_undef("__EDG__"); preproc_undef("__APCS_INTERWORK");
        preproc_define("__GNUC__", "4"); preproc_define("__GNUC_MINOR__", "2");
        preproc_define("__GNUC_PATCHLEVEL__", "0");
    }
    if (g_target_id == 2) {
        preproc_define("__x86_64__", "1"); preproc_define("__amd64__", "1");
        preproc_define("__LP64__", "1"); preproc_define("_LP64", "1");
        preproc_define("__SIZEOF_POINTER__", "8"); preproc_define("__SIZEOF_LONG__", "8");
    } else {
        preproc_define("__SIZEOF_POINTER__", "4"); preproc_define("__SIZEOF_LONG__", "4");
        if (g_target_id == 1) preproc_define("__i386__", "1");
        if (g_target_id == 3) {
            preproc_define("__riscv", "1"); preproc_define("__riscv_xlen", "32");
            preproc_define("__riscv_float_abi_soft", "1");
        }
    }
    preproc_define("__SIZEOF_INT__", "4"); preproc_define("__SIZEOF_LONG_LONG__", "8");
#endif
#ifdef XHCC
    {
        static const char *engines[]={"arm","x86","x86_64","riscv32","c"};
        const XhTargetDescriptor *td = g_target_id == 5 ? 0 :
            xh_target_rules_get(engines[g_target_id>=0&&g_target_id<5?g_target_id:0]);
        int mi;
        if (g_target_id == 5) {
            const char *values[2] = {g_target_name, g_program_cpu};
            const char *names[2] = {"__XHCC_TARGET_ID__", "__XH_ENGINE_CPU__"};
            preproc_define("__XH_ENGINE__", "1");
            preproc_define("__ORDER_LITTLE_ENDIAN__", "1234");
            preproc_define("__ORDER_BIG_ENDIAN__", "4321");
            preproc_define("__ORDER_PDP_ENDIAN__", "3412");
            preproc_define("__BYTE_ORDER__", "__ORDER_LITTLE_ENDIAN__");
            for (mi = 0; mi < 2; ++mi) {
                char identity[68]; int k;
                identity[0] = '"';
                for (k=0; values[mi] && values[mi][k] && k<64; ++k) identity[k+1]=values[mi][k];
                identity[k+1]='"'; identity[k+2]=0;
                preproc_define(names[mi], identity);
                if (!mi) preproc_define("__ARKCC_TARGET_NAME", identity);
            }
        } else {
        if(!td)return -1;
        /* GCC-compatible order constants; byte order follows the validated
         * target descriptor. Ordered user -D/-U actions are applied below. */
        preproc_define("__ORDER_LITTLE_ENDIAN__", "1234");
        preproc_define("__ORDER_BIG_ENDIAN__", "4321");
        preproc_define("__ORDER_PDP_ENDIAN__", "3412");
        preproc_define("__BYTE_ORDER__", td->little_endian ? "__ORDER_LITTLE_ENDIAN__" : "__ORDER_BIG_ENDIAN__");
        {char identity[68];identity[0]='"';for(mi=0;td->id[mi]&&mi<64;mi++)identity[mi+1]=td->id[mi];identity[mi+1]='"';identity[mi+2]=0;preproc_define("__XHCC_TARGET_ID__",identity);}
        for(mi=0;mi<td->macro_count;mi++)preproc_define(td->macros[mi].name,td->macros[mi].value);
        }
    }
    /* -undef removes compiler/package presets, not language-standard macros
     * or required target/va internal protocol markers. User actions come last. */
    if (xh_undef_mode) {
        Macro **link = &g_macros;
        while (*link) {
            const char *name = (*link)->name;
            const char *keep[] = {"__STDC__", "__STDC_VERSION__", "__STDC_HOSTED__",
                "__FILE__", "__LINE__", "__DATE__", "__TIME__", "__XHCC_TARGET_ID__",
                "__ARKCC_TARGET_ARM", "__ARKCC_TARGET_X86", "__ARKCC_TARGET_X86_64",
                "__ARKCC_TARGET_RISCV32", "__ARKCC_TARGET_C", "__ARKCC_TARGET_NAME",
                "__ARK_VA_WORD_SLOTS", "__ARK_VA_PACKED_WORDS", "__ARK_VA_SYSV", 0};
            int k, retained = 0;
            for (k = 0; keep[k]; ++k) if (ark_streq(name, keep[k])) { retained = 1; break; }
            if (retained) link = &(*link)->next;
            else *link = (*link)->next;
        }
    }
    {
        int ai, count = xh_macro_action_count ? xh_macro_action_count : xh_macro_define_count;
        for (ai = 0; ai < count; ++ai) {
            const char *entry = xh_macro_action_count ? xh_macro_actions[ai] : xh_macro_defines[ai];
            const char *eq = 0;
            int j;
            if (xh_macro_action_count) {
                if (entry[0] == '-' && entry[1] == 'U') { preproc_undef(entry + 2); continue; }
                if (entry[0] == '-' && entry[1] == 'D') entry += 2;
            }
            for (j = 0; entry[j]; ++j) if (entry[j] == '=') { eq = entry + j; break; }
            if (eq) {
                char name[256]; int len = (int)(eq - entry), k;
                if (len >= (int)sizeof name) { pp_diag_msg(1, 1, DIAG_SEV_ERROR, "command macro name too long", 0, 0); return -1; }
                for (k = 0; k < len; ++k) name[k] = entry[k];
                name[len] = 0; preproc_define(name, eq + 1);
            } else preproc_define(entry, "1");
        }
    }
#endif
    return 0;
}

char *preproc_process(const char *src) {
    /* Static output buffer kept out of the memory pool so the bump allocator
     * has the full pool available for AST/IR/symbol tables. Single-threaded
     * compiler use means reentry between translation units is safe because
     * preproc_process completes before any pool consumer runs.
     * Placed in .ark_buf section so the linker can put it in AXI SRAM on STM32H743. */
    static char out_buf[PP_BUF_SIZE] ARK_BUFFER_SECTION;
    char *out = out_buf;
    int out_len = 0;
    const char *src_ptr = src;
    if (pp_reject_busy()) return pp_busy_empty;
    pp_busy = 1;
#if ARKCC_FEATURE_TRIGRAPH
    /* Apply trigraph translation in place before line-continuation joining.
     * The in-place pass is safe because every trigraph collapses 3 input
     * bytes into 1 output byte, so the write pointer never overtakes the
     * read pointer. The modified src is held by g_src (compiler.c) which
     * owns the storage; no other code uses the input after this. */
    if (g_config.enable_trigraph) {
        apply_trigraphs((char *)src);
        src_ptr = src;
    }
#endif
    if(pp_initialize()<0){out[0]=0;goto done;}
#if ARKCC_FEATURE_EOF_NL_WARN
    pp_check_final_newline(src_ptr,0);
#endif
#ifdef XHCC
    {
        int fi;
        for (fi = 0; !pp_stream_mode && fi < xh_forced_count; ++fi) {
            char directive[1024];
            const char *path = xh_forced_files[fi];
            int n = 0, pi;
            const char *prefix = "#include \"";
            for (pi = 0; prefix[pi]; ++pi) directive[n++] = prefix[pi];
            for (pi = 0; path[pi]; ++pi) {
                if (path[pi] == '"' || path[pi] == '\n' || path[pi] == '\r' || n >= 1018) {
                    pp_diag_msg(1, 1, DIAG_SEV_ERROR, "invalid forced include path", 0, 0);
                    out[0] = 0; goto done;
                }
                directive[n++] = path[pi] == '\\' ? '/' : path[pi];
            }
            directive[n++] = '"'; directive[n++] = '\n'; directive[n] = 0;
            xh_forced_lookup = 1;
            process(directive, out, &out_len, PP_BUF_SIZE - 1, 1);
            xh_forced_lookup = 0;
        }
    }
#endif
    if (!pp_stream_mode) process(src_ptr, out, &out_len, PP_BUF_SIZE - 1, 1);
    out[out_len] = 0;
done:
    pp_busy = 0;
    return out;
}

/* Return the list of files included during the last preproc_process call.
 * Both "... " and <...> forms are recorded; the array is filled into out
 * up to max_count entries and the actual count is returned. The caller
 * owns the storage; the strings themselves are owned by the preproc state. */
int preproc_included_count(void) {
    return g_inc_file_count;
}

int preproc_get_included_files(const char **out, int max_count) {
    int i;
    int n = g_inc_file_count;
    if (n > max_count) n = max_count;
    for (i = 0; i < n; i++) out[i] = g_inc_files[i];
    return n;
}

static void pp_stream_run(const char *path, char *out, int *out_len, int cap) {
    PpStreamFrame *saved=pp_stream_current, *f=&pp_stream_frames[g_inc_depth];
    const char *saved_file=g_pp_file;
    int k;
    { unsigned char *z=(unsigned char*)&f->guard_scan;
      for(k=0;k<(int)sizeof(f->guard_scan);k++)z[k]=0;
      f->guard_scan.prefix=1; }
    if(ark_strlen(path)>=512) { pp_stream_failed=1; return; }
    for(k=0;path[k];k++) f->path[k]=path[k]; f->path[k]=0;
    f->block_comment=f->line_comment=f->quote=f->escape=f->balance=0;
    f->unit_line_prefix=f->physical_nonspace=0;
    f->directive=f->start=f->failed=f->raw_pending=f->long_whitespace=f->whitespace_known=0;
    if(xh_source_open(f->path,f->window,sizeof(f->window),&f->reader)<0) {
        pp_diag(1,1,5,DIAG_SEV_ERROR,"source",path,fs_last_error()); pp_stream_failed=1;return;
    }
    pp_stream_current=f;g_pp_file=f->path;
    diag_set_source_file(f->path,f->path);
    f->text[0]=0;
    process(0,out,out_len,cap,1);
#if ARKCC_FEATURE_EOF_NL_WARN
    if(!f->failed && f->reader.size) {
        unsigned char last;
        if(xh_source_read_byte(&f->reader,f->reader.size-1,&last)==XH_SOURCE_OK && last!='\n' && last!='\r')
            pp_diag((int)f->reader.line,(int)f->reader.column,1,DIAG_SEV_WARNING,0,0,0);
    }
#endif
    if(f->failed) {
        pp_diag_msg((int)f->reader.line,1,DIAG_SEV_ERROR,
            f->failed==2 ? "stream preprocessing token/directive/macro invocation exceeds 8190 bytes" :
            "stream preprocessing source read failed or embedded NUL",0,0);
        pp_stream_failed=1;
    }
    if(!f->failed && !pp_stream_failed) {
        PpGuardScan *g=&f->guard_scan;
        if(g->slash) {g->slash=0;pp_guard_token(g,'/');}
        if(g->directive)pp_guard_token(g,'\n');
        if(g->state==3 && !g->block && !g->quote)pp_guard_save(f->path,g->guard);
    }
    xh_source_close(&f->reader);
    pp_stream_current=saved;g_pp_file=saved_file;
    if(saved)diag_set_source_file(saved->path,saved->path);
    else diag_clear_source_provider();
}
int preproc_stream_file(const char *path, const char *const *forced_files,
                        int forced_count, XhPpSink sink, void *context,
                        XhPpMap map, void *map_context) {
    int i,n=0,result;
    if (pp_reject_busy()) return -1;
    if(!path || !sink || forced_count<0) return -1;
    pp_busy=1;
    pp_guard_count=0;
    pp_stream_mode=1; pp_stream_failed=0;pp_stream_emitted=0;pp_stream_output_length=0;
    pp_stream_sink=sink;pp_stream_context=context;
    pp_stream_map=map;pp_stream_map_context=map_context;
    for(i=0;i<PP_RESCAN_MAX_SLOTS;i++)pp_stream_args[i]=0;
    g_rescan_gen=-1;g_rescan_top=0;g_buf_dropped=g_rescan_err_seen=0;
    if(pp_initialize()<0)pp_stream_failed=1;
    for(i=0;i<forced_count && !pp_stream_failed;i++) {
        int rd;xh_forced_lookup=1;
        rd=read_include(forced_files[i],0,0,1);xh_forced_lookup=0;
        if(rd<0){pp_diag(1,1,5,DIAG_SEV_ERROR,"source",forced_files[i],fs_last_error());pp_stream_failed=1;break;}
        dep_file_record(xh_resolved_include[0]);
        g_inc_depth=1;pp_stream_run(xh_resolved_include[0],0,&n,0);g_inc_depth=0;
        buf_putc(0,&n,0,'\n');
    }
    if(!pp_stream_failed) pp_stream_run(path,0,&n,0);
    pp_stream_flush();
    result=(pp_stream_failed || g_buf_dropped || g_rescan_err_seen) ? -1 : 0;
    pp_stream_mode=0;pp_stream_sink=0;pp_stream_context=0;
    pp_stream_map=0;pp_stream_map_context=0;pp_stream_current=0;
    g_rescan_gen=-1;
    pp_busy=0;
    return result;
}
