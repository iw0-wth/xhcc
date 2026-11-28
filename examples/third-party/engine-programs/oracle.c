/* Separate offline oracle executable. Never linked into the generic host.
 * Reuse exactly the neutral input fixture and object sink, substitute only the
 * existing native sample descriptor for this standalone differential command. */
#define xh_engine_program_load oracle_load
#define xh_engine_program_descriptor oracle_descriptor
#define xh_engine_program_release oracle_release
#define xh_engine_program_object_capacity oracle_object_capacity
#include "examplehost.c"
#include "../simple32-engine/simple32_engine.h"
XhEngineStatus oracle_load(const void *wire,size_t size,const XhEngineServices *services,XhEngineProgram **program){(void)wire;(void)size;(void)services;*program=(XhEngineProgram*)&simple32_engine;return XH_ENGINE_OK;}
const XhEngineDesc *oracle_descriptor(const XhEngineProgram *program){static XhEngineDesc d;(void)program;d=simple32_engine;d.format.kind=XH_ENGINE_FORMAT_ELF32_RELA;return &d;}
void oracle_release(XhEngineProgram *program){(void)program;}
size_t oracle_object_capacity(const XhEngineProgram *program){(void)program;return XH_ENGINE_OBJECT_MAX_OUTPUT;}
