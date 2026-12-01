/* Ark C Compiler - symtab.h
 * Symbol table: supports scope nesting, hash + linked-list implementation.
 */
#ifndef ARK_SYMTAB_H
#define ARK_SYMTAB_H

#include "common.h"
#include "type.h"

typedef enum {
    SYM_VAR = 0,
    SYM_FUNC,
    SYM_PARAM,
    SYM_GLOBAL,
    SYM_TYPEDEF,
    SYM_ENUM_CONST,
    SYM_STRUCT_TAG,
    SYM_UNION_TAG,
    SYM_ENUM_TAG
} SymKind;

typedef struct Symbol {
    SymKind        kind;
    char          *name;
    Type          *type;
    int            scope_level;
    int            offset;       /* local var: offset relative to fp; global/enum const: other use */
    int            vla_size_off; /* variable-length array: frame slot holding the byte count,
                                  * -1 when this symbol is not a VLA object */
    int            is_defined;
    int            param_count;
    int            is_variadic;
    Type         **param_types;  /* function parameter types (parallel to param_count) */
    int            is_static;
    int            is_extern;
    int            enum_value;
    int            svc_num;      /* __svc(n) number; 0 means non-SVC function */
    int            smc_num;      /* __smc(n) number; -1 means non-SMC function */
    int            is_irq;       /* __irq interrupt function */
    int            is_weak;      /* __weak weak symbol */
    int            is_naked;     /* __naked naked function */
    int            is_used;      /* __attribute__((used)) */
    int            is_unused;    /* __attribute__((unused)) */
    int            is_asm_func;  /* __asm whole-function body */
    int            forceinline;  /* __forceinline */
    char          *alias_target; /* __attribute__((alias("xxx"))) */
    struct Symbol *next;
} Symbol;

/* Whole-phase boundaries only: invalidate all Symbol borrows. Payload names,
 * Types, parameter arrays and aliases remain in the ordinary arena. XHCC
 * containers use stable 64-node heap pages, bounded by the build option
 * ARK_SYM_SCRATCH_MAX_NODES (default 8192, permitted range 1..8192); exhausting
 * that per-phase budget is fatal. Scope exit unlinks without reusing nodes.
 * After mem_pool_reset, call sym_init before querying an existing table.
 * Neither entry is safe while callers still borrow a Symbol pointer. */
void    sym_init(void);
/* Idempotent end-of-phase cleanup, including error/mode exits. Non-XHCC clears
 * table roots only; its containers retain their original arena ownership. */
void    sym_release(void);
void    sym_enter_scope(void);
void    sym_leave_scope(void);
int     sym_current_scope(void);
Symbol *sym_find(const char *name);
Symbol *sym_find_current(const char *name);
Symbol *sym_find_typedef(const char *name);
Symbol *sym_find_tag(const char *name);
Symbol *sym_add(SymKind kind, const char *name, Type *type, int offset);
/* Borrow an immutable AST-owned name in the current arena generation. Caller
 * keeps it valid and unchanged for the symbol lifetime, through pool reset.
 * Scope exit/sym_init do not free names. Use sym_add for temporary buffers. */
Symbol *sym_add_borrowed(SymKind kind, char *name, Type *type, int offset);
int     sym_is_typedef(const char *name);

#endif /* ARK_SYMTAB_H */
