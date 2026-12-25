/*
 * ADI (Spreadtrum SPI-to-PMIC bus) read/write primitives — shared across SoCs.
 *
 * The ADI controller register layout (RD_CMD / RD_DATA / FIFO_STS and their
 * busy/full/empty bits) is the same IP on every SharkL-family SoC; only the
 * controller base, the PMIC slave window and the bus mode (normal vs 15-bit)
 * differ, and those come from soc.h. The per-SoC adi_init() (controller enable
 * + mode config) lives in soc/<SOC>/plat.c; these transfer primitives do not.
 *
 * 16-bit PMIC registers are addressed by their absolute slave address: a read
 * writes that address to RD_CMD and polls RD_DATA until the busy bit clears; a
 * write waits for FIFO room, stores the value at the slave address, then drains
 * so the effect (LDO/clock change) is visible before we proceed.
 */
#include "plat.h"
#include "log.h"

static int adi_addr_ok(uintptr_t reg)
{
	return (reg >= ADI_SLAVE_BASE && reg <= (ADI_SLAVE_BASE + ADI_SLAVE_SIZE));
}

int adi_read(uintptr_t ana_reg)
{
	uint32_t val;
	int cnt = 200000;

	if (!adi_addr_ok(ana_reg))
		return ERROR;

	/* Issue the read command; RD_DATA[31] is set until the read completes. */
	writel((uint32_t)ana_reg, REG_ADI_RD_CMD);
	do {
		val = readl(REG_ADI_RD_DATA);
	} while ((val & ADI_RD_BUSY) && --cnt);

	if (cnt == 0)
		return ERROR;

	/* RD_DATA[30:16] echoes the word address that was read; a mismatch means
	 * the value belongs to some other access. */
	if ((val >> 16) != (((uint32_t)ana_reg & 0xFFFFu) >> 2))
		return ERROR;

	return (int)(val & ADI_RD_VALU_MASK);
}

void adi_write(uintptr_t ana_reg, uint16_t val)
{
	int cnt;

	if (!adi_addr_ok(ana_reg))
		return;

	/* Wait for room in the write FIFO, push the value, then drain so the
	 * write is synchronous. Both waits are timeout-bounded. */
	cnt = 100000;
	while ((readl(REG_ADI_FIFO_STS) & ADI_FIFO_FULL) && --cnt)
		;

	writel(val, ana_reg);

	cnt = 100000;
	while (!(readl(REG_ADI_FIFO_STS) & ADI_FIFO_EMPTY) && --cnt)
		udelay(1);
}

void adi_setclr(uintptr_t ana_reg, uint16_t set, uint16_t clr)
{
	int v = adi_read(ana_reg);
	if (v < 0) {
		LOG("adi: read %p failed\n", (void *)ana_reg);
		return;
	}
	adi_write(ana_reg, (uint16_t)(((uint32_t)v & ~(uint32_t)clr) | set));
}
