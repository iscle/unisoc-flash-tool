/*
 * Minimal polled UART console (Spreadtrum SC8800X serial IP).
 *
 * Shared across SoCs: the register layout is identical; only the base address
 * and the APB clock-enable bit differ (both from soc.h). The log ring mirrors
 * every byte here (see log.c) so a serial terminal shows a live console in
 * addition to the USB DUMP_LOG snapshot. 115200 8N1.
 */
#ifndef __UART_H__
#define __UART_H__

/* Enable the UART clock gate and program 115200 8N1. Safe to call once at
 * start of day; idempotent. */
void uart_init(void);

/* Transmit one byte, blocking until the TX FIFO can accept it. '\n' is sent
 * as-is (callers that want CRLF emit '\r' themselves). */
void uart_putc(char c);

#endif /* __UART_H__ */
