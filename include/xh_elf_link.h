/* Independently implemented bounded shared ARM/RV32 ELF32 executable linker. */
#ifndef XH_ELF_LINK_H
#define XH_ELF_LINK_H
#include <stddef.h>
#include <stdint.h>
#include "xh_elf_read.h"
#include "xh_link_target.h"
#ifndef XH_ELF_LINK_MAX_OBJECTS
#define XH_ELF_LINK_MAX_OBJECTS 32u
#endif
#ifndef XH_ELF_LINK_MAX_SECTIONS
#define XH_ELF_LINK_MAX_SECTIONS 512u
#endif
#ifndef XH_ELF_LINK_MAX_SYMBOLS
#define XH_ELF_LINK_MAX_SYMBOLS 8192u
#endif
#ifndef XH_ELF_LINK_MAX_NAMES
#define XH_ELF_LINK_MAX_NAMES (128u*1024u)
#endif
#ifndef XH_ELF_LINK_MAX_MEMORY
#define XH_ELF_LINK_MAX_MEMORY (512u*1024u)
#endif
#ifndef XH_ELF_LINK_MAX_OUTPUT
#define XH_ELF_LINK_MAX_OUTPUT (512u*1024u)
#endif
typedef struct {
    const char *output_path;
    const char *entry_name; /* NULL selects script ENTRY, then _start. */
    uint32_t text_addr; /* Zero selects 0x08000000. */
    uint32_t data_addr; /* Zero selects 0x20000000. */
    uint32_t data_lma; /* Zero places initialized RAM immediately after Flash. */
    size_t max_memory; /* Zero selects configured XH_ELF_LINK_MAX_MEMORY; includes all requested heap bytes. */
    const char *script_path; /* Optional bounded MEMORY/SECTIONS script. */
    unsigned output_format; /* 0: ELF; 1: flat binary in Flash LMA order. */
    const XhLinkTarget *generic_target; /* Used only by the explicit model entry. */
} XhElfLinkOptions;
/* stdout is rejected because it cannot preserve old output.
 * Limits above are aggregate; reader additionally limits each object to 256
 * sections. Inputs are read twice, one at a time. No arena or retained views.
 * ARM defined FUNC must carry Thumb bit, including ABS FUNC. NOTYPE mapping
 * symbols do not imply Thumb state: ARM branches require Thumb STT_FUNC.
 * RV32 accepts flags=0 soft ABI without RVC/RVE, uses RELA and aligned 32-bit
 * instructions; branch labels may be NOTYPE. PCREL_LO requires a local anchor
 * in its input section naming exactly one PCREL_HI20, with LO addend zero.
 * RELAX markers require an associated relocation; no code relaxation occurs.
 * Entry must resolve to a defined FUNC (Thumb ARM, 4-byte aligned RV32).
 * Undefined strong symbols fail only when referenced by an alloc relocation or
 * selected as entry. Undefined weak data resolve to zero; weak branches fail.
 * Returns zero on success, -1 with a bounded diagnostic on failure. */
typedef struct {
    size_t peak_requested_bytes;
    unsigned objects,sections,symbols;
    size_t output_bytes;
} XhElfLinkReport;
/* Report is reset on entry and filled on success or failure. Peak counts the
 * core's requested heap bytes, including input, metadata, script and output;
 * it excludes allocator overhead, stack, filesystem internals and process RSS.
 * Counts describe fully scanned inputs; output_bytes is zero on failure. */
/* Explicit descriptor mode: exact ELF32LE machine/flags and RELA, no Thumb
 * bias or native relocation pairing. All defined FUNC values obey func_align;
 * entry additionally obeys entry_align. rule_path must be resolved by caller
 * when mappings exist. Native entry points ignore generic_target. */
int xh_elf_link_model_report(const char *const *inputs,unsigned n,
                    const XhElfLinkOptions *options,char *err,size_t errcap,
                    XhElfLinkReport *report);
int xh_elf_link_report(XhElfTarget target,const char *const *inputs,unsigned n,
                    const XhElfLinkOptions *options,char *err,size_t errcap,
                    XhElfLinkReport *report);
int xh_elf_link(XhElfTarget target,const char *const *inputs,unsigned n,
                    const XhElfLinkOptions *options,char *err,size_t errcap);
int xh_elf_link_arm_report(const char *const *inputs,unsigned n,
                    const XhElfLinkOptions *options,char *err,size_t errcap,
                    XhElfLinkReport *report);
int xh_elf_link_arm(const char *const *inputs,unsigned n,
                    const XhElfLinkOptions *options,char *err,size_t errcap);
#endif
