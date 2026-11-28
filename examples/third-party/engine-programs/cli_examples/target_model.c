/* Package target identities must not inherit the native ARM predefines. */
#if !defined(__XH_ENGINE__) || __XH_ENGINE__ != 1
#error missing external program identity
#endif
#ifndef __XH_ENGINE_CPU__
#error missing external program CPU identity
#endif
#ifndef __XHCC_TARGET_ID__
#error missing external program target identity
#endif
#ifdef __arm__
#error program target incorrectly inherited ARM identity
#endif
#ifdef __thumb__
#error program target incorrectly inherited Thumb identity
#endif
#ifdef __riscv
#error program target incorrectly inherited RISC-V identity
#endif
#ifdef __i386__
#error program target incorrectly inherited x86 identity
#endif
#ifdef __x86_64__
#error program target incorrectly inherited x86-64 identity
#endif

int entry(void) {
    return sizeof(int) + sizeof(long);
}
