#ifndef XH_ENGINE_IR_H
#define XH_ENGINE_IR_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Independent integer engine IR, not XHIRCOREv1 and not the full C model.
 * The caller owns every object and array, which remain immutable throughout
 * validation/execution. No CType, Token, allocator or compiler state is used.
 */
#define XH_ENGINE_IR_VERSION 2u
#define XH_ENGINE_IR_MAX_NAME_BYTES 64u
#define XH_ENGINE_IR_MAX_FUNCTIONS 16u
#define XH_ENGINE_IR_MAX_PARAMS 8u
#define XH_ENGINE_IR_MAX_LOCALS 32u
#define XH_ENGINE_IR_MAX_CODE 256u
#define XH_ENGINE_IR_MAX_BLOCKS 32u
#define XH_ENGINE_IR_NO_INDEX UINT32_MAX

typedef enum XhEngineIrType {
    XH_ENGINE_IR_VOID = 0,
    XH_ENGINE_IR_I32 = 1,
    XH_ENGINE_IR_U32 = 2
} XhEngineIrType;

typedef enum XhEngineIrOpcode {
    XH_ENGINE_IR_CONST = 1,
    XH_ENGINE_IR_LOCAL_GET = 2,
    XH_ENGINE_IR_LOCAL_SET = 3,
    XH_ENGINE_IR_BINARY = 4,
    XH_ENGINE_IR_DROP = 5,
    XH_ENGINE_IR_BRANCH = 6,
    XH_ENGINE_IR_BRANCH_IF = 7,
    XH_ENGINE_IR_DIRECT_CALL = 8,
    XH_ENGINE_IR_RETURN = 9,
    /* Known operations outside version 1's integer subset. */
    XH_ENGINE_IR_INDIRECT_CALL = 10
} XhEngineIrOpcode;

typedef enum XhEngineIrBinary {
    XH_ENGINE_IR_ADD = 1,
    XH_ENGINE_IR_SUB = 2,
    XH_ENGINE_IR_MUL = 3,
    XH_ENGINE_IR_EQ = 4,
    XH_ENGINE_IR_LT = 5
} XhEngineIrBinary;

#define XH_ENGINE_IR_FUNCTION_IMPORT 1u
#define XH_ENGINE_IR_FUNCTION_EXPORT 2u
#define XH_ENGINE_IR_MODULE_HAS_ENTRY 1u
/* Feature requirements are separate from engine capabilities. Version 1's
 * validator returns UNSUPPORTED for every nonzero required_features value. */
#define XH_ENGINE_IR_FEATURE_FLOAT 1u
#define XH_ENGINE_IR_FEATURE_AGGREGATE 2u
#define XH_ENGINE_IR_FEATURE_VARIADIC 4u
#define XH_ENGINE_IR_FEATURE_INDIRECT_CALL 8u

typedef struct XhEngineIrInstruction {
    uint32_t opcode;
    uint32_t type;
    uint32_t operand;
} XhEngineIrInstruction;

typedef struct XhEngineIrBlock {
    uint32_t block_id; /* Must equal its index in blocks. */
    uint32_t first_instruction;
    uint32_t instruction_count;
} XhEngineIrBlock;

typedef struct XhEngineIrFunction {
    uint32_t symbol_id; /* Stable, module-unique; names are not identity. */
    uint32_t flags;
    uint32_t return_type;
    uint32_t param_count;
    uint32_t local_count; /* Includes parameters. */
    const uint32_t *local_types; /* First param_count entries are signature. */
    uint32_t code_count;
    const XhEngineIrInstruction *code;
    uint32_t block_count;
    const XhEngineIrBlock *blocks;
    const char *name; /* NULL or unique 1..64 byte, NUL-terminated valid UTF-8. */
} XhEngineIrFunction;

typedef struct XhEngineIrModule {
    uint32_t version;
    uint32_t required_features;
    uint32_t flags;
    uint32_t entry_symbol_id; /* Used only with MODULE_HAS_ENTRY. */
    uint32_t function_count;
    const XhEngineIrFunction *functions;
} XhEngineIrModule;

typedef enum XhEngineIrStatus {
    XH_ENGINE_IR_OK = 0,
    XH_ENGINE_IR_MALFORMED = 1,
    XH_ENGINE_IR_UNSUPPORTED = 2,
    XH_ENGINE_IR_LIMIT = 3
} XhEngineIrStatus;

typedef struct XhEngineIrError {
    XhEngineIrStatus status;
    uint32_t function; /* Array index, not symbol_id. */
    uint32_t block;
    uint32_t instruction; /* Function-relative index. */
} XhEngineIrError;

/* Contract:
 * - Optional names are borrowed immutable NUL-terminated UTF-8 strings of
 *   1..MAX_NAME_BYTES bytes; all non-NULL names in one module are unique.
 *   Empty/invalid/duplicate names are MALFORMED. NULL means anonymous.
 * - Every non-parameter local is zero initialized by the executing engine.
 * - Modules contain at least one function. Entry, when present, identifies an
 *   exported definition; without MODULE_HAS_ENTRY, entry_symbol_id is zero.
 * - Imports contain only a signature: local_count == param_count, no blocks
 *   or code. Direct calls resolve symbol_id, including forward refs/imports.
 * - Defined functions have nonempty blocks; every instruction is covered
 *   exactly once by contiguous, nonoverlapping block spans. All blocks,
 *   including unreachable ones, are validated starting with an empty stack.
 * - CONST pushes its scalar type, operand is the raw 32-bit value. LOCAL_GET
 *   pushes, LOCAL_SET pops its declared local type (operand = local index).
 * - BINARY pops two exact type operands; ADD/SUB/MUL wrap modulo 2^32.
 *   EQ/LT push U32 0 or 1; LT uses signed order for I32, unsigned for U32.
 * - DROP pops its explicit scalar type and requires operand zero.
 *   DIRECT_CALL's operand is a symbol_id,
 *   its type matches the return type, and arguments are pushed in declaration
 *   order; it pops those exact types and pushes a result unless VOID.
 * - BRANCH and BRANCH_IF have type VOID and operand = destination block_id.
 *   BRANCH_IF pops U32: true branches to operand, false to block_id + 1
 *   (which must exist). Both paths require an otherwise empty stack.
 * - RETURN has the function's return type and operand zero; it pops the
 *   result unless VOID, then requires an empty stack. Every block ends in
 *   exactly one BRANCH, BRANCH_IF or RETURN, with no earlier terminator.
 * - Unsupported versions/features/types/opcodes/binary operations return
 *   UNSUPPORTED. Broken shapes, references and typing return MALFORMED;
 *   exceeded fixed count caps return LIMIT. Unknown flags are unsupported.
 * - Zero-count arrays must be NULL; positive-count arrays must be non-NULL.
 *   Callers must supply actual arrays of the declared size; C cannot verify
 *   pointer lifetime or backing storage. No allocation or global state.
 */
XhEngineIrStatus xh_engine_ir_validate(const XhEngineIrModule *module,
                                      XhEngineIrError *error);

#ifdef __cplusplus
}
#endif
#endif
