#ifndef ARCH_H
#define ARCH_H

#include <efi.h>

#if defined(__aarch64__)
#define VISOR_EFI_FALLBACK_PATH L"\\EFI\\BOOT\\BOOTAA64.EFI"
#elif defined(__riscv) && __riscv_xlen == 64
#define VISOR_EFI_FALLBACK_PATH L"\\EFI\\BOOT\\BOOTRISCV64.EFI"
#else
#define VISOR_EFI_FALLBACK_PATH L"\\EFI\\BOOT\\BOOTX64.EFI"
#endif

void   arch_clock_init(void);
UINT64 arch_now_us(void);

int    arch_clock_since_power_on(void);

const CHAR16* arch_fb_make_wc(UINT64 base, UINT64 size);

#endif
