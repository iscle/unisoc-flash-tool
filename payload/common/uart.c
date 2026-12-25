/*
 * Polled UART console for the Spreadtrum SC8800X serial block.
 *
 * Register map (offsets from UART_BASE_ADDR), from the BSP serial driver
 * (serial_sc8800x.c / sio_drv.h):
 *   +0x00 TXD   write a byte to transmit
 *   +0x04 RXD   received byte
 *   +0x0C STS1  status: TX FIFO count = (STS1 >> 8) & 0xFF; RX count = STS1 & 0xFF
 *   +0x10 IEN   interrupt enable (we clear it; polled operation)
 *   +0x18 CTL0  line control: 8 data bits (3<<2) | 1 stop bit (1<<4) = 0x1C
 *   +0x1C CTL1  (0)
 *   +0x20 CTL2  (0)
 *   +0x24 CLKD0  baud divisor low 16 bits
 *   +0x28 CLKD1  baud divisor high 16 bits
 *
 * TX is ready when the TX FIFO fill count field reads 0. The UART source clock
 * (UART_SRC_CLK_HZ, 26 MHz on these SoCs) and the divisor give the baud:
 *   divisor = (src + baud/2) / baud.  115200 @ 26 MHz -> 226 (0xE2).
 *
 * The clock gate (UART_APB_EB_REG / UART_APB_EB_BIT) is enabled defensively;
 * the BootROM has usually already done it and set the pin-mux.
 */
#include "uart.h"
#include "common.h"
#include "config.h"      /* soc.h: UART_BASE_ADDR, UART_APB_EB_*, UART_SRC_CLK_HZ */

#define UART_BAUD           115200u

#define UART_TXD            (UART_BASE_ADDR + 0x00u)
#define UART_STS1           (UART_BASE_ADDR + 0x0Cu)
#define UART_IEN            (UART_BASE_ADDR + 0x10u)
#define UART_CTL0           (UART_BASE_ADDR + 0x18u)
#define UART_CTL1           (UART_BASE_ADDR + 0x1Cu)
#define UART_CTL2           (UART_BASE_ADDR + 0x20u)
#define UART_CLKD0          (UART_BASE_ADDR + 0x24u)
#define UART_CLKD1          (UART_BASE_ADDR + 0x28u)

#define UART_CTL0_8N1       0x1Cu        /* 8 data bits | 1 stop bit, no parity */
#define UART_TX_FIFO_CNT(s) (((s) >> 8) & 0xFFu)

void uart_init(void)
{
	uint32_t div = (UART_SRC_CLK_HZ + UART_BAUD / 2u) / UART_BAUD;

	/* Defensively enable the UART APB clock gate. */
	setbits32(UART_APB_EB_REG, UART_APB_EB_BIT);

	writel(0, UART_IEN);                 /* polled, no interrupts */
	writel(UART_CTL0_8N1, UART_CTL0);
	writel(0, UART_CTL1);
	writel(0, UART_CTL2);
	writel(div & 0xFFFFu, UART_CLKD0);
	writel((div >> 16) & 0xFFFFu, UART_CLKD1);
}

void uart_putc(char c)
{
	int cnt = 1000000;

	while (UART_TX_FIFO_CNT(readl(UART_STS1)) != 0 && --cnt)
		;
	writel((uint8_t)c, UART_TXD);
}
