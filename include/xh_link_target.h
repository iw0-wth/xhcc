/* Data-only external ELF link target contract. No frontend or engine dependency. */
#ifndef XH_LINK_TARGET_H
#define XH_LINK_TARGET_H
#include <stddef.h>
#include <stdint.h>
#define XH_LINK_TARGET_MAX_RELOCATIONS 32u
#define XH_LINK_TARGET_NAME_MAX 31u
#define XH_LINK_TARGET_PATH_CAP 512u
#define XH_LINK_TARGET_MAX_BYTES 16384u
typedef struct {
    uint8_t type, width;
    char rule_name[XH_LINK_TARGET_NAME_MAX+1u];
} XhLinkRelocation;
typedef struct {
    uint16_t machine;
    uint32_t flags, func_align, entry_align;
    char name[XH_LINK_TARGET_NAME_MAX+1u];
    /* Optional safe relative resource; caller resolves against descriptor directory.
     * Explicit CLI rule path overrides may use the platform's ordinary paths. */
    char rule_path[XH_LINK_TARGET_PATH_CAP];
    unsigned relocation_count;
    XhLinkRelocation relocations[XH_LINK_TARGET_MAX_RELOCATIONS];
} XhLinkTarget;
/* ELF32 little-endian RELA, exact flags, entry bias zero. The file grammar is
 * documented alongside the parser. No referenced rule file is opened here.
 * Returns 0 on success, -1 on error; failure clears *out. err is optional.
 * The caller owns every byte; there is no heap or persistent global state. */
int xh_link_target_load(const char *path,XhLinkTarget *out,char *err,size_t cap);
/* NULL means undeclared (including wire type zero: no implicit NONE/ABS rule). */
const XhLinkRelocation *xh_link_target_relocation(const XhLinkTarget *target,unsigned type);
#endif
