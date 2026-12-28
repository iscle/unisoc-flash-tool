/*
 * Minimal AArch64 stage-1 MMU + D-cache bring-up at EL3 (the BootROM hands the
 * payload off at EL3 on this SoC -- confirmed via CurrentEL).
 *
 * Why: the hot read/write path is memory-bound over UNCACHED iRAM (~1.8 MB/s
 * for the dmabuf->txbuf copy and the CRC), which capped throughput at
 * ~0.82 MB/s regardless of USB chunk size or core clock. Caching iRAM lets
 * those per-byte loops run from the L1 cache instead of ~10-cycle iRAM.
 *
 * Address map (identity, VA == PA, 4 KiB granule, T0SZ=32 => 4 GiB VA):
 *   level 1: 4 entries of 1 GiB.
 *     [0] 0x00000000..0x3FFFFFFF -> level-2 table (mixed iRAM/MMIO)
 *     [1] 0x40000000..0x7FFFFFFF -> Device   (AON_APB 0x402E_xxxx, analog 0x403E_xxxx)
 *     [2] 0x80000000..0xBFFFFFFF -> Device   (unused, harmless)
 *     [3] 0xC0000000..0xFFFFFFFF -> Device   (unused, harmless)
 *   level 2 (0..1 GiB in 2 MiB blocks):
 *     [0] 0x00000000..0x001FFFFF -> Normal WB cacheable  (iRAM: code/data/
 *                                   stack/dmabuf/page tables all live here)
 *     [1..511]                   -> Device  (eMMC 0x2060_xxxx, USB, SOF
 *                                   counter 0x2020_xxxx, clocks 0x20E0_xxxx, ...)
 *
 * The tables sit in the free low-iRAM window below the payload (soc.h), inside
 * the cacheable block 0 -- the walker reads them cacheably (TCR IRGN/ORGN=WB).
 */
#include "common.h"
#include "config.h"
#include "cache.h"
#include "log.h"

/* --- stage-1 descriptor bits --- */
#define PTE_BLOCK     (1ull << 0)   /* L1 1 GiB / L2 2 MiB block */
#define PTE_TABLE     (3ull << 0)   /* table descriptor (L1 -> L2) */
#define PTE_AF        (1ull << 10)  /* access flag */
#define PTE_SH_INNER  (3ull << 8)   /* inner shareable (for Normal cacheable) */
#define PTE_ATTR(i)   (((uint64_t)(i)) << 2)

/* MAIR: attr0 = Device-nGnRnE (0x00), attr1 = Normal WB RW-allocate (0xFF). */
#define MAIR_VALUE    0xFF00ull
#define ATTR_DEVICE   0u
#define ATTR_NORMAL   1u

#define L2_BLK        0x200000ull    /* 2 MiB */
#define L1_BLK        0x40000000ull  /* 1 GiB */

static uint64_t *const l1 = (uint64_t *)(uintptr_t)PGTABLE_L1_ADDR;
static uint64_t *const l2 = (uint64_t *)(uintptr_t)PGTABLE_L2_ADDR;

static void build_tables(void)
{
	unsigned i;

	for (i = 0; i < 512u; i++) {
		uint64_t pa = (uint64_t)i * L2_BLK;
		l2[i] = pa | PTE_BLOCK | PTE_AF |
			(i == 0u ? (PTE_SH_INNER | PTE_ATTR(ATTR_NORMAL))
				 : PTE_ATTR(ATTR_DEVICE));
	}

	l1[0] = (uint64_t)(uintptr_t)l2 | PTE_TABLE;
	for (i = 1; i < 4u; i++)
		l1[i] = ((uint64_t)i * L1_BLK) | PTE_BLOCK | PTE_AF |
			PTE_ATTR(ATTR_DEVICE);
}

/* Invalidate the whole data cache by set/way. The D-cache was off since reset,
 * so its lines are indeterminate and must be dropped before SCTLR.C is set.
 * Canonical ARMv8 walk over CLIDR levels. */
static void dcache_inval_all(void)
{
	uint64_t clidr, loc, level;

	__asm__ volatile("mrs %0, clidr_el1" : "=r"(clidr));
	loc = (clidr >> 24) & 7u;

	for (level = 0; level < loc; level++) {
		uint64_t ctype = (clidr >> (level * 3u)) & 7u;
		uint64_t ccsidr, sets, ways, setsh, waysh, s, w;

		if (ctype < 2u)
			continue;                       /* no data cache here */

		__asm__ volatile("msr csselr_el1, %0" :: "r"(level << 1));
		__asm__ volatile("isb");
		__asm__ volatile("mrs %0, ccsidr_el1" : "=r"(ccsidr));

		setsh = (ccsidr & 7u) + 4u;             /* log2(line bytes) */
		ways  = (ccsidr >> 3) & 0x3ffu;         /* associativity - 1 */
		sets  = (ccsidr >> 13) & 0x7fffu;       /* number of sets - 1 */
		waysh = (uint64_t)__builtin_clz((unsigned)ways);

		for (w = 0; w <= ways; w++)
			for (s = 0; s <= sets; s++) {
				uint64_t v = (level << 1) | (s << setsh) |
					     (w << waysh);
				__asm__ volatile("dc isw, %0" :: "r"(v) : "memory");
			}
	}
	__asm__ volatile("dsb sy" ::: "memory");
	__asm__ volatile("isb");
}

void mmu_enable(void)
{
	uint64_t sctlr;

	build_tables();
	dcache_inval_all();

	__asm__ volatile(
		"msr	mair_el3, %0\n"
		"msr	tcr_el3,  %1\n"
		"msr	ttbr0_el3, %2\n"
		"isb\n"
		"tlbi	alle3\n"
		"dsb	sy\n"
		"isb\n"
		:: "r"(MAIR_VALUE),
		   "r"((uint64_t)TCR_EL3_VALUE),
		   "r"((uint64_t)(uintptr_t)l1)
		: "memory");

	__asm__ volatile("mrs %0, sctlr_el3" : "=r"(sctlr));
	sctlr |= (1ull << 0) | (1ull << 2) | (1ull << 12);  /* M | C | I */
	__asm__ volatile(
		"msr	sctlr_el3, %0\n"
		"isb\n"
		:: "r"(sctlr) : "memory");

	LOG("mmu: on (EL3, iRAM WB-cached, MMIO device) sctlr=%08x\n",
	    (unsigned)sctlr);
}
