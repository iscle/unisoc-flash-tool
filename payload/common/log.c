#include "log.h"
#include "common.h"
#include "config.h"
#include "uart.h"

#include <stdarg.h>

static uint8_t  s_ring[DA_LOG_SIZE];
static uint32_t s_head;      /* next write index                      */
static bool     s_wrapped;   /* true once the ring has filled at least once */

void log_init(void)
{
	s_head = 0;
	s_wrapped = false;
	memset(s_ring, 0, sizeof(s_ring));
	uart_init();                 /* mirror the log to the serial console */
}

static void put(char c)
{
	s_ring[s_head++] = (uint8_t)c;
	if (s_head >= DA_LOG_SIZE) {
		s_head = 0;
		s_wrapped = true;
	}
	uart_putc(c);                /* live serial console, in addition to the ring */
}

static void puts_(const char *s)
{
	while (*s)
		put(*s++);
}

static void put_unsigned(uint32_t v, uint32_t base, int upper, int width, char pad)
{
	char tmp[16];
	const char *digs = upper ? "0123456789ABCDEF" : "0123456789abcdef";
	int n = 0;

	if (v == 0)
		tmp[n++] = '0';
	while (v) {
		tmp[n++] = digs[v % base];
		v /= base;
	}
	while (n < width) {
		if (n < (int)sizeof(tmp))
			tmp[n++] = pad;
		else
			break;
	}
	while (n--)
		put(tmp[n]);
}

void log_printf(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);

	for (; *fmt; fmt++) {
		if (*fmt != '%') {
			put(*fmt);
			continue;
		}
		fmt++;

		char pad = ' ';
		int width = 0;
		if (*fmt == '0') {
			pad = '0';
			fmt++;
		}
		while (*fmt >= '0' && *fmt <= '9') {
			width = width * 10 + (*fmt - '0');
			fmt++;
		}

		switch (*fmt) {
		case 'c':
			put((char)va_arg(ap, int));
			break;
		case 's':
			puts_(va_arg(ap, const char *));
			break;
		case 'd': {
			int v = va_arg(ap, int);
			if (v < 0) {
				put('-');
				put_unsigned((uint32_t)(-v), 10, 0, width, pad);
			} else {
				put_unsigned((uint32_t)v, 10, 0, width, pad);
			}
			break;
		}
		case 'u':
			put_unsigned(va_arg(ap, uint32_t), 10, 0, width, pad);
			break;
		case 'x':
			put_unsigned(va_arg(ap, uint32_t), 16, 0, width, pad);
			break;
		case 'X':
			put_unsigned(va_arg(ap, uint32_t), 16, 1, width, pad);
			break;
		case 'p': {
			uint64_t v = (uint64_t)(uintptr_t)va_arg(ap, void *);
			puts_("0x");
			put_unsigned((uint32_t)(v >> 32), 16, 0, 8, '0');
			put_unsigned((uint32_t)(v & 0xffffffffu), 16, 0, 8, '0');
			break;
		}
		case '%':
			put('%');
			break;
		case '\0':
			va_end(ap);
			return;
		default:
			put('%');
			put(*fmt);
			break;
		}
	}
	va_end(ap);
}

uint32_t log_snapshot(uint8_t *dst, uint32_t max)
{
	uint32_t n = 0;

	if (s_wrapped) {
		/* oldest half: [head .. end) */
		uint32_t i;
		for (i = s_head; i < DA_LOG_SIZE && n < max; i++)
			dst[n++] = s_ring[i];
	}
	/* newest half: [0 .. head) */
	uint32_t i;
	for (i = 0; i < s_head && n < max; i++)
		dst[n++] = s_ring[i];

	return n;
}
