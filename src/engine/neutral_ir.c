#include "xh_engine_ir.h"

static XhEngineIrStatus fail(XhEngineIrError *e, XhEngineIrStatus status,
                            uint32_t f, uint32_t b, uint32_t i) {
    if (e) {
        e->status = status;
        e->function = f;
        e->block = b;
        e->instruction = i;
    }
    return status;
}

static int valid_name(const char *name) {
    const unsigned char *s = (const unsigned char *)name;
    uint32_t len = 0, i = 0, j, n, c, v, min;
    if (!name) return 1;
    while (len <= XH_ENGINE_IR_MAX_NAME_BYTES && s[len]) ++len;
    if (!len || len > XH_ENGINE_IR_MAX_NAME_BYTES) return 0;
    while (i < len) {
        c = s[i++];
        if (c < 128) continue;
        if (c >= 0xc2 && c <= 0xdf) { n = 1; v = c & 31; min = 128; }
        else if (c >= 0xe0 && c <= 0xef) { n = 2; v = c & 15; min = 2048; }
        else if (c >= 0xf0 && c <= 0xf4) { n = 3; v = c & 7; min = 65536; }
        else return 0;
        if (n > len - i) return 0;
        for (j = 0; j < n; ++j) {
            c = s[i++];
            if ((c & 0xc0) != 0x80) return 0;
            v = (v << 6) | (c & 63);
        }
        if (v < min || v > 0x10ffff || (v >= 0xd800 && v <= 0xdfff)) return 0;
    }
    return 1;
}

