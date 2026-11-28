#ifndef XH_ENGINE_PROGRAM_INTERNAL_H
#define XH_ENGINE_PROGRAM_INTERNAL_H
#include "xh_engine_program.h"
/* Shared loader/VM representation; never serialized with sizeof. */
#define XH_ENGINE_PROGRAM_QUERY_EPOCH 2u
enum XhEngineProgramLimit {
 XH_EP_PRIVATE_BYTES, XH_EP_BUFFER_COUNT, XH_EP_BUFFER_CAPACITY,
 XH_EP_LABELS, XH_EP_FIXUPS, XH_EP_SECTIONS, XH_EP_SYMBOLS,
 XH_EP_RELOCATIONS, XH_EP_SECTION_EXTENTS, XH_EP_BYTES_PAYLOAD,
 XH_EP_EVENT_ATTEMPTS, XH_EP_FUEL, XH_EP_CALL_DEPTH,
 XH_EP_MODULE_FUNCTIONS, XH_EP_PARAMS, XH_EP_LOCALS, XH_EP_INSTRUCTIONS,
 XH_EP_BLOCKS, XH_EP_MODULE_INSTRUCTIONS, XH_EP_MODULE_BLOCKS,
 XH_EP_MODULE_LOCALS, XH_EP_METADATA_BYTES, XH_EP_TOTAL_HEAP_BYTES,
 XH_EP_OBJECT_BYTES
};
typedef struct XhEngineProgramCpu {
 uint32_t features, ro_offset, ro_length;
} XhEngineProgramCpu;
typedef struct XhEngineProgramProcedure { uint32_t start, count; }
 XhEngineProgramProcedure;
struct XhEngineProgram {
 XhEngineDesc desc;
 XhEngineServices services;
 size_t allocation_bytes; /* full immutable allocation; metadata + total ledger */
 uint8_t *wire; /* owned copy: only loader writes before publishing */
 size_t wire_size;
 const uint8_t *code, *ro;
 uint32_t instruction_count, ro_length;
 uint32_t limits[32], entries[3], abi_roles[3];
 uint32_t abi_id, required_ops, required_effects;
 uint32_t procedure_count;
 XhEngineProgramProcedure procedures[64];
 XhEngineCpu cpus[8];
 XhEngineProgramCpu cpu_metadata[8];
 XhEngineRelocKind relocations[32];
 char engine_name[65], cpu_names[8][65];
};
static inline uint32_t xh_ep_u32(const uint8_t *p) {
 return (uint32_t)p[0] | ((uint32_t)p[1]<<8) |
        ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
/* VM supplies these common descriptor callbacks. Loader-only tests may stub
 * them; executable integration MUST link src/engine/program_vm.c. */
XhEngineStatus xh_engine_program_vm_preflight(const XhEngineDesc *,
 const XhEngineConfig *, const XhEngineIrModule *);
int xh_engine_program_vm_open(const XhEngineDesc *, const XhEngineConfig *, void **);
int xh_engine_program_vm_compile_function(void *, const XhEngineIrModule *,
                                        const XhEngineIrFunction *);
int xh_engine_program_vm_finalize(void *);
void xh_engine_program_vm_close(void *, int);
#endif
