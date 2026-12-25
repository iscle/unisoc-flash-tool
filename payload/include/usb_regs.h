/*
  * Mentor MUSB 2.0 High-Speed USB device controller register map + Spreadtrum
 * scatter-gather DMA linklist engine. Register facts from the BSP
 * sprd_musb2_driver.c / sprd_musb2_def.h; re-expressed here.
 *
 * Base 0x20200000. Bulk IN = EP5 (addr 0x85), bulk OUT = EP6 (addr 0x06).
 * DMA channel for IN(TX) = 5, for OUT(RX) = ep+15 = 21.
 */
#ifndef __USB_REGS_H__
#define __USB_REGS_H__

#include "types.h"
#include "config.h"
#include "common.h"

#define MUSB_B(off)  REG8(USB_BASE_ADDR + (off))
#define MUSB_H(off)  REG16(USB_BASE_ADDR + (off))
#define MUSB_W(off)  REG32(USB_BASE_ADDR + (off))

/* ---- core common registers ---- */
#define MUSB_FADDR      0x00   /* u8  */
#define MUSB_POWER      0x01   /* u8  */
#define MUSB_INTRTX     0x02   /* u16 */
#define MUSB_INTRRX     0x04   /* u16 */
#define MUSB_INTRTXE    0x06   /* u16 */
#define MUSB_INTRRXE    0x08   /* u16 */
#define MUSB_INTRUSB    0x0A   /* u8  */
#define MUSB_INTRUSBE   0x0B   /* u8  */
#define MUSB_INDEX      0x0E   /* u8  */
#define MUSB_CSR0L      0x12   /* u8  (INDEX=0) */
#define MUSB_COUNT0     0x18
#define MUSB_EP0_FIFO   0x20   /* u8 PIO data port */

/* POWER bits */
#define POWER_SOFTCONN  BIT(6)
#define POWER_HSENAB    BIT(5)
#define POWER_HSMODE    BIT(4)   /* status: HS negotiated */
#define POWER_INIT      (POWER_SOFTCONN | POWER_HSENAB)  /* 0x60 */

/* INTRUSB bits */
#define INTRUSB_RESET   BIT(2)

/* EP0 CSR0 (peripheral) bits */
#define CSR0_RXPKTRDY   BIT(0)
#define CSR0_TXPKTRDY   BIT(1)
#define CSR0_DATAEND    BIT(3)
#define CSR0_SVC_RXPKTRDY BIT(6)

/* ---- indexed per-EP registers (stride 0x10 from 0x100) ---- */
#define MUSB_TXMAXP(n)   (0x100 + (n) * 0x10)   /* u16 */
#define MUSB_TXCSRL(n)   (0x102 + (n) * 0x10)   /* u8  */
#define MUSB_TXCSRH(n)   (0x103 + (n) * 0x10)   /* u8  */
#define MUSB_RXMAXP(n)   (0x104 + (n) * 0x10)   /* u16 */
#define MUSB_RXCSRL(n)   (0x106 + (n) * 0x10)   /* u8  */
#define MUSB_RXCSRH(n)   (0x107 + (n) * 0x10)   /* u8  */
#define MUSB_RXCOUNT(n)  (0x108 + (n) * 0x10)   /* u16 */

/* FIFO size/addr config */
#define MUSB_TX_FIFOS   0x62   /* u8  */
#define MUSB_RX_FIFOS   0x63   /* u8  */
#define MUSB_TX_FIFOA   0x64   /* u16 */
#define MUSB_RX_FIFOA   0x66   /* u16 */

/* ---- Spreadtrum DMA linklist engine (offsets from USB base) ---- */
#define MUSB_DMA_CHN_PAUSE(n)      (0x1C00 + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_CFG(n)        (0x1C04 + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_INTR(n)       (0x1C08 + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_ADDR(n)       (0x1C0C + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_LEN(n)        (0x1C10 + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_LLIST_PTR(n)  (0x1C14 + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_BYTE_CNT(n)   (0x1C18 + ((n) - 1) * 0x20)
#define MUSB_DMA_CHN_REQ(n)        (0x1C1C + ((n) - 1) * 0x20)

#define DMA_CFG_EN          0x1u        /* enable + trigger channel */
#define DMA_INTR_LLIST_DONE BIT(18)     /* linklist-end status (polled) */
#define DMA_INTR_EN_TX      0x04u       /* enable mask (IN)  */
#define DMA_INTR_EN_RX      0x14u       /* enable mask (OUT) */
#define DMA_INTR_CLR_TX     0x04000000u /* W1C (IN)  */
#define DMA_INTR_CLR_RX     0x14000000u /* W1C (OUT) */

/* Endpoints / channels / packet sizes */
#define USB_EP_IN       5
#define USB_EP_OUT      6
#define USB_DMA_CH_TX   5
#define USB_DMA_CH_RX   21              /* ep_out + 15 */
#define USB_MAXP_HS     0x200           /* 512 */
#define USB_MAXP_FS     0x40            /* 64  */

#endif /* __USB_REGS_H__ */
