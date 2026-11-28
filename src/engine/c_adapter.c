#include "xh_engine_c_adapter.h"
#include <string.h>

#define NF XH_ENGINE_IR_MAX_FUNCTIONS
#define NL XH_ENGINE_IR_MAX_LOCALS
#define NC XH_ENGINE_IR_MAX_CODE
#define NB XH_ENGINE_IR_MAX_BLOCKS
#define V XH_ENGINE_IR_VOID
#define I XH_ENGINE_IR_I32
#define U XH_ENGINE_IR_U32
#define BAD UINT32_MAX
#define NAME_CAP (XH_ENGINE_IR_MAX_NAME_BYTES + 1u)

typedef struct FunctionStorage {
    uint32_t locals[NL];
    XhEngineIrInstruction code[NC];
    XhEngineIrBlock blocks[NB];
    char name[NAME_CAP];
} FunctionStorage;
struct XhEngineCModule {
    XhEngineCServices services;
    XhEngineIrModule ir;
    XhEngineIrFunction functions[NF];
    FunctionStorage storage[NF];
};
/* One isolated allocation stays below the intended 64 KiB service budget. */
typedef char ModuleStorageFits64K[(sizeof(XhEngineCModule)<65536u)?1:-1];
typedef struct Binding { const char *name; uint32_t index; unsigned depth; } Binding;
typedef struct Builder {
    XhEngineCModule *module;
    XhEngineCDiagnostic *diag;
    const AstNode *definitions[NF];
    XhEngineIrFunction *function;
    FunctionStorage *storage;
    Binding bindings[NL];
    uint32_t binding_count, current_block;
    unsigned depth, recursion;
    const AstNode *condition_root;
    int terminated, failed;
} Builder;
static int fail(Builder *b, const AstNode *n, XhEngineCStatus status, const char *message) {
    if (!b->failed && b->diag) {
        b->diag->status=status; b->diag->line=n?n->line:0;
        b->diag->column=n?n->col:0; b->diag->message=message;
    }
    b->failed=1; return 0;
}
static uint32_t scalar(Builder *b, const AstNode *n, Type *t, int allow_void) {
    if (!t) { fail(b,n,XH_ENGINE_C_INVALID,"typed sema AST required"); return BAD; }
    if (t->is_const || t->is_volatile || t->is_atomic || t->is_packed || t->align_override || t->is_vla) {
        fail(b,n,XH_ENGINE_C_UNSUPPORTED,"type qualifiers or layout attributes unsupported"); return BAD;
    }
    if (allow_void && t->kind==TYPE_VOID) return V;
    if (t->kind!=TYPE_INT || !type_is_integer(t) || type_size(t)!=4 || type_is_64bit_integer(t)) {
        fail(b,n,XH_ENGINE_C_UNSUPPORTED,"only 32-bit int and unsigned int supported"); return BAD;
    }
    return t->is_unsigned?U:I;
}
static int emit(Builder *b, const AstNode *n, uint32_t op,uint32_t t,uint32_t arg) {
    uint32_t at=b->function->code_count;
    if (at>=NC) return fail(b,n,XH_ENGINE_C_LIMIT,"instruction limit exceeded");
    if (b->terminated) return fail(b,n,XH_ENGINE_C_INVALID,"instruction after terminator");
    b->storage->code[at].opcode=op; b->storage->code[at].type=t; b->storage->code[at].operand=arg;
    b->function->code_count++;
    b->storage->blocks[b->current_block].instruction_count++;
    if (op==XH_ENGINE_IR_BRANCH || op==XH_ENGINE_IR_BRANCH_IF || op==XH_ENGINE_IR_RETURN) b->terminated=1;
    return 1;
}
static int block(Builder *b,const AstNode *n) {
    uint32_t i=b->function->block_count;
    if(i>=NB) return fail(b,n,XH_ENGINE_C_LIMIT,"block limit exceeded");
    b->storage->blocks[i].block_id=i;
    b->storage->blocks[i].first_instruction=b->function->code_count;
    b->storage->blocks[i].instruction_count=0;
    b->function->block_count++; b->current_block=i; b->terminated=0; return 1;
}
static uint32_t lookup(Builder *b,const char *name) {
    uint32_t i=b->binding_count;
    while(i) { --i; if(name && !strcmp(name,b->bindings[i].name)) return b->bindings[i].index; }
    return BAD;
}
static uint32_t function_index(Builder *b,const char *name) {
    uint32_t i;
    for(i=0;i<b->module->ir.function_count;i++) if(name && !strcmp(name,b->module->storage[i].name)) return i;
    return BAD;
}
static int var_flags(Builder *b,const AstNode *n) {
    if(n->u.var.is_global || n->u.var.is_static || n->u.var.is_extern || n->u.var.is_const ||
       n->u.var.section || n->u.var.has_at || n->u.var.align_bytes || n->u.var.is_used || n->u.var.is_unused ||
       /* ast_var_decl leaves global_reg zero on ordinary locals/params.
        * An explicit register zero spelling is unavailable to this layer. */
       n->u.var.is_vla || n->u.var.is_tls || n->u.var.global_reg>0)
        return fail(b,n,XH_ENGINE_C_UNSUPPORTED,"variable storage or attributes unsupported");
    return 1;
}
static uint32_t bind(Builder *b,const AstNode *n) {
    uint32_t t=scalar(b,n,n->u.var.var_type,0),i=b->function->local_count,j;
    if(t==BAD || !n->u.var.name || !var_flags(b,n)) return BAD;
    for(j=0;j<b->binding_count;j++) if(b->bindings[j].depth==b->depth && !strcmp(b->bindings[j].name,n->u.var.name)) {
        fail(b,n,XH_ENGINE_C_INVALID,"duplicate local in scope"); return BAD;
    }
    if(i>=NL || b->binding_count>=NL) { fail(b,n,XH_ENGINE_C_LIMIT,"local limit exceeded"); return BAD; }
    b->storage->locals[i]=t; b->function->local_count++;
    b->bindings[b->binding_count].name=n->u.var.name;
    b->bindings[b->binding_count].index=i; b->bindings[b->binding_count].depth=b->depth;
    b->binding_count++; return i;
}
/* Deliberately fold only the supported typed scalar-literal forms; never use
 * broad frontend folding to hide unsupported operations or operand types. */
