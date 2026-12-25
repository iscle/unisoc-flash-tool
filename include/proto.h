#ifndef __PROTO_H__
#define __PROTO_H__

/* Initialize protocol state (buffers, sequence tracking). */
void proto_init(void);

/* Run the command dispatch loop forever. Every receive is timeout-bounded and
 * every malformed/truncated/bad-CRC frame flushes the endpoint, emits a typed
 * NAK and returns to idle — it never blocks or requires a reset. */
void proto_run(void);

#endif /* __PROTO_H__ */
