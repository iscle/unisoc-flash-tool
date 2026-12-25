/*
 * Fixed iRAM ring-buffer log. Captures printf-style events (init steps,
 * command trace, error reasons). Retrievable over USB at any time via the
 * DUMP_LOG command, including after a failure.
 */
#ifndef __LOG_H__
#define __LOG_H__

#include "types.h"

void log_init(void);

/* Append a formatted line. Supported conversions (no float):
 *   %c %s %% %d %u %x %X %p   with optional zero-pad width, e.g. %08x.
 * A trailing newline is NOT added automatically; include it in fmt. */
void log_printf(const char *fmt, ...);

/* Linearize the ring (oldest -> newest) into dst; returns bytes written. */
uint32_t log_snapshot(uint8_t *dst, uint32_t max);

#define LOG(...) log_printf(__VA_ARGS__)

#endif /* __LOG_H__ */
