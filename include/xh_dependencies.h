#ifndef XH_DEPENDENCIES_H
#define XH_DEPENDENCIES_H
#include "compiler.h"
/* Internal serial compiler scope. Payloads live in exclusive FsSpool files,
 * never in source-sized RAM. Nested frontend calls share the enclosing scope. */
void xh_dependencies_begin(void);
int xh_dependencies_active(void);
int xh_dependencies_finish(int compile_result);
int xh_prepare_dependencies(const ArkOptions *opts);
int xh_write_dependencies(const ArkOptions *opts);
#endif
