#ifndef XH_ENGINE_C_ADAPTER_H
#define XH_ENGINE_C_ADAPTER_H

#include <stddef.h>
#include "ast.h"
#include "xh_engine_ir.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct XhEngineCModule XhEngineCModule;
typedef struct XhEngineCServices {
    void *context;
    void *(*alloc)(void *context, size_t bytes);
    void (*free)(void *context, void *allocation);
} XhEngineCServices;

typedef enum XhEngineCStatus {
    XH_ENGINE_C_OK = 0,
    XH_ENGINE_C_INVALID = 1,
    XH_ENGINE_C_UNSUPPORTED = 2,
    XH_ENGINE_C_LIMIT = 3,
    XH_ENGINE_C_OOM = 4
} XhEngineCStatus;

typedef struct XhEngineCDiagnostic {
    XhEngineCStatus status;
    int line;
    int column;
    const char *message; /* Static adapter-owned text. */
} XhEngineCDiagnostic;

/* Input must be the production frontend AST after successful sema_check.
 * This adapter never runs a parser, changes the AST, or consults target/backend
 * state. On success *owner owns all neutral arrays and copied symbol names;
 * neither the AST nor its frontend arena must remain alive. On failure output
 * and *owner are zeroed and every service allocation has been released.
 * Services must be a matched allocation/free pair; there is no global pool.
 * Release the owner after all engine build callbacks have completed.
 *
 * Supported profile: TYPE_INT i32/u32, void returns, <=8 parameters, <=32
 * locals (parameters included), <=16 functions, <=256 instructions and <=32
 * blocks per function. Arithmetic +,-,* wraps at 32 bits. == and < are only
 * supported as whole if/while conditions: C comparison values are signed int
 * but neutral comparison values are U32, and this IR has no runtime cast.
 * Same-type casts and casts of scalar integer literals are supported. Implicit
 * conversions require exact signedness; constants must already match sema's
 * types or appear in an explicit constant cast. Resolved non-VLA sizeof and
 * its constant +,-,* arithmetic also support expected scalar conversion. Declarations, initialization,
 * assignment, direct declared calls, return, expression statements, if/else,
 * while and lexical block shadowing are supported. All other retained AST
 * operations, non-int types, qualifiers and storage attributes are rejected.
 *
 * The production AST does not retain auto/register/restrict spelling, or the
 * distinction between f() and f(void); these forms are checked by their typed
 * AST semantics. Zero-argument declarations accept only zero arguments here.
 * AstNode's local global_reg field also defaults to zero, so an explicit
 * __global_reg(0) cannot be distinguished from a normal local. Source syntax
 * discarded by the frontend cannot be diagnosed by an AST-only adapter.
 */
int xh_engine_c_adapt(const AstNode *program, XhEngineIrModule *output,
                      XhEngineCModule **owner, const XhEngineCServices *services,
                      XhEngineCDiagnostic *diagnostic);
void xh_engine_c_module_destroy(XhEngineCModule *module);
/* Returns an owned NUL-terminated source symbol name, or NULL for unknown ID.
 * The neutral program descriptor must expose these names to engines; generated
 * f_ID symbols cannot implement the C external-linkage ABI. */
const char *xh_engine_c_symbol_name(const XhEngineCModule *module, uint32_t symbol_id);

#ifdef __cplusplus
}
#endif
#endif
