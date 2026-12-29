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
 *   level 1: 4 entries of 1 GiB. The GiB that contains the iRAM points at a
 *   level-2 table; the other three are flat Device blocks. All MMIO therefore
 *   maps Device, so on-demand peripheral bring-up is unaffected.
 *   level 2: 512 blocks of 2 MiB over the iRAM's GiB. The single block holding
 *   the iRAM is Normal write-back cacheable (code/data/stack/dmabuf/page tables
 *   all live there); every other block is Device.
 *
 * The iRAM block is located from DA_LOAD_ADDRESS, so the same code works for an
 * iRAM at PA 0 (sc9832e) or at 0x5000_0000 / 0x6500_0000 (ums512 / ums9230).
 * The page tables sit in cached iRAM -- the walker reads them cacheably
 * (TCR IRGN/ORGN=WB).
 */
#include "common.h"
#include "config.h"
#include "cache.h"
#include "log.h"

/* --- stage-1 descriptor bits --- */
#define PTE_BLOCK     (1ull << 0)   /* L1 1 GiB / L2 2 MiB block */
#define PTE_TABLE     (3ull << 0)   /* table descriptor (L1 -> L2, L2 -> L3) */
#define PTE_PAGE      (3ull << 0)   /* L3 4 KiB page descriptor */
#define PTE_AF        (1ull << 10)  /* access flag */
#define PTE_SH_INNER  (3ull << 8)   /* inner shareable (for Normal cacheable) */
#define PTE_ATTR(i)   (((uint64_t)(i)) << 2)

/* MAIR: attr0 = Device-nGnRnE (0x00), attr1 = Normal WB RW-allocate (0xFF),
 * attr2 = Normal inner+outer Non-Cacheable (0x44) for DMA-coherent scratch. */
#define MAIR_VALUE    0x44FF00ull
#define ATTR_DEVICE   0u
#define ATTR_NORMAL   1u
#define ATTR_NC       2u

#define L2_BLK        0x200000ull    /* 2 MiB */
#define L1_BLK        0x40000000ull  /* 1 GiB */

/* TCR_EL3: RES1(31,23) | T0SZ=32 | IRGN0=WB | ORGN0=WB | SH0=inner | TG0=4K |
 * PS=32-bit. VA/PA = 4 GiB, initial lookup at level 1 (4 entries). SoC-neutral;
 * a SoC may override it in soc.h if it ever needs a different geometry. */
#ifndef TCR_EL3_VALUE
#define TCR_EL3_VALUE 0x80803520u
#endif

/* Physical base of the 2 MiB iRAM block to cache: the load address floored to a
 * 2 MiB boundary. sc9832e -> 0x0, ums512 -> 0x50000000, ums9230 -> 0x65000000. */
#define IRAM_PA_BASE  ((uint64_t)DA_LOAD_ADDRESS & ~(L2_BLK - 1u))

/* The page tables live in pinned low iRAM when the SoC provides fixed addresses
 * (sc9832e), otherwise in ordinary .bss inside the cached iRAM block. */
#if defined(PGTABLE_L1_ADDR) && defined(PGTABLE_L2_ADDR)
static uint64_t *const l1 = (uint64_t *)(uintptr_t)PGTABLE_L1_ADDR;
static uint64_t *const l2 = (uint64_t *)(uintptr_t)PGTABLE_L2_ADDR;
#else
static uint64_t l2_tbl[512] __attribute__((aligned(4096)));
static uint64_t l1_tbl[4]   __attribute__((aligned(64)));
static uint64_t *const l1 = l1_tbl;
static uint64_t *const l2 = l2_tbl;
#endif

/* When the SoC carves an uncached DMA window out of the cached iRAM block
 * (UFS on ums9230), the single 2 MiB iRAM block is split into 4 KiB L3 pages
 * so that window can be Device-nGnRnE while the rest stays Normal cacheable. */
#ifdef UFS_DMA_BASE
static uint64_t l3_tbl[512] __attribute__((aligned(4096)));
#endif

static void build_tables(void)
{
	const unsigned gib = (unsigned)(IRAM_PA_BASE >> 30) & 3u;
	const unsigned blk = (unsigned)((IRAM_PA_BASE >> 21) & 0x1ffu);
	const uint64_t gbase = (uint64_t)gib * L1_BLK;
	unsigned i;

	/* L2 covers the 1 GiB that holds the iRAM: the single 2 MiB block holding
	 * the iRAM is Normal write-back cacheable, every other block is Device. */
	for (i = 0; i < 512u; i++) {
		uint64_t pa = gbase + (uint64_t)i * L2_BLK;
		l2[i] = pa | PTE_BLOCK | PTE_AF |
			(i == blk ? (PTE_SH_INNER | PTE_ATTR(ATTR_NORMAL))
				  : PTE_ATTR(ATTR_DEVICE));
	}

#ifdef UFS_DMA_BASE
	/* Split the iRAM 2 MiB block into 4 KiB L3 pages: every page Normal
	 * cacheable as before, except [UFS_DMA_BASE, UFS_DMA_BASE+UFS_DMA_SIZE)
	 * which is mapped Normal Non-Cacheable so UFS DMA descriptors placed there
	 * are coherent with the CPU -- the controller's writeback is seen with no
	 * cache maintenance, yet the CPU may still use ordinary (byte/unaligned)
	 * access patterns on it, unlike Device memory. The window is asserted at
	 * build time to lie inside this single block. */
	_Static_assert(((uint64_t)UFS_DMA_BASE & ~(L2_BLK - 1u)) == IRAM_PA_BASE &&
		       (((uint64_t)UFS_DMA_BASE + UFS_DMA_SIZE - 1u) & ~(L2_BLK - 1u))
			       == IRAM_PA_BASE,
		       "UFS_DMA window must lie within the single iRAM 2 MiB block");
	for (i = 0; i < 512u; i++) {
		uint64_t pa = IRAM_PA_BASE + (uint64_t)i * 0x1000u;
		bool nc = (pa >= (uint64_t)UFS_DMA_BASE &&
			   pa < (uint64_t)UFS_DMA_BASE + UFS_DMA_SIZE);
#if defined(UFS_DATA_CACHED) && UFS_DATA_CACHED
		/* The cached UFS bulk-data bounce is a WB slice carved back out of
		 * the NC window (fast CPU copy/CRC; the DMA sees physical SRAM, and
		 * ufs.c does explicit clean/invalidate around each transfer). With
		 * UFS_DATA_CACHED=0 the whole window stays NC automatically. */
		if (pa >= (uint64_t)DA_UFS_DATA_ADDR &&
		    pa < (uint64_t)DA_UFS_DATA_ADDR + DA_EMMC_STAGE)
			nc = false;
#endif
		l3_tbl[i] = pa | PTE_PAGE | PTE_AF | PTE_SH_INNER |
			PTE_ATTR(nc ? ATTR_NC : ATTR_NORMAL);
	}
	l2[blk] = (uint64_t)(uintptr_t)l3_tbl | PTE_TABLE;
#endif

	/* L1: the GiB holding the iRAM points at the L2 table; the other three are
	 * flat Device blocks (all MMIO windows are Device this way). */
	for (i = 0; i < 4u; i++)
		l1[i] = (i == gib)
			? ((uint64_t)(uintptr_t)l2 | PTE_TABLE)
			: ((uint64_t)i * L1_BLK | PTE_BLOCK | PTE_AF |
			   PTE_ATTR(ATTR_DEVICE));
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
