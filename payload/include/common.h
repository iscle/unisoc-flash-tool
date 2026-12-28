#ifndef __COMMON_H__
#define __COMMON_H__

#include "types.h"

/* ---- MMIO accessors --------------------------------------------------- */
#define REG8(a)  (*(volatile uint8_t  *)(uintptr_t)(a))
#define REG16(a) (*(volatile uint16_t *)(uintptr_t)(a))
#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

static inline uint32_t readl(uintptr_t a)          { return REG32(a); }

/* Fault-tolerant 32-bit read: if the access aborts (unmapped/secure address),
 * the boot.S sync handler skips the faulting load and this returns the
 * preset sentinel instead of wedging the device. For debug probing only. */
static inline uint32_t readl_safe(uintptr_t a)
{
	uint32_t v = 0xDEADFACEu;
	__asm__ volatile("ldr %w0, [%1]" : "+r"(v) : "r"(a) : "memory");
	return v;
}
static inline void     writel(uint32_t v, uintptr_t a) { REG32(a) = v; }
static inline uint8_t  readb(uintptr_t a)          { return REG8(a); }
static inline void     writeb(uint8_t v, uintptr_t a)  { REG8(a) = v; }
static inline uint16_t readw(uintptr_t a)          { return REG16(a); }
static inline void     writew(uint16_t v, uintptr_t a) { REG16(a) = v; }

static inline void setbits32(uintptr_t a, uint32_t m)  { REG32(a) |= m; }
static inline void clrbits32(uintptr_t a, uint32_t m)  { REG32(a) &= ~m; }

/* ---- return codes ----------------------------------------------------- */
#define SUCCESS  0
#define ERROR   (-1)

/* ---- misc utilities --------------------------------------------------- */
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define ALIGN_UP(x, a)   (((x) + ((a) - 1)) & ~((typeof(x))(a) - 1))
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))

/* ---- barriers --------------------------------------------------------- */
#define dmb() __asm__ volatile("dmb sy" ::: "memory")
#define dsb() __asm__ volatile("dsb sy" ::: "memory")
#define isb() __asm__ volatile("isb"    ::: "memory")

/*
 * Delays run off the ARM architected timer (CNTPCT_EL0), a fixed-frequency
 * counter that ticks at a KNOWN rate (CNTFRQ_EL0) independent of the CPU core
 * clock. The BootROM leaves the core clock unconfigured, so a cycle-counted
 * busy loop would be wildly miscalibrated; the architected timer makes every
 * delay and every status-poll timeout real wall-clock time regardless of core
 * speed. CNTFRQ is programmed by early firmware (typically 26 MHz here); if it
 * reads implausibly we fall back to a conservative cycle-counted busy loop.
 */
static inline uint64_t arch_timer_cnt(void)
{
	uint64_t v;
	__asm__ volatile("isb; mrs %0, cntpct_el0" : "=r"(v) :: "memory");
	return v;
}

static inline uint32_t arch_timer_hz(void)
{
	uint64_t v;
	__asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
	return (uint32_t)v;
}

static inline void udelay(uint32_t us)
{
	uint32_t hz = arch_timer_hz();

	if (hz >= 1000000u && hz <= 200000000u) {
		uint64_t start = arch_timer_cnt();
		uint64_t ticks = ((uint64_t)us * hz) / 1000000u;
		while ((arch_timer_cnt() - start) < ticks)
			;
	} else {
		/* Fallback: conservative cycle-counted loop (~few hundred MHz). */
		volatile uint32_t n = us * 200u;
		while (n--)
			__asm__ volatile("" ::: "memory");
	}
}

static inline void mdelay(uint32_t ms)
{
	while (ms--)
		udelay(1000);
}

/* ---- tiny freestanding mem/str ---------------------------------------- */
static inline void *memset(void *s, int c, size_t n)
{
	uint8_t *p = (uint8_t *)s;
	while (n--)
		*p++ = (uint8_t)c;
	return s;
}

static inline void *memcpy(void *d, const void *s, size_t n)
{
	uint8_t *dp = (uint8_t *)d;
	const uint8_t *sp = (const uint8_t *)s;
	while (n--)
		*dp++ = *sp++;
	return d;
}

static inline void *memmove(void *d, const void *s, size_t n)
{
	uint8_t *dp = (uint8_t *)d;
	const uint8_t *sp = (const uint8_t *)s;
	if (dp == sp || n == 0)
		return d;
	if (dp < sp) {
		while (n--)
			*dp++ = *sp++;
	} else {
		dp += n;
		sp += n;
		while (n--)
			*--dp = *--sp;
	}
	return d;
}

static inline int memcmp(const void *a, const void *b, size_t n)
{
	const uint8_t *pa = (const uint8_t *)a, *pb = (const uint8_t *)b;
	while (n--) {
		if (*pa != *pb)
			return (int)*pa - (int)*pb;
		pa++; pb++;
	}
	return 0;
}

static inline size_t strlen(const char *s)
{
	const char *p = s;
	while (*p)
		p++;
	return (size_t)(p - s);
}

#endif /* __COMMON_H__ */
