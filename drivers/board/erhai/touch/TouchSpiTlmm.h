/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* TouchSpiTiming.h's pins on the TLMM, paced by cntvct_el0. C and C++; the including file defines the two delays. */
#ifndef ERHAI_TOUCH_SPI_TLMM_H
#define ERHAI_TOUCH_SPI_TLMM_H
#include "TouchSpiTiming.h"

struct touch_spi {
    volatile uint32_t *regs[4];     /* each pin's TLMM page in touch_spi_pin's order, mapped Device-nGnRnE */
    uint64_t half_cycle_ticks;
};

static inline void touch_spi_set(struct touch_spi *spi, enum touch_spi_pin pin, int high)
{
    spi->regs[pin][1] = high ? 2 : 0;
}

static inline uint32_t touch_spi_get(struct touch_spi *spi, enum touch_spi_pin pin)
{
    return spi->regs[pin][1];
}

static inline void touch_spi_barrier(struct touch_spi *spi)
{
    (void)spi;
    __builtin_arm_dsb(0xf);
}

static inline uint64_t touch_cntvct(void)
{
    uint64_t v;
    __asm__ volatile("isb\n mrs %0, cntvct_el0" : "=r"(v) :: "memory");
    return v;
}

/* ARM DDI 0487 B2.3.4 / B2.7.2 / D11.2.2: Device-nGnRnE orders LDR MISO behind STR CLK, and
 * a control dependency on the loaded value followed by ISB orders MRS CNTVCT_EL0 strictly
 * after the load completes without a separate DSB SY. */
static inline uint64_t touch_cntvct_after(uint32_t dep)
{
    uint64_t v;
    __asm__ volatile(
        "cbz %w1, 1f\n"
        "1:\n"
        "isb\n"
        "mrs %0, cntvct_el0"
        : "=&r"(v)
        : "r"(dep)
        : "memory");
    return v;
}

/* For edges only the controller samples. Device-nGnRnE writes reach the TLMM in order, and it takes one in 56 ns, more than the
 * 41.7 ns half cycle of 12 MHz, so edges that queue up on the way stay far enough apart; a DSB for each costs 506 ns (both
 * measured on an OPD2413 with cntvct_el0). */
static inline void touch_spi_pace_queued(struct touch_spi *spi)
{
    const uint64_t start = touch_cntvct();
    while (touch_cntvct() - start < spi->half_cycle_ticks) {}
}

static inline void touch_spi_pace(struct touch_spi *spi)
{
    touch_spi_barrier(spi);
    touch_spi_pace_queued(spi);
}

static inline void touch_spi_pace_loaded(struct touch_spi *spi, uint32_t sample)
{
    const uint64_t start = touch_cntvct_after(sample);
    while (touch_cntvct() - start < spi->half_cycle_ticks) {}
}

#endif
