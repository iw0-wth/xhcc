#ifndef XH_ENGINE_H
#define XH_ENGINE_H
#include <stddef.h>
#include <stdint.h>
#include "xh_engine_ir.h"
#ifdef __cplusplus
extern "C" {
#endif

#define XH_ENGINE_API_VERSION 1u
#define XH_ENGINE_MAX_ENGINES 16u
#define XH_ENGINE_MAX_SECTIONS 32u
#define XH_ENGINE_MAX_SYMBOLS 128u
#define XH_ENGINE_MAX_RELOCS 256u
#define XH_ENGINE_MAX_BYTES 65536u
#define XH_ENGINE_NAME_MAX 64u /* maximum characters, excluding final NUL */
#define XH_ENGINE_BIT(n) (UINT32_C(1) << (n))
#define XH_ENGINE_OUTPUT_OBJECT 1u
#define XH_ENGINE_CAP_IMPORT 1u
#define XH_ENGINE_CAP_EXPORT 2u
#define XH_ENGINE_CAP_ENTRY 4u

typedef enum XhEngineStatus {
    XH_ENGINE_OK = 0, XH_ENGINE_INVALID = 1, XH_ENGINE_UNSUPPORTED = 2,
    XH_ENGINE_LIMIT = 3, XH_ENGINE_DUPLICATE = 4, XH_ENGINE_FAILED = 5,
    XH_ENGINE_SINK_FAILED = 6
} XhEngineStatus;

/* Version 1 admits only 8-bit bytes, 4-byte pointers/words, 32-bit scalars,
 * little endian (1), and a nonzero power-of-two stack alignment. No ISA names
 * or builtin ISA list participate in model or capability validation. */
typedef struct XhEngineModel {
    uint32_t byte_bits, pointer_bytes, scalar_bits, word_bytes;
    uint32_t little_endian, stack_alignment;
} XhEngineModel;

typedef struct XhEngineServices {
    void *user;
    void *(*alloc)(void *user, size_t size, size_t alignment);
    void (*free)(void *user, void *ptr, size_t size, size_t alignment);
    void (*diag)(void *user, uint32_t code, const char *message);
} XhEngineServices;

typedef enum XhEngineEventKind {
    XH_ENGINE_SECTION = 1, XH_ENGINE_BYTES = 2,
    XH_ENGINE_SYMBOL = 3, XH_ENGINE_RELOC = 4
} XhEngineEventKind;
/* IDs are nonzero caller/engine-assigned integers, independent of object-file
 * numbering. Section 0 means undefined for symbols only. All pointers below
 * are borrowed only during emit(). Names have 1..64 characters plus NUL.
 * SECTION declares immutable extent (size); BYTES writes within that extent.
 * Symbol IDs are unique; relocations may forward-reference symbols, but every
 * reference must have a SYMBOL event before commit. Relocation kind is opaque,
 * nonzero; addend is explicit and signed. No ISA relocation table is implied. */
typedef struct XhEngineEvent {
    uint32_t kind;
    union {
        struct { uint32_t id, size, alignment; const char *name; } section;
        struct { uint32_t section_id, offset, size; const uint8_t *data; } bytes;
        struct { uint32_t id, section_id, offset, size; const char *name; } symbol;
        struct { uint32_t section_id, offset, symbol_id, kind, width;
                 int32_t addend; } reloc;
    } as;
} XhEngineEvent;

/* All status callbacks return exactly 0 on success, -1 on failure. Transactions
 * must stage output privately: begin/emit never publish; commit publishes
 * atomically only on success, including when commit itself fails. abort is
 * infallible, discards staged work, and is called once after ANY failed begin
 * or later failure. No output callbacks run for failed prevalidation. */
typedef struct XhEngineSink {
    void *user;
    int (*begin)(void *user);
    int (*emit)(void *user, const XhEngineEvent *event);
    int (*commit)(void *user);
    void (*abort)(void *user);
} XhEngineSink;

typedef struct XhEngineLimits {
    uint32_t sections, symbols, relocations, bytes;
} XhEngineLimits;
/* Zero individual limits select their public MAX defaults; larger values
 * return XH_ENGINE_LIMIT. bytes bounds BOTH sum of section extents and sum of
 * BYTES lengths. */
typedef struct XhEngineConfig {
    uint32_t struct_size, api_version;
    XhEngineModel target_model;
    const char *cpu_id; /* opaque name; 1..64 characters */
    uint32_t output_profile;
    XhEngineLimits limits;
    XhEngineServices services;
    XhEngineSink sink;
} XhEngineConfig;

typedef struct XhEngineDesc {
    uint32_t struct_size, api_version, engine_id;
    const char *name;
    uint32_t ir_version;
    XhEngineModel model;
    uint32_t opcode_mask, binary_mask, type_mask, flags;
    uint32_t output_profiles; /* BIT(output_profile) */
    int (*open)(const XhEngineConfig *config, void **ctx);
    int (*compile_function)(void *ctx, const XhEngineIrModule *module,
                            const XhEngineIrFunction *function);
    int (*finalize)(void *ctx);
    void (*close)(void *ctx, int success);
} XhEngineDesc;

/* Caller owns registry storage and immutable descriptors, including names,
 * until registry use ends. Registration borrows the original pointer, never
 * copies a descriptor or name. Counts/capacities are bounded at 16. */
typedef struct XhEngineRegistry {
    const XhEngineDesc **items;
    uint32_t count, capacity;
} XhEngineRegistry;
XhEngineStatus xh_engine_desc_validate(const XhEngineDesc *desc);
XhEngineStatus xh_engine_registry_init(XhEngineRegistry *registry,
                                      const XhEngineDesc **storage, uint32_t capacity);
XhEngineStatus xh_engine_register(XhEngineRegistry *registry, const XhEngineDesc *desc);
const XhEngineDesc *xh_engine_find_id(const XhEngineRegistry *registry, uint32_t id);
const XhEngineDesc *xh_engine_find_name(const XhEngineRegistry *registry, const char *name);

/* Synchronous, allocation-free host. Entire module and capability preflight
 * precede begin, then open/defined functions/finalize/commit/close(ctx,1).
 * Any failure after begin: close(ctx,0) (if open returned non-NULL ctx), then
 * abort exactly once. Failed open with NULL ctx has no close. Successful open
 * requires non-NULL ctx. commit failure also uses close(0), then abort.
 * Engines receive a host-owned guarded emit adapter; first invalid event or
 * underlying emit failure is sticky and prevents commit even if ignored.
 * Engines MUST NOT invoke sink begin/commit/abort (they are NULL in the config
 * passed to open). The guarded config, services copy, sink adapter and all
 * borrowed module/config data live only through close; retaining is invalid.
 * Alloc/free/diag belong to caller; host makes no allocation itself. */
XhEngineStatus xh_engine_compile(const XhEngineDesc *desc,
                                const XhEngineConfig *config,
                                const XhEngineIrModule *module);
#ifdef __cplusplus
}
#endif
#endif
