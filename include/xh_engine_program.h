#ifndef XH_ENGINE_PROGRAM_H
#define XH_ENGINE_PROGRAM_H
#include "xh_engine.h"
#ifdef __cplusplus
extern "C" {
#endif
#define XH_ENGINE_PROGRAM_WIRE_VERSION 1u
#define XH_ENGINE_PROGRAM_LIMIT_COUNT 32u
typedef struct XhEngineProgram XhEngineProgram;
/* Caller keeps descriptor unregistered and all compile contexts closed before
 * release. Load copies wire and services; neither borrowed wire nor globals are
 * retained. VM configuration defaults to the package budgets. */
XhEngineStatus xh_engine_program_load(const void *wire, size_t size,
    const XhEngineServices *services, XhEngineProgram **program);
const XhEngineDesc *xh_engine_program_descriptor(const XhEngineProgram *program);
/* Opaque package ABI metadata (MANIFEST word 19), or zero for NULL. */
uint32_t xh_engine_program_abi_id(const XhEngineProgram *program);
/* Package serialized-object budget (LIMITS word 23), or zero for NULL.
 * An integrating object sink MUST bound serialization by min(this capacity,
 * caller capacity) to enforce the package's object-file-size promise. The VM
 * cannot measure bytes serialized inside arbitrary caller sink callbacks. */
size_t xh_engine_program_object_capacity(const XhEngineProgram *program);
void xh_engine_program_release(XhEngineProgram *program);
#ifdef __cplusplus
}
#endif
#endif
