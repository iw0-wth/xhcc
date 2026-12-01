/* Ark C Compiler - symtab
 * Symbol table: hash table with nested scopes.
 *
 * Note: to support typedef and struct tags, the symbol table stores both
 * type names and variable names. Leaving a scope only removes higher-level
 * symbols; outer scopes are unaffected.
 */
#include "symtab.h"
#include "memory.h"
#ifdef XHCC
#include "platform.h"
#include <stdlib.h>
#endif

/* Bucket count for the per-scope symbol chain. Only affects lookup speed;
 * 128 buckets degrade to list scans on a few thousand symbols. */
#define SYM_HASH_SIZE ARK_SYM_HASH_SIZE

static Symbol *g_table[SYM_HASH_SIZE];
static int     g_current_scope;

#ifdef XHCC
/* Only containers are transient. Names, Types, parameter arrays and aliases
 * remain arena-owned, including nodes unlinked by scope exit. Stable pages
 * never grow or move, and are retained until the next whole-phase boundary. */
#ifndef ARK_SYM_SCRATCH_MAX_NODES
#define ARK_SYM_SCRATCH_MAX_NODES 8192
#endif
#if ARK_SYM_SCRATCH_MAX_NODES < 1 || ARK_SYM_SCRATCH_MAX_NODES > 8192
#error ARK_SYM_SCRATCH_MAX_NODES must be between 1 and 8192
#endif
#define SYM_SCRATCH_PAGE_NODES 64

typedef struct SymChunk {
    struct SymChunk *next;
    int used;
    Symbol nodes[SYM_SCRATCH_PAGE_NODES];
} SymChunk;

static struct {
    SymChunk *head;
    int count, capacity, generation, initialized, registered;
} g_sym_scratch;
#endif

void sym_release(void) {
    int i;
#ifdef XHCC
    SymChunk *chunk = g_sym_scratch.head;
    /* Invalidate every root before freeing anything. Never inspect a Symbol or
     * payload here: the arena may already belong to a different TU. */
    g_sym_scratch.head = 0;
    g_sym_scratch.count = g_sym_scratch.capacity = 0;
    g_sym_scratch.generation = 0;
    g_sym_scratch.initialized = 0;
#endif
    for (i = 0; i < SYM_HASH_SIZE; i++) g_table[i] = 0;
    g_current_scope = 0;
#ifdef XHCC
    while (chunk) {
        SymChunk *next = chunk->next;
        free(chunk);
        chunk = next;
    }
#endif
}

#ifdef XHCC
static void sym_scratch_fail(const char *reason) {
    ark_log("[memory] symbol scratch %s: nodes=%d capacity=%d limit=%d nodes\n",
            reason, g_sym_scratch.count, g_sym_scratch.capacity,
            ARK_SYM_SCRATCH_MAX_NODES);
    sym_release();
    ark_abort("symbol scratch failure");
    exit(1); /* Fatal platform contract; never resume with invalidated borrows. */
}

static void sym_scratch_sync(void) {
    if (g_sym_scratch.initialized &&
        g_sym_scratch.generation != mem_pool_generation()) {
        sym_scratch_fail("arena generation changed without sym_init");
    }
}

static Symbol *sym_scratch_alloc(void) {
    SymChunk *chunk;
    sym_scratch_sync();
    if (!g_sym_scratch.initialized) {
        g_sym_scratch.generation = mem_pool_generation();
        g_sym_scratch.initialized = 1;
    }
    if (g_sym_scratch.count >= ARK_SYM_SCRATCH_MAX_NODES) {
        sym_scratch_fail("node limit exceeded");
        return 0;
    }
    chunk = g_sym_scratch.head;
    if (!chunk || chunk->used == SYM_SCRATCH_PAGE_NODES) {
        /* Register before the first allocation: later arena OOM also exits
         * through this cleanup, without requiring another sym_init call. */
        if (!g_sym_scratch.registered) {
            if (atexit(sym_release)) {
                sym_scratch_fail("exit cleanup registration failed");
                return 0;
            }
            g_sym_scratch.registered = 1;
        }
        chunk = (SymChunk *)malloc(sizeof(SymChunk));
        if (!chunk) {
            sym_scratch_fail("allocation failed");
            return 0;
        }
        chunk->next = g_sym_scratch.head;
        chunk->used = 0;
        g_sym_scratch.head = chunk;
        g_sym_scratch.capacity += SYM_SCRATCH_PAGE_NODES;
    }
    g_sym_scratch.count++;
    {
        Symbol *s = &chunk->nodes[chunk->used++];
        unsigned char *bytes = (unsigned char *)s;
        int i;
        /* Preserve mem_pool_alloc's zero-fill contract for future fields too. */
        for (i = 0; i < (int)sizeof(Symbol); i++) bytes[i] = 0;
        return s;
    }
}
#else
#define sym_scratch_sync() ((void)0)
#endif

