#include "arch.h"
#include <efilib.h>

#define CLOCK_SAMPLE_US 10000ULL

static UINT64 clock_start;
static UINT64 sample_ticks;

static UINT64 read_time(void) {
    UINT64 ticks;
    __asm__ volatile("rdtime %0" : "=r"(ticks));
    return ticks;
}

void arch_clock_init(void) {
    if (sample_ticks) return;

    /* The timebase frequency is platform-specific. Calibrate it using
     * firmware Stall so this also works on systems that boot with ACPI. */
    UINT64 start = read_time();
    BS->Stall(CLOCK_SAMPLE_US);
    clock_start = read_time();
    sample_ticks = clock_start - start;
    if (!sample_ticks) sample_ticks = 1;
}

UINT64 arch_now_us(void) {
    if (!sample_ticks) arch_clock_init();
    UINT64 ticks = read_time() - clock_start;
    return ticks / sample_ticks * CLOCK_SAMPLE_US +
           ticks % sample_ticks * CLOCK_SAMPLE_US / sample_ticks;
}

int arch_clock_since_power_on(void) {
    return 0;
}

const CHAR16* arch_fb_make_wc(UINT64 base, UINT64 size) {
    (void)base;
    (void)size;
    return L"none";
}
