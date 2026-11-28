#ifndef SIMPLE32_ENGINE_H
#define SIMPLE32_ENGINE_H
#include "xh_engine.h"
/* Source SDK prototype: a private stack ISA, not an ARM/RISC-V alias. */
extern const XhEngineDesc simple32_engine;
enum { S32_CONST_BASE=0x10, S32_CONST_FAST=0x11, S32_GET=0x20,
 S32_SET=0x21, S32_ADD=0x30, S32_SUB=0x31, S32_MUL=0x32,
 S32_EQ=0x33, S32_LT_I=0x34, S32_LT_U=0x35, S32_DROP=0x40,
 S32_BRANCH=0x50, S32_BRANCH_IF=0x51, S32_CALL=0x60, S32_RETURN=0x70 };
#endif