static int same_name(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int scalar(uint32_t type) {
    return type == XH_ENGINE_IR_I32 || type == XH_ENGINE_IR_U32;
}

static const XhEngineIrFunction *lookup(const XhEngineIrModule *m,
                                       uint32_t symbol) {
    uint32_t i;
    for (i = 0; i < m->function_count; ++i)
        if (m->functions[i].symbol_id == symbol) return &m->functions[i];
    return 0;
}

XhEngineIrStatus xh_engine_ir_validate(const XhEngineIrModule *m,
                                      XhEngineIrError *e) {
    uint32_t f, b, i, j;
    const uint32_t none = XH_ENGINE_IR_NO_INDEX;
#define BAD(s) return fail(e, (s), f, b, i)
    f = b = i = none;
    if (!m) BAD(XH_ENGINE_IR_MALFORMED);
    if (m->version != XH_ENGINE_IR_VERSION || m->required_features ||
        (m->flags & ~XH_ENGINE_IR_MODULE_HAS_ENTRY)) BAD(XH_ENGINE_IR_UNSUPPORTED);
    if (m->function_count > XH_ENGINE_IR_MAX_FUNCTIONS) BAD(XH_ENGINE_IR_LIMIT);
    if (!m->function_count || !m->functions) BAD(XH_ENGINE_IR_MALFORMED);
    if (!(m->flags & XH_ENGINE_IR_MODULE_HAS_ENTRY) && m->entry_symbol_id)
        BAD(XH_ENGINE_IR_MALFORMED);

    /* Complete signatures and shapes first: forward calls are then safe. */
    for (f = 0; f < m->function_count; ++f) {
        const XhEngineIrFunction *fn = &m->functions[f];
        if (fn->flags & ~(XH_ENGINE_IR_FUNCTION_IMPORT | XH_ENGINE_IR_FUNCTION_EXPORT))
            BAD(XH_ENGINE_IR_UNSUPPORTED);
        if (fn->return_type != XH_ENGINE_IR_VOID && !scalar(fn->return_type))
            BAD(XH_ENGINE_IR_UNSUPPORTED);
        if (fn->param_count > XH_ENGINE_IR_MAX_PARAMS ||
            fn->local_count > XH_ENGINE_IR_MAX_LOCALS ||
            fn->code_count > XH_ENGINE_IR_MAX_CODE ||
            fn->block_count > XH_ENGINE_IR_MAX_BLOCKS) BAD(XH_ENGINE_IR_LIMIT);
        if (fn->param_count > fn->local_count ||
            (!!fn->local_count != !!fn->local_types) ||
            (!!fn->code_count != !!fn->code) ||
            (!!fn->block_count != !!fn->blocks)) BAD(XH_ENGINE_IR_MALFORMED);
        for (j = 0; j < fn->local_count; ++j)
            if (!scalar(fn->local_types[j])) BAD(XH_ENGINE_IR_UNSUPPORTED);
        if (!valid_name(fn->name)) BAD(XH_ENGINE_IR_MALFORMED);
        for (j = 0; j < f; ++j)
            if (m->functions[j].symbol_id == fn->symbol_id ||
                same_name(m->functions[j].name, fn->name)) BAD(XH_ENGINE_IR_MALFORMED);
        if (fn->flags & XH_ENGINE_IR_FUNCTION_IMPORT) {
            if (fn->code_count || fn->block_count || fn->local_count != fn->param_count)
                BAD(XH_ENGINE_IR_MALFORMED);
        } else if (!fn->code_count || !fn->block_count) BAD(XH_ENGINE_IR_MALFORMED);
    }
    f = none;
    if (m->flags & XH_ENGINE_IR_MODULE_HAS_ENTRY) {
        const XhEngineIrFunction *entry = lookup(m, m->entry_symbol_id);
        if (!entry || (entry->flags & XH_ENGINE_IR_FUNCTION_IMPORT) ||
            !(entry->flags & XH_ENGINE_IR_FUNCTION_EXPORT)) BAD(XH_ENGINE_IR_MALFORMED);
    }
    for (f = 0; f < m->function_count; ++f) {
        const XhEngineIrFunction *fn = &m->functions[f];
        unsigned char covered[XH_ENGINE_IR_MAX_CODE] = {0};
        if (fn->flags & XH_ENGINE_IR_FUNCTION_IMPORT) continue;
        /* Subtraction bounds checks precede every span addition/index. */
        for (b = 0; b < fn->block_count; ++b) {
            const XhEngineIrBlock *block = &fn->blocks[b];
            i = none;
            if (block->block_id != b || !block->instruction_count ||
                block->first_instruction >= fn->code_count ||
                block->instruction_count > fn->code_count - block->first_instruction)
                BAD(XH_ENGINE_IR_MALFORMED);
            for (j = 0; j < block->instruction_count; ++j) {
                i = block->first_instruction + j;
                if (covered[i]) BAD(XH_ENGINE_IR_MALFORMED);
                covered[i] = 1;
            }
        }
        b = none;
        for (i = 0; i < fn->code_count; ++i)
            if (!covered[i]) BAD(XH_ENGINE_IR_MALFORMED);
        for (b = 0; b < fn->block_count; ++b) {
            const XhEngineIrBlock *block = &fn->blocks[b];
            /* Each instruction increases depth by at most one, so a block
             * of at most MAX_CODE instructions cannot overflow this array. */
            uint32_t stack[XH_ENGINE_IR_MAX_CODE];
            uint32_t depth = 0;
            for (j = 0; j < block->instruction_count; ++j) {
                const XhEngineIrInstruction *in;
                uint32_t op, type, arg;
                int terminator;
                i = block->first_instruction + j;
                in = &fn->code[i]; op = in->opcode; type = in->type; arg = in->operand;
                if (op < XH_ENGINE_IR_CONST || op > XH_ENGINE_IR_RETURN)
                    BAD(XH_ENGINE_IR_UNSUPPORTED);
                if (type != XH_ENGINE_IR_VOID && !scalar(type)) BAD(XH_ENGINE_IR_UNSUPPORTED);
                terminator = op == XH_ENGINE_IR_BRANCH || op == XH_ENGINE_IR_BRANCH_IF ||
                             op == XH_ENGINE_IR_RETURN;
                if (terminator != (j + 1 == block->instruction_count))
                    BAD(XH_ENGINE_IR_MALFORMED);
                switch (op) {
                case XH_ENGINE_IR_CONST:
                    if (!scalar(type)) BAD(XH_ENGINE_IR_MALFORMED);
                    stack[depth++] = type;
                    break;
                case XH_ENGINE_IR_LOCAL_GET:
                case XH_ENGINE_IR_LOCAL_SET:
                    if (arg >= fn->local_count || type != fn->local_types[arg])
                        BAD(XH_ENGINE_IR_MALFORMED);
                    if (op == XH_ENGINE_IR_LOCAL_GET) stack[depth++] = type;
                    else {
                        if (!depth || stack[depth - 1] != type) BAD(XH_ENGINE_IR_MALFORMED);
                        --depth;
                    }
                    break;
                case XH_ENGINE_IR_BINARY:
                    if (arg < XH_ENGINE_IR_ADD || arg > XH_ENGINE_IR_LT)
                        BAD(XH_ENGINE_IR_UNSUPPORTED);
                    if (!scalar(type) || depth < 2 || stack[depth - 1] != type ||
                        stack[depth - 2] != type) BAD(XH_ENGINE_IR_MALFORMED);
                    --depth;
                    stack[depth - 1] = arg >= XH_ENGINE_IR_EQ ? XH_ENGINE_IR_U32 : type;
                    break;
                case XH_ENGINE_IR_DROP:
                    if (arg || !scalar(type) || !depth || stack[depth - 1] != type)
                        BAD(XH_ENGINE_IR_MALFORMED);
                    --depth;
                    break;
                case XH_ENGINE_IR_BRANCH:
                case XH_ENGINE_IR_BRANCH_IF:
                    if (type != XH_ENGINE_IR_VOID || arg >= fn->block_count)
                        BAD(XH_ENGINE_IR_MALFORMED);
                    if (op == XH_ENGINE_IR_BRANCH_IF) {
                        if (!depth || stack[depth - 1] != XH_ENGINE_IR_U32 ||
                            b + 1 >= fn->block_count) BAD(XH_ENGINE_IR_MALFORMED);
                        --depth;
                    }
                    if (depth) BAD(XH_ENGINE_IR_MALFORMED);
                    break;
                case XH_ENGINE_IR_DIRECT_CALL: {
                    const XhEngineIrFunction *callee = lookup(m, arg);
                    uint32_t p;
                    if (!callee || type != callee->return_type || depth < callee->param_count)
                        BAD(XH_ENGINE_IR_MALFORMED);
                    for (p = 0; p < callee->param_count; ++p)
                        if (stack[depth - callee->param_count + p] != callee->local_types[p])
                            BAD(XH_ENGINE_IR_MALFORMED);
                    depth -= callee->param_count;
                    if (type != XH_ENGINE_IR_VOID) stack[depth++] = type;
                    break;
                }
                case XH_ENGINE_IR_RETURN:
                    if (arg || type != fn->return_type) BAD(XH_ENGINE_IR_MALFORMED);
                    if (type != XH_ENGINE_IR_VOID) {
                        if (!depth || stack[depth - 1] != type) BAD(XH_ENGINE_IR_MALFORMED);
                        --depth;
                    }
                    if (depth) BAD(XH_ENGINE_IR_MALFORMED);
                    break;
                default: BAD(XH_ENGINE_IR_UNSUPPORTED);
                }
            }
        }
        b = i = none;
    }
    return fail(e, XH_ENGINE_IR_OK, none, none, none);
#undef BAD
}
