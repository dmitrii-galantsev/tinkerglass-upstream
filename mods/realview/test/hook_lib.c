/* Stand-in for libapp_util.so in the proximity-hook host test. VARIANT selects which
 * symbols and relocations the library has, for the refusal cases.
 * SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef VARIANT
#define VARIANT 0
#endif

#if VARIANT == 0
extern _Bool _ZNK16ProximityManager7getAwayEv(const void *);
__attribute__((visibility("default"), noinline))
int _ZN16VirtualLvManager19doSetVirtualLvStateEb(int on) {
    if (!on) return 0;
    return _ZNK16ProximityManager7getAwayEv(0) ? -1 : 0;
}
__attribute__((visibility("default"), noinline))
int rv_other(const void *self) { return _ZNK16ProximityManager7getAwayEv(self) ? 1 : 0; }
#elif VARIANT == 1
extern _Bool _ZNK16ProximityManager7getAwayEv(const void *);
__attribute__((visibility("default"), noinline))
int rv_other(const void *self) { return _ZNK16ProximityManager7getAwayEv(self) ? 1 : 0; }
#elif VARIANT == 2
extern _Bool _ZNK16ProximityManager7getAwayEv(const void *);
__attribute__((visibility("default"), noinline))
int rv_other(const void *self) { return _ZNK16ProximityManager7getAwayEv(self) ? 1 : 0; }
__asm__(".text\n"
        ".globl _ZN16VirtualLvManager19doSetVirtualLvStateEb\n"
        ".type _ZN16VirtualLvManager19doSetVirtualLvStateEb, @function\n"
        "_ZN16VirtualLvManager19doSetVirtualLvStateEb:\n"
#if defined(__aarch64__)
        "mov w0, #0\n"
#else
        "xorl %eax, %eax\n"
#endif
        "ret\n"
        ".size _ZN16VirtualLvManager19doSetVirtualLvStateEb, 0\n");
#elif VARIANT == 3
__attribute__((visibility("default"), noinline))
int _ZN16VirtualLvManager19doSetVirtualLvStateEb(int on) { (void)on; return 0; }
__attribute__((visibility("default"), noinline))
int rv_other(const void *self) { (void)self; return 0; }
#elif VARIANT == 4
__attribute__((visibility("default"), noinline))
_Bool _ZNK16ProximityManager7getAwayEv(const void *self) { (void)self; return 1; }
__attribute__((visibility("default"), noinline))
int _ZN16VirtualLvManager19doSetVirtualLvStateEb(int on) { (void)on; return 0; }
__attribute__((visibility("default"), noinline))
int rv_other(const void *self) { (void)self; return 0; }
#endif