void sym_init(void) {
    sym_release();
#ifdef XHCC
    g_sym_scratch.generation = mem_pool_generation();
    g_sym_scratch.initialized = 1;
#endif
}

static unsigned sym_hash(const char *s) {
    unsigned h = 0;
    while (*s) {
        h = h * 31 + (unsigned char)*s;
        s++;
    }
    return h % SYM_HASH_SIZE;
}

void sym_enter_scope(void) { sym_scratch_sync(); g_current_scope++; }

void sym_leave_scope(void) {
    int i;
    sym_scratch_sync();
    for (i = 0; i < SYM_HASH_SIZE; i++) {
        Symbol **pp = &g_table[i];
        while (*pp) {
            if ((*pp)->scope_level >= g_current_scope) {
                *pp = (*pp)->next;
            } else {
                pp = &(*pp)->next;
            }
        }
    }
    if (g_current_scope > 0) g_current_scope--;
}

int sym_current_scope(void) { sym_scratch_sync(); return g_current_scope; }

Symbol *sym_find(const char *name) {
    unsigned h = sym_hash(name);
    Symbol *s;
    sym_scratch_sync();
    for (s = g_table[h]; s; s = s->next) {
        if (ark_streq(s->name, name)) return s;
    }
    return 0;
}

Symbol *sym_find_current(const char *name) {
    unsigned h = sym_hash(name);
    Symbol *s;
    sym_scratch_sync();
    for (s = g_table[h]; s; s = s->next) {
        if (s->scope_level == g_current_scope && ark_streq(s->name, name))
            return s;
    }
    return 0;
}

static Symbol *sym_add_impl(SymKind kind, const char *name, Type *type, int offset, int copy_name) {
    unsigned h = sym_hash(name);
    Symbol *s;
    sym_scratch_sync();
#ifdef XHCC
    s = sym_scratch_alloc();
#else
    s = (Symbol *)mem_pool_alloc(sizeof(Symbol));
#endif
    s->kind = kind;
    s->name = copy_name ? mem_strdup(name) : (char *)name;
    s->type = type;
    s->scope_level = g_current_scope;
    s->offset = offset;
    s->vla_size_off = -1;
    s->is_defined = 0;
    s->param_count = 0;
    s->is_variadic = 0;
    s->param_types = 0;
    s->is_static = 0;
    s->is_extern = 0;
    s->enum_value = 0;
    s->svc_num = 0;
    /* -1, not 0: ast.h defines smc_num == -1 as "this is a plain function",
     * and irgen's call lowering accepts any smc_num >= 0 as a real
     * __smc(n) function.  A zeroed field therefore made every symbol that
     * never had smc_num copied onto it (block-scope prototypes, see
     * irgen_stmt AST_FUNC_DECL) lower its calls to "SMC #0". */
    s->smc_num = -1;
    s->is_irq = 0;
    s->is_weak = 0;
    s->is_naked = 0;
    s->is_used = 0;
    s->is_unused = 0;
    s->is_asm_func = 0;
    s->forceinline = 0;
    s->alias_target = 0;
    s->next = g_table[h];
    g_table[h] = s;
    return s;
}

Symbol *sym_add(SymKind kind, const char *name, Type *type, int offset) {
    return sym_add_impl(kind, name, type, offset, 1);
}

Symbol *sym_add_borrowed(SymKind kind, char *name, Type *type, int offset) {
    return sym_add_impl(kind, name, type, offset, 0);
}

int sym_is_typedef(const char *name) {
    unsigned h = sym_hash(name);
    Symbol *s;
    sym_scratch_sync();
    for (s = g_table[h]; s; s = s->next) {
        if (ark_streq(s->name, name) && s->kind == SYM_TYPEDEF) return 1;
    }
    return 0;
}

/* Like sym_find but returns the first symbol with kind SYM_TYPEDEF.
 * Needed because a typedef name and a struct tag can share the same
 * identifier (e.g. typedef struct AstNode AstNode;), and sym_find
 * returns whichever was added most recently (often the struct tag). */
Symbol *sym_find_typedef(const char *name) {
    unsigned h = sym_hash(name);
    Symbol *s;
    sym_scratch_sync();
    for (s = g_table[h]; s; s = s->next) {
        if (ark_streq(s->name, name) && s->kind == SYM_TYPEDEF) return s;
    }
    return 0;
}

/* Find a struct/union tag by name, bypassing any typedef with the same
 * name that would otherwise shadow it in sym_find(). Used by
 * parse_struct_or_union so that `typedef struct AstNode AstNode;`
 * followed by `struct AstNode { ... };` completes the SAME type object
 * that the typedef points to (instead of creating a new one). */
Symbol *sym_find_tag(const char *name) {
    unsigned h = sym_hash(name);
    Symbol *s;
    sym_scratch_sync();
    for (s = g_table[h]; s; s = s->next) {
        if (ark_streq(s->name, name) &&
            (s->kind == SYM_STRUCT_TAG || s->kind == SYM_UNION_TAG)) {
            return s;
        }
    }
    return 0;
}