static int literal_bits(Builder *b,const AstNode *n,uint32_t *bits,unsigned depth) {
    uint32_t t;
    if(!n || depth>128) return 0;
    if(n->kind!=AST_NUM && n->kind!=AST_CAST &&
       !(n->kind==AST_UNARY && n->u.unary.op==TOK_MINUS)) return 0;
    t=scalar(b,n,n->type,0);
    if(t==BAD) return 0;
    if(n->kind==AST_NUM) { *bits=(uint32_t)n->u.num_val; return 1; }
    if(!literal_bits(b,n->u.unary.operand,bits,depth+1)) return 0;
    if(n->kind==AST_UNARY) *bits=0u-*bits;
    return 1;
}
/* sizeof is already evaluated by sema. Only its resolved constant arithmetic
 * is eligible here for C's return/initializer assignment conversion. Keep the
 * ordinary literal/runtime signedness boundary unchanged. */
static int sizeof_bits(Builder *b,const AstNode *n,uint32_t *bits,int *has_sizeof,unsigned depth) {
    uint32_t left,right,t; int lhs=0,rhs=0;
    if(!n || depth>128) return 0;
    if(n->kind==AST_BINARY) {
        if(n->u.binary.op!=TOK_PLUS && n->u.binary.op!=TOK_MINUS && n->u.binary.op!=TOK_MUL) return 0;
        t=scalar(b,n,n->type,0); if(t==BAD) return 0;
        if(!sizeof_bits(b,n->u.binary.left,&left,&lhs,depth+1) ||
           !sizeof_bits(b,n->u.binary.right,&right,&rhs,depth+1)) return 0;
        if(t==I && (lhs || rhs)) {
            int64_t l=(int32_t)left,r=(int32_t)right;
            int64_t result=n->u.binary.op==TOK_PLUS?l+r:n->u.binary.op==TOK_MINUS?l-r:l*r;
            if(result<INT32_MIN || result>INT32_MAX) {
                return fail(b,n,XH_ENGINE_C_UNSUPPORTED,"signed constant arithmetic overflow");
            }
        }
        *bits=n->u.binary.op==TOK_PLUS?left+right:n->u.binary.op==TOK_MINUS?left-right:left*right;
        *has_sizeof=lhs || rhs; return 1;
    }
    if(n->kind==AST_SIZEOF) {
        t=scalar(b,n,n->type,0); if(t==BAD) return 0;
        if(n->sizeof_operand || n->sizeof_is_vla || n->u.num_val<0 ||
           (unsigned long long)n->u.num_val>UINT32_MAX) return 0;
        *bits=(uint32_t)n->u.num_val; *has_sizeof=1; return 1;
    }
    *has_sizeof=0;
    return literal_bits(b,n,bits,depth);
}
static uint32_t expression(Builder *,const AstNode *);
static uint32_t converted(Builder *b,const AstNode *n,uint32_t wanted) {
    uint32_t bits,actual; int has_sizeof=0;
    if((wanted==I || wanted==U) && sizeof_bits(b,n,&bits,&has_sizeof,0) && has_sizeof) {
        return emit(b,n,XH_ENGINE_IR_CONST,wanted,bits)?wanted:BAD;
    }
    if(b->failed) return BAD;
    actual=expression(b,n);
    if(actual!=BAD && actual!=wanted) {
        fail(b,n,XH_ENGINE_C_UNSUPPORTED,"implicit signedness conversion requires a typed cast"); return BAD;
    }
    return actual;
}
static uint32_t expression(Builder *b,const AstNode *n) {
    uint32_t t,a,c,idx,op; int i;
    if(!n) { fail(b,n,XH_ENGINE_C_INVALID,"missing expression"); return BAD; }
    if(++b->recursion>128) { fail(b,n,XH_ENGINE_C_LIMIT,"AST nesting limit exceeded"); --b->recursion; return BAD; }
    t=scalar(b,n,n->type,1);
    if(t==BAD) goto done;
    switch(n->kind) {
    case AST_SIZEOF:
        if(n->sizeof_operand || n->sizeof_is_vla || n->u.num_val<0 ||
           (unsigned long long)n->u.num_val>UINT32_MAX) goto unsupported;
        /* Successful sema has resolved the operand; no evaluation or frontend
         * pointer is carried into the neutral module. */
        if(t==V) goto unsupported;
        if(!emit(b,n,XH_ENGINE_IR_CONST,t,(uint32_t)n->u.num_val)) t=BAD;
        break;
    case AST_NUM:
        if(t==V) goto unsupported;
        if(!emit(b,n,XH_ENGINE_IR_CONST,t,(uint32_t)n->u.num_val)) t=BAD;
        break;
    case AST_VAR:
        idx=lookup(b,n->u.name);
        if(idx==BAD || b->storage->locals[idx]!=t) { fail(b,n,XH_ENGINE_C_INVALID,"unresolved or mistyped local"); t=BAD; break; }
        if(!emit(b,n,XH_ENGINE_IR_LOCAL_GET,t,idx)) t=BAD;
        break;
    case AST_CAST:
        if(literal_bits(b,n,&a,0)) {
            if(!emit(b,n,XH_ENGINE_IR_CONST,t,a)) t=BAD;
            break;
        }
        if(b->failed) { t=BAD; break; }
        a=expression(b,n->u.unary.operand);
        if(a==BAD) { t=BAD; break; }
        if(a!=t) {
            fail(b,n,XH_ENGINE_C_UNSUPPORTED,"runtime signedness cast unavailable in neutral IR"); t=BAD;
        }
        break;
    case AST_UNARY:
        if(n->u.unary.op!=TOK_MINUS || !n->u.unary.operand || n->u.unary.operand->kind!=AST_NUM) goto unsupported;
        a=scalar(b,n->u.unary.operand,n->u.unary.operand->type,0);
        if(a!=t || !emit(b,n,XH_ENGINE_IR_CONST,t,0u-(uint32_t)n->u.unary.operand->u.num_val)) t=BAD;
        break;
    case AST_BINARY:
        switch(n->u.binary.op) {
        case TOK_PLUS: op=XH_ENGINE_IR_ADD; break;
        case TOK_MINUS: op=XH_ENGINE_IR_SUB; break;
        case TOK_MUL: op=XH_ENGINE_IR_MUL; break;
        case TOK_EQ: op=XH_ENGINE_IR_EQ; break;
        case TOK_LT: op=XH_ENGINE_IR_LT; break;
        default: goto unsupported;
        }
        if((op==XH_ENGINE_IR_EQ || op==XH_ENGINE_IR_LT) && n!=b->condition_root) {
            fail(b,n,XH_ENGINE_C_UNSUPPORTED,"comparison values supported only as whole if/while conditions"); t=BAD; break;
        }
        a=expression(b,n->u.binary.left); c=converted(b,n->u.binary.right,a);
        if(a==BAD || c==BAD || a==V) { t=BAD; break; }
        if(op==XH_ENGINE_IR_EQ || op==XH_ENGINE_IR_LT) t=U;
        else if(t!=a) { fail(b,n,XH_ENGINE_C_INVALID,"binary sema result type mismatch"); t=BAD; break; }
        if(!emit(b,n,XH_ENGINE_IR_BINARY,a,op)) t=BAD;
        break;
    case AST_ASSIGN:
        if(n->u.binary.op!=TOK_ASSIGN || !n->u.binary.left || n->u.binary.left->kind!=AST_VAR) goto unsupported;
        idx=lookup(b,n->u.binary.left->u.name);
        if(idx==BAD || b->storage->locals[idx]!=t) { fail(b,n,XH_ENGINE_C_INVALID,"assignment target unresolved"); t=BAD; break; }
        if(converted(b,n->u.binary.right,t)==BAD || !emit(b,n,XH_ENGINE_IR_LOCAL_SET,t,idx) || !emit(b,n,XH_ENGINE_IR_LOCAL_GET,t,idx)) t=BAD;
        break;
    case AST_FUNC_CALL:
        if(n->u.call.callee) goto unsupported;
        idx=function_index(b,n->u.call.name);
        if(idx==BAD || lookup(b,n->u.call.name)!=BAD) { fail(b,n,XH_ENGINE_C_UNSUPPORTED,"call needs an unshadowed declared direct function"); t=BAD; break; }
        { XhEngineIrFunction *f=&b->module->functions[idx];
          if(n->u.call.arg_count<0 || (uint32_t)n->u.call.arg_count!=f->param_count || t!=f->return_type) {
              fail(b,n,XH_ENGINE_C_INVALID,"direct call signature mismatch"); t=BAD; break;
          }
          for(i=0;i<n->u.call.arg_count;i++) if(converted(b,n->u.call.args[i],f->local_types[i])==BAD) { t=BAD; break; }
          if(t!=BAD && !emit(b,n,XH_ENGINE_IR_DIRECT_CALL,t,f->symbol_id)) t=BAD;
        }
        break;
    default:
unsupported:
        fail(b,n,XH_ENGINE_C_UNSUPPORTED,"unsupported C expression"); t=BAD; break;
    }
done:
    --b->recursion; return t;
}
static int condition(Builder *b,const AstNode *n) {
    uint32_t t;
    b->condition_root=n;
    t=expression(b,n);
    b->condition_root=0;
    if(t==BAD || t==V) return fail(b,n,XH_ENGINE_C_UNSUPPORTED,"condition must be i32/u32");
    /* Compare to zero twice: normalize all scalar truth values to neutral U32. */
    return emit(b,n,XH_ENGINE_IR_CONST,t,0) && emit(b,n,XH_ENGINE_IR_BINARY,t,XH_ENGINE_IR_EQ) &&
           emit(b,n,XH_ENGINE_IR_CONST,U,0) && emit(b,n,XH_ENGINE_IR_BINARY,U,XH_ENGINE_IR_EQ);
}
static int statement(Builder *b,const AstNode *n) {
    uint32_t saved,idx,t,branch_at,join_at,then_id,exit_at,head; int i,then_term,else_term;
    if(!n) return 1;
    if(++b->recursion>128) { --b->recursion; return fail(b,n,XH_ENGINE_C_LIMIT,"AST nesting limit exceeded"); }
    /* Keep checking unreachable source too, in its own validated neutral block. */
    if(b->terminated && !block(b,n)) goto bad;
    switch(n->kind) {
    case AST_BLOCK:
        saved=b->binding_count;
        if(!n->u.block.is_decl_list) b->depth++;
        if(n->u.block.stmt_count<0 || (n->u.block.stmt_count && !n->u.block.stmts)) { fail(b,n,XH_ENGINE_C_INVALID,"invalid block"); goto bad; }
        for(i=0;i<n->u.block.stmt_count;i++) if(!statement(b,n->u.block.stmts[i])) goto bad;
        if(!n->u.block.is_decl_list) { b->binding_count=saved; b->depth--; }
        break;
    case AST_VAR_DECL:
        idx=bind(b,n); if(idx==BAD) goto bad;
        if(n->u.var.init && (converted(b,n->u.var.init,b->storage->locals[idx])==BAD || !emit(b,n,XH_ENGINE_IR_LOCAL_SET,b->storage->locals[idx],idx))) goto bad;
        break;
    case AST_RETURN:
        t=b->function->return_type;
        if((t==V && n->u.unary.operand) || (t!=V && !n->u.unary.operand)) { fail(b,n,XH_ENGINE_C_INVALID,"return value disagrees with signature"); goto bad; }
        if(t!=V && converted(b,n->u.unary.operand,t)==BAD) goto bad;
        if(!emit(b,n,XH_ENGINE_IR_RETURN,t,0)) goto bad;
        break;
    case AST_EXPR_STMT:
        if(n->u.unary.operand) {
            t=expression(b,n->u.unary.operand); if(t==BAD) goto bad;
            if(t!=V && !emit(b,n,XH_ENGINE_IR_DROP,t,0)) goto bad;
        }
        break;
    case AST_IF:
        if(!condition(b,n->u.if_stmt.cond)) goto bad;
        branch_at=b->function->code_count;
        if(!emit(b,n,XH_ENGINE_IR_BRANCH_IF,V,0) || !block(b,n)) goto bad;
        if(!statement(b,n->u.if_stmt.else_stmt)) goto bad;
        else_term=b->terminated; join_at=BAD;
        if(!else_term) { join_at=b->function->code_count; if(!emit(b,n,XH_ENGINE_IR_BRANCH,V,0)) goto bad; }
        then_id=b->function->block_count;
        b->storage->code[branch_at].operand=then_id;
        if(!block(b,n) || !statement(b,n->u.if_stmt.then_stmt)) goto bad;
        then_term=b->terminated;
        if(!then_term && !emit(b,n,XH_ENGINE_IR_BRANCH,V,b->function->block_count)) goto bad;
        if(!then_term || !else_term) {
            if(join_at!=BAD) b->storage->code[join_at].operand=b->function->block_count;
            if(!block(b,n)) goto bad;
        }
        break;
    case AST_WHILE:
        head=b->function->block_count;
        if(!emit(b,n,XH_ENGINE_IR_BRANCH,V,head) || !block(b,n) || !condition(b,n->u.while_stmt.cond)) goto bad;
        branch_at=b->function->code_count;
        if(!emit(b,n,XH_ENGINE_IR_BRANCH_IF,V,0) || !block(b,n)) goto bad;
        exit_at=b->function->code_count;
        if(!emit(b,n,XH_ENGINE_IR_BRANCH,V,0)) goto bad;
        b->storage->code[branch_at].operand=b->function->block_count;
        if(!block(b,n) || !statement(b,n->u.while_stmt.body)) goto bad;
        if(!b->terminated && !emit(b,n,XH_ENGINE_IR_BRANCH,V,head)) goto bad;
        b->storage->code[exit_at].operand=b->function->block_count;
        if(!block(b,n)) goto bad;
        break;
    default: fail(b,n,XH_ENGINE_C_UNSUPPORTED,"unsupported C statement or storage declaration"); goto bad;
    }
    --b->recursion; return 1;
bad:
    --b->recursion; return 0;
}
static int function_flags(Builder *b,const AstNode *n) {
    if(n->u.func.is_static || n->u.func.is_variadic || n->u.func.svc_num || n->u.func.is_irq ||
       n->u.func.is_weak || n->u.func.is_naked || n->u.func.pack_align || n->u.func.is_used ||
       n->u.func.is_unused || n->u.func.is_asm_func || n->u.func.forceinline || n->u.func.is_inline ||
       n->u.func.is_softfp || n->u.func.is_constructor || n->u.func.is_destructor || n->u.func.is_deprecated ||
       n->u.func.alias_target || n->u.func.asm_body || n->u.func.is_value_in_regs || n->u.func.is_pure ||
       n->u.func.is_unused_result || n->u.func.is_const_attr || n->u.func.is_interwork ||
       n->u.func.smc_num>=0 || n->u.func.global_reg>=0)
        return fail(b,n,XH_ENGINE_C_UNSUPPORTED,"function storage or attributes unsupported");
    return 1;
}
static int collect(Builder *b,const AstNode *n) {
    uint32_t idx,t,params[8],j; size_t len;
    if(!n || (n->kind!=AST_FUNC_DECL && n->kind!=AST_FUNC_DEF)) return fail(b,n,XH_ENGINE_C_UNSUPPORTED,"only function declarations and definitions supported at file scope");
    if(!function_flags(b,n)) return 0;
    t=scalar(b,n,n->u.func.ret_type,1); if(t==BAD) return 0;
    if(n->u.func.param_count<0 || n->u.func.param_count>8) return fail(b,n,XH_ENGINE_C_LIMIT,"parameter limit exceeded");
    if(!n->u.func.name) return fail(b,n,XH_ENGINE_C_INVALID,"missing function name");
    for(len=0;len<NAME_CAP && n->u.func.name[len];len++) {}
    if(!len || len==NAME_CAP) return fail(b,n,XH_ENGINE_C_LIMIT,"symbol name limit exceeded");
    for(j=0;j<(uint32_t)n->u.func.param_count;j++) {
        const AstNode *p=n->u.func.params?n->u.func.params[j]:0;
        if(!p || p->kind!=AST_VAR_DECL || !var_flags(b,p)) return fail(b,n,XH_ENGINE_C_INVALID,"invalid function parameter");
        params[j]=scalar(b,p,p->u.var.var_type,0); if(params[j]==BAD) return 0;
    }
    idx=function_index(b,n->u.func.name);
    if(idx==BAD) {
        idx=b->module->ir.function_count;
        if(idx>=NF) return fail(b,n,XH_ENGINE_C_LIMIT,"function limit exceeded");
        b->module->ir.function_count++;
        b->module->functions[idx].symbol_id=idx+1;
        b->module->functions[idx].flags=XH_ENGINE_IR_FUNCTION_IMPORT;
        b->module->functions[idx].return_type=t;
        b->module->functions[idx].param_count=(uint32_t)n->u.func.param_count;
        b->module->functions[idx].local_count=(uint32_t)n->u.func.param_count;
        b->module->functions[idx].local_types=n->u.func.param_count?b->module->storage[idx].locals:0;
        memcpy(b->module->storage[idx].locals,params,(size_t)n->u.func.param_count*sizeof(uint32_t));
        memcpy(b->module->storage[idx].name,n->u.func.name,len+1);
        b->module->functions[idx].name=b->module->storage[idx].name;
    } else {
        XhEngineIrFunction *f=&b->module->functions[idx];
        if(f->return_type!=t || f->param_count!=(uint32_t)n->u.func.param_count ||
           (n->u.func.param_count && memcmp(f->local_types,params,(size_t)n->u.func.param_count*sizeof(uint32_t))))
            return fail(b,n,XH_ENGINE_C_INVALID,"conflicting function prototypes");
    }
    if(n->kind==AST_FUNC_DEF) {
        if(b->definitions[idx]) return fail(b,n,XH_ENGINE_C_INVALID,"duplicate function definition");
        if(!n->u.func.body) return fail(b,n,XH_ENGINE_C_INVALID,"definition lacks body");
        b->definitions[idx]=n;
        b->module->functions[idx].flags=XH_ENGINE_IR_FUNCTION_EXPORT;
    }
    return 1;
}
void xh_engine_c_module_destroy(XhEngineCModule *m) {
    if(m) { XhEngineCServices s=m->services; s.free(s.context,m); }
}
const char *xh_engine_c_symbol_name(const XhEngineCModule *m,uint32_t id) {
    uint32_t i;
    if(m) for(i=0;i<m->ir.function_count;i++) if(m->functions[i].symbol_id==id) return m->storage[i].name;
    return 0;
}
int xh_engine_c_adapt(const AstNode *program,XhEngineIrModule *output,XhEngineCModule **owner,
                      const XhEngineCServices *services,XhEngineCDiagnostic *diagnostic) {
    Builder b; XhEngineCModule *m; uint32_t i,j; int d;
    memset(&b,0,sizeof(b)); b.diag=diagnostic;
    if(output) memset(output,0,sizeof(*output));
    if(owner) *owner=0;
    if(diagnostic) { memset(diagnostic,0,sizeof(*diagnostic)); diagnostic->message="success"; }
    if(!output || !owner || !services || !services->alloc || !services->free || !program || program->kind!=AST_PROGRAM) return fail(&b,program,XH_ENGINE_C_INVALID,"invalid adapter arguments");
    m=(XhEngineCModule *)services->alloc(services->context,sizeof(*m));
    if(!m) return fail(&b,program,XH_ENGINE_C_OOM,"module allocation failed");
    memset(m,0,sizeof(*m)); m->services=*services; b.module=m;
    m->ir.version=XH_ENGINE_IR_VERSION; m->ir.functions=m->functions;
    if(program->u.program.decl_count<0 || (program->u.program.decl_count && !program->u.program.decls)) { fail(&b,program,XH_ENGINE_C_INVALID,"invalid program declarations"); goto bad; }
    for(d=0;d<program->u.program.decl_count;d++) if(!collect(&b,program->u.program.decls[d])) goto bad;
    if(!m->ir.function_count) { fail(&b,program,XH_ENGINE_C_UNSUPPORTED,"empty translation unit"); goto bad; }
    for(i=0;i<m->ir.function_count;i++) if(b.definitions[i]) {
        const AstNode *n=b.definitions[i];
        b.function=&m->functions[i]; b.storage=&m->storage[i]; b.binding_count=0; b.depth=0; b.recursion=0; b.terminated=0;
        b.function->code=b.storage->code; b.function->blocks=b.storage->blocks;
        b.function->local_count=0;
        for(j=0;j<b.function->param_count;j++) if(bind(&b,n->u.func.params[j])==BAD) goto bad;
        if(!block(&b,n) || !statement(&b,n->u.func.body)) goto bad;
        if(!b.terminated) {
            if(b.function->return_type==V) { if(!emit(&b,n,XH_ENGINE_IR_RETURN,V,0)) goto bad; }
            else if(!strcmp(b.storage->name,"main")) {
                if(!emit(&b,n,XH_ENGINE_IR_CONST,b.function->return_type,0) || !emit(&b,n,XH_ENGINE_IR_RETURN,b.function->return_type,0)) goto bad;
            } else { fail(&b,n,XH_ENGINE_C_UNSUPPORTED,"nonvoid function may fall through"); goto bad; }
        }
        b.function->local_types=b.function->local_count?b.storage->locals:0;
        if(!strcmp(b.storage->name,"main")) { m->ir.flags=XH_ENGINE_IR_MODULE_HAS_ENTRY; m->ir.entry_symbol_id=b.function->symbol_id; }
    }
    if(xh_engine_ir_validate(&m->ir,0)!=XH_ENGINE_IR_OK) { fail(&b,program,XH_ENGINE_C_INVALID,"generated neutral IR failed validation"); goto bad; }
    *output=m->ir; *owner=m; return 1;
bad:
    xh_engine_c_module_destroy(m); return 0;
}
