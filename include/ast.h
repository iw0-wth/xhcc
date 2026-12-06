/* Ark C Compiler - ast.h
 * Abstract syntax tree node definitions.
 */
#ifndef ARK_AST_H
#define ARK_AST_H

#include "common.h"
#include "type.h"

typedef struct AstNode AstNode;

struct AstNode {
    AstNodeKind kind;
    Type       *type;
    int         line;
    int         col;      /* 1-based column of the anchor token; 0 = unknown.
                           * Diagnostics use it to place the caret, so only
                           * nodes built directly from an identifier token are
                           * stamped by the parser. */
    double      fval;     /* floating value; only for AST_NUM whose type is float/double */
    /* sizeof(expression) whose operand type the parser could not name yet -- a
     * member access, a dereference, a sum, anything whose type only the
     * semantic pass resolves.  The parser hands the operand over instead of
     * folding to the generic 4 (see ast_sizeof_pending); sema computes
     * u.num_val and clears this field.  NULL means "already folded". */
    AstNode    *sizeof_operand;
    /* 1 = the operand is a variable-length array, so the answer is a run-time
     * byte count that irgen reads from the slot the declaration filled.  The
     * parser used to fold it to the pointer size (8) -- a wrong answer with
     * no diagnostic.  Value 2 instead means a type-name with an evaluated
     * bound in u.sizeof_expr; it needs no array allocation. */
    int         sizeof_is_vla;
    union {
        long long num_val;
        char *name;
        struct { AstNode *left; AstNode *right; int op; } binary;
        struct { AstNode *operand; int op; int is_postfix; } unary;
        struct { AstNode *cond; AstNode *true_expr; AstNode *false_expr; } ternary;
        struct { AstNode *cond; AstNode *then_stmt; AstNode *else_stmt; } if_stmt;
        struct { AstNode *cond; AstNode *body; } while_stmt;
        struct { AstNode *init; AstNode *cond; AstNode *step; AstNode *body; } for_stmt;
        struct { AstNode **stmts; int stmt_count; int stmt_capacity; int is_decl_list; } block;
        struct {
            char    *name;
            Type    *ret_type;
            AstNode **params;
            int      param_count;
            AstNode *body;
            /* Semantic 0/1 flags share one allocation unit. Keep numeric
             * attributes below as full ints, including negative sentinels. */
            unsigned int is_external : 1;
            unsigned int is_static : 1;
            unsigned int is_variadic : 1;
            unsigned int is_irq : 1;      /* __irq function */
            unsigned int is_weak : 1;     /* __weak function */
            unsigned int is_naked : 1;    /* __naked function */
            unsigned int is_used : 1;     /* __attribute__((used)) */
            unsigned int is_unused : 1;   /* __attribute__((unused)) */
            unsigned int is_asm_func : 1; /* __asm function body */
            unsigned int forceinline : 1; /* __forceinline */
            unsigned int is_inline : 1;   /* plain inline/__inline; suppress unused-static */
            unsigned int is_softfp : 1;   /* __softfp */
            unsigned int is_constructor : 1; /* __attribute__((constructor)) */
            unsigned int is_destructor : 1;  /* __attribute__((destructor)) */
            unsigned int is_deprecated : 1;  /* __attribute__((deprecated)) */
            unsigned int is_value_in_regs : 1; /* __value_in_regs */
            unsigned int is_pure : 1;          /* __pure / __attribute__((pure)) */
            unsigned int is_unused_result : 1; /* warn_unused_result / __must_check */
            unsigned int is_const_attr : 1;    /* __attribute__((const)) */
            unsigned int is_interwork : 1;     /* __interwork */
            int      svc_num;     /* __svc(n) number; 0 = plain SVC call */
            int      pack_align;  /* #pragma pack alignment; 0 = default */
            int      smc_num;     /* __smc(n) number; -1 = not an SMC */
            int      global_reg;  /* __global_reg(n) number; -1 = not set */
            char    *alias_target;/* __attribute__((alias("xxx"))) */
            char    *asm_body;    /* __asm function body text */
        } func;
        struct {
            char    *name;
            Type    *var_type;
            AstNode *init;
            unsigned int is_global : 1;
            unsigned int is_static : 1;
            unsigned int is_extern : 1;
            unsigned int is_const : 1;   /* const: placed in .rodata */
            unsigned int has_at : 1;     /* at_addr is valid */
            unsigned int is_used : 1;    /* __attribute__((used)) */
            unsigned int is_unused : 1;  /* __attribute__((unused)) */
            unsigned int is_vla : 1;     /* var_type is a pointer; vla_size_expr is the count */
            unsigned int is_tls : 1;     /* __thread storage class */
            unsigned at_addr;    /* __at(addr) / #pragma location=addr; 0 = no fixed address */
            int      align_bytes;/* __align(n) / __attribute__((aligned(n))); 0 = default */
            int      global_reg; /* __global_reg(n) number; -1 = not set */
            char    *section;    /* section from __attribute__((section("..."))); 0 = default */
            AstNode *vla_size_expr; /* B3: element count expression of a VLA */
        } var;
        struct { AstNode *array; AstNode *index; } array_access;
        struct { char *name; AstNode **args; int arg_count; int arg_capacity; AstNode *callee; } call;
        struct { AstNode **decls; int decl_count; int decl_capacity; } program;
        struct { AstNode *obj; char *member; int is_arrow; int offset; } member;
        /* AST_SIZEOF of an array type-name: evaluate bound once, no object. */
        struct { AstNode *bound; int element_bytes; } sizeof_expr;
        struct { AstNode *expr; AstNode *body; AstNode **cases; int case_count; AstNode *default_case; } switch_stmt;
        struct { long long value; AstNode *stmt; int label_id; } case_stmt;
        struct { char *name; AstNode *stmt; } label_stmt;
        struct { AstNode **items; int item_count; int item_capacity; } init_list;       /* AST_INIT_LIST */
        struct { char *field; int index; int has_field; int has_index; AstNode *value; } init_field; /* AST_INIT_FIELD */
        struct { char *text; char *outputs; char *inputs; char *clobbers; int is_volatile; } asm_stmt;
        struct { Type *lit_type; AstNode *init; } compound_lit;      /* AST_COMPOUND_LITERAL */
        /* AST_GENERIC (C11 6.5.1.1).  The controlling expression is kept as an
         * expression because its type is unknown until sema runs; sema picks the
         * matching association and replaces this node with it, so nothing
         * downstream ever sees the construct. */
        struct {
            AstNode  *ctrl;           /* controlling expression */
            AstNode  *default_expr;   /* default association, or 0 */
            Type    **types;          /* association type-names */
            AstNode **exprs;          /* association expressions */
            int       count;
            int       cap;
        } generic;
    } u;
};

