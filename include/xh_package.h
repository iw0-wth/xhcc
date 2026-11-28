#ifndef XH_PACKAGE_H
#define XH_PACKAGE_H
#include "compiler.h"
#include <stddef.h>
#include <stdint.h>
/* Metadata for the last successful program package application. The program
 * loader must verify target, selected CPU and numeric ABI against its descriptor.
 * Storage is owned by packages.c and invalidated by the next apply call. */
typedef struct {
  char path[512], target[32], cpu[32], abi[32];
  uint32_t abi_id;
} XhPackageProgram;
const XhPackageProgram *xh_package_program(void);
int xh_package_adapter_config(const char *root,const char *tool,char *options_path,size_t cap,char *dialect,size_t dialect_cap);
int xh_package_apply(const char *root, const char *tool, ArkOptions *opts);
int xh_package_list(const char *root);
/* Silent on a missing tool; malformed/unreadable roots still report errors. */
int xh_package_has_tool(const char *root,const char *tool);
int xh_write_dependencies(const ArkOptions *opts);
#endif
