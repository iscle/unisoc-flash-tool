/*
 * Data-cache maintenance for DMA coherency, and the MMU bring-up entry point.
 *
 * Once the D-cache is on (mmu_enable), every buffer shared with a DMA master
 * needs explicit maintenance at the point of hand-off, because the Spreadtrum
 * eMMC SDMA and MUSB USB DMA engines are NOT cache-coherent with the CA53:
 *   - before the CPU hands a buffer to a DMA that WRITES it (eMMC read,
 *     USB OUT): clean+invalidate, so no dirty line later evicts over the DMA
 *     data and no stale clean line shadows it;
 *   - after that DMA completes, before the CPU reads the buffer: invalidate,
 *     so the CPU sees RAM, not a stale cached copy;
 *   - before a DMA that READS a CPU-written buffer (eMMC write, USB IN, and the
 *     linklist nodes): clean, so the DMA sees committed data in RAM.
 *
 * Line size is 64 B on this CA53 (confirmed via CTR_EL0). Ranges are rounded
 * out to line boundaries; the DMA buffers are 64 B aligned so no neighbouring
 * live data shares an invalidated line.
 */
#ifndef CACHE_H
#define CACHE_H

#include "types.h"

#define CACHE_LINE 64u

static inline void dcache_clean(const void *addr, size_t len)
{
	uintptr_t p   = (uintptr_t)addr & ~(uintptr_t)(CACHE_LINE - 1u);
	uintptr_t end = (uintptr_t)addr + len;
	for (; p < end; p += CACHE_LINE)
		__asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

static inline void dcache_inval(void *addr, size_t len)
{
	uintptr_t p   = (uintptr_t)addr & ~(uintptr_t)(CACHE_LINE - 1u);
	uintptr_t end = (uintptr_t)addr + len;
	for (; p < end; p += CACHE_LINE)
		__asm__ volatile("dc ivac, %0" :: "r"(p) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

static inline void dcache_clean_inval(void *addr, size_t len)
{
	uintptr_t p   = (uintptr_t)addr & ~(uintptr_t)(CACHE_LINE - 1u);
	uintptr_t end = (uintptr_t)addr + len;
	for (; p < end; p += CACHE_LINE)
		__asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

/* Identity-map iRAM (Normal write-back cacheable) + all MMIO (Device), then
 * turn on the MMU and D-cache at EL3. Call once, early, before heavy work. */
void mmu_enable(void);

#endif /* CACHE_H */