AstNode *ast_new(AstNodeKind kind, int line);
AstNode *ast_num(long long val, int line);
AstNode *ast_str(const char *content, int line);
AstNode *ast_var(const char *name, int line);
AstNode *ast_binary(int op, AstNode *left, AstNode *right, int line);
AstNode *ast_unary(int op, AstNode *operand, int line);
AstNode *ast_assign(int op, AstNode *left, AstNode *right, int line);
AstNode *ast_if(AstNode *cond, AstNode *then_stmt, AstNode *else_stmt, int line);
AstNode *ast_while(AstNode *cond, AstNode *body, int line);
AstNode *ast_for(AstNode *init, AstNode *cond, AstNode *step, AstNode *body, int line);
AstNode *ast_block(int line);
void     block_add_stmt(AstNode *block, AstNode *stmt);
AstNode *ast_func_def(char *name, Type *ret_type, AstNode **params, int param_count, AstNode *body, int line);
AstNode *ast_var_decl(char *name, Type *var_type, AstNode *init, int line);
AstNode *ast_func_call(char *name, AstNode **args, int arg_count, int line);
AstNode *ast_array_access(AstNode *array, AstNode *index, int line);
AstNode *ast_member(AstNode *obj, const char *member, int is_arrow, int line);
AstNode *ast_cast(Type *target, AstNode *expr, int line);
Type *ast_sizeof_type(void);
AstNode *ast_sizeof_val(int bytes, int line);
AstNode *ast_sizeof_pending(AstNode *operand, int line);

#endif /* ARK_AST_H */
