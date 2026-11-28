#ifndef XH_ENGINE_OBJECT_H
#define XH_ENGINE_OBJECT_H
#include "xh_engine.h"
#ifdef __cplusplus
extern "C" {
#endif

/* Independent ELF32 little-endian RELA transaction sink. No ISA or legacy
 * compiler types are involved. All storage is allocated through services.
 * At most MAX_BYTES section extents and emitted bytes are accepted; metadata
 * uses the public engine maxima. Padding and metadata count toward this cap. */
#define XH_ENGINE_OBJECT_MAX_OUTPUT 131072u

typedef struct XhEngineObject XhEngineObject;
/* Copies the format and relocation table. Borrows output until close; output
 * must not overlap this object's storage. Services alloc/free are mandatory;
 * diag is optional. Allocation failure returns FAILED and leaves *object NULL.
 * Only ELF32_RELA / CLASS32 / LITTLE are supported. */
XhEngineStatus xh_engine_object_open(const XhEngineFormat *format,
                                    const XhEngineServices *services,
                                    uint8_t *output, size_t capacity,
                                    XhEngineObject **object);
/* Sink is borrowed until close. begin resets staging (including sticky errors),
 * emit copies all names and bytes, commit validates and renders privately then
 * publishes with one memcpy. Neither begin, emit, abort nor failed commit
 * changes output or the last successful size. Calls outside an active
 * transaction fail. An emit/commit failure is sticky until abort or begin.
 * Callers must supply valid readable pointers for all declared input lengths.
 * Overlapping BYTES events are allowed; the last emission wins. Explicit
 * section names must be unique and must not collide with metadata or generated
 * .rela names. Symbol names may repeat; symbol IDs must be unique. */
XhEngineSink xh_engine_object_sink(XhEngineObject *object);
size_t xh_engine_object_size(const XhEngineObject *object);
/* Frees private staging; never frees the caller's output. NULL is accepted. */
void xh_engine_object_close(XhEngineObject *object);

#ifdef __cplusplus
}
#endif
#endif
