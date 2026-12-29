/*
 * UFS Host Controller Interface, legacy single-queue register and descriptor
 * layout (UFSHCI 2.1, cross-checked against the TF-A/U-Boot ufshci.h and the
 * qogirl6 UFS SPL). All register offsets are from the host base in soc.h; the
 * SoC clock, reset and M-PHY registers are outside this block and belong to the
 * platform driver (soc/<SOC>/plat.c).
 *
 * The controller fetches little-endian DWORDs from the descriptor lists. Inside
 * the command descriptor the UPIUs -- including the SCSI CDB, the SCSI transfer
 * length and the query length -- are byte streams with BIG-endian multi-byte
 * fields, so those are written byte by byte (be16/be32 helpers in ufs.c) and
 * never as native words.
 *
 * Struct field order is the UFSHCI standard, confirmed against TF-A's
 * utrd_header_t: in DWORD6 the Response UPIU Length occupies bits [15:0] (the
 * low halfword at +0x18) and the Offset bits [31:16] (+0x1A); likewise PRDT
 * Length [15:0] / Offset [31:16] in DWORD7. Length and offset are both in
 * DWORD units.
 */
#ifndef __UFS_REGS_H__
#define __UFS_REGS_H__

#include "types.h"

/* ---- Host controller registers (offsets from UFS_BASE_ADDR) ----------- */
#define UFS_CAP          0x00u    /* controller capabilities (RO)          */
#define UFS_VER          0x08u    /* UFSHCI version (RO)                    */
#define UFS_IS           0x20u    /* interrupt status (W1C)                 */
#define UFS_IE           0x24u    /* interrupt enable                       */
#define UFS_HCS          0x30u    /* host controller status                 */
#define UFS_HCE          0x34u    /* host controller enable                 */
#define UFS_UECPA        0x38u    /* UIC error, PHY adapter layer           */
#define UFS_UECDL        0x3cu    /* UIC error, data link layer             */
#define UFS_UECN         0x40u    /* UIC error, network layer               */
#define UFS_UECT         0x44u    /* UIC error, transport layer             */
#define UFS_UECDME       0x48u    /* UIC error, DME                         */
#define UFS_UTRLBA       0x50u    /* UTP transfer req list base (lo)        */
#define UFS_UTRLBAU      0x54u    /* UTP transfer req list base (hi)        */
#define UFS_UTRLDBR      0x58u    /* UTP transfer req doorbell              */
#define UFS_UTRLCLR      0x5cu    /* UTP transfer req list clear            */
#define UFS_UTRLRSR      0x60u    /* UTP transfer req list run/stop         */
#define UFS_UTMRLBA      0x70u    /* UTP task mgmt req list base (lo)       */
#define UFS_UTMRLBAU     0x74u    /* UTP task mgmt req list base (hi)       */
#define UFS_UTMRLDBR     0x78u    /* UTP task mgmt req doorbell             */
#define UFS_UTMRLCLR     0x7cu    /* UTP task mgmt req list clear           */
#define UFS_UTMRLRSR     0x80u    /* UTP task mgmt req list run/stop        */
#define UFS_UICCMD       0x90u    /* UIC command                           */
#define UFS_UCMDARG1     0x94u    /* UIC command argument 1                 */
#define UFS_UCMDARG2     0x98u    /* UIC command argument 2 (result code)   */
#define UFS_UCMDARG3     0x9cu    /* UIC command argument 3 (DME value)     */

/* HCS (0x30) */
#define HCS_DP           BIT(0)   /* device present                        */
#define HCS_UTRLRDY      BIT(1)   /* transfer req list ready               */
#define HCS_UTMRLRDY     BIT(2)   /* task mgmt req list ready              */
#define HCS_UCRDY        BIT(3)   /* UIC command ready                     */

/* HCE (0x34) */
#define HCE_ENABLE       BIT(0)

/* IS (0x20, write-1-to-clear) */
#define IS_UCCS          BIT(10)  /* UIC command completion                */
/* Fatal set the controller cannot continue through: UTRL completion error
 * (b11) plus the device/host fatal error bits (b16/b17). Matches the SPL. */
#define IS_FATAL         (BIT(11) | BIT(16) | BIT(17))  /* 0x00030800 */

/* ---- UIC / DME -------------------------------------------------------- */
#define UIC_DME_GET          0x01u
#define UIC_DME_SET          0x02u
#define UIC_DME_PEER_GET     0x03u
#define UIC_DME_PEER_SET     0x04u
#define UIC_DME_LINKSTARTUP  0x16u

/* MIPI attributes written before the first link startup -- and ONLY these
 * two, per the qogirl6 SPL (do NOT transplant the ums9620 PHY attribute set). */
#define PA_LOCAL_TX_LCC_ENABLE      0x155eu   /* set 0: disable LCC          */
#define VS_DEBUG_SAVE_CONFIG_TIME   0xd0a0u   /* set 0x13 (vendor-specific)  */

/* UniPro PA attributes for the HS power-mode change (bring-up doc section 6). */
#define PA_ACTIVETXDATALANES        0x1560u   /* active TX lanes             */
#define PA_CONNECTEDTXDATALANES     0x1561u   /* connected TX lanes (DME_GET)*/
#define PA_TXGEAR                   0x1568u   /* target TX gear              */
#define PA_TXTERMINATION            0x1569u   /* 1 = terminated (HS)         */
#define PA_HSSERIES                 0x156au   /* HS rate series (2 = rate B) */
#define PA_PWRMODE                  0x1571u   /* write triggers the change   */
#define PA_ACTIVERXDATALANES        0x1580u   /* active RX lanes             */
#define PA_CONNECTEDRXDATALANES     0x1581u   /* connected RX lanes (DME_GET)*/
#define PA_RXGEAR                   0x1583u   /* target RX gear              */
#define PA_MAXRXHSGEAR              0x1587u   /* max RX HS gear capability   */
#define PA_RXTERMINATION            0x1584u   /* 1 = terminated (HS)         */
#define PA_PWRMODEUSERDATA0         0x15b0u   /* power-mode-change timing[0] */
#define PA_PWRMODEUSERDATA1         0x15b1u
#define PA_PWRMODEUSERDATA2         0x15b2u
#define PA_PWRMODEUSERDATA3         0x15b3u
#define PA_PWRMODEUSERDATA4         0x15b4u
#define PA_PWRMODEUSERDATA5         0x15b5u
#define DME_LOCAL_FC0_PROT_TO       0xd041u   /* DL FC0 protection timeout   */
#define DME_LOCAL_TC0_REPLAY_TO     0xd042u   /* DL TC0 replay timeout       */
#define DME_LOCAL_AFC0_REQ_TO       0xd043u   /* DL AFC0 request timeout     */

/* PA_PWRMode value: low nibble = TX mode, high nibble = RX mode. FAST = 1. */
#define PWRMODE_FAST_FAST           0x11u
#define HS_SERIES_B                 2u        /* rate B (observed operating)  */
#define UFS_HS_GEAR                 3u        /* HS-G3 (device known-good)    */
#define UFS_HS_LANES                2u        /* 2 data lanes                 */

/* JEDEC/mainline-standard DL power-mode-change local timing values (shared by
 * PA_PWRModeUserData0..2 and the DME_Local FC0/TC0/AFC0 timeouts). */
#define PWR_DL_FC0_PROT_TO          0x1fffu   /* 8191                        */
#define PWR_DL_TC0_REPLAY_TO        0xffffu   /* 65535                       */
#define PWR_DL_AFC0_REQ_TO          0x7fffu   /* 32767                       */

/* IS (0x20) power-mode-change completion + HCS (0x30) result field. */
#define IS_UPMS          BIT(4)    /* UIC power-mode-change completion       */
#define HCS_UPMCRS(h)    (((h) >> 8) & 7u)    /* UIC pwr-mode change status  */
#define UPMCRS_PWR_LOCAL 1u                    /* change succeeded locally    */

/* ---- UPIU ------------------------------------------------------------- */
/* Transaction type (UPIU byte 0) */
#define UPIU_NOP_OUT     0x00u
#define UPIU_COMMAND     0x01u
#define UPIU_QUERY_REQ   0x16u
#define UPIU_NOP_IN      0x20u
#define UPIU_RESPONSE    0x21u
#define UPIU_QUERY_RESP  0x36u

/* COMMAND UPIU flags (byte 1) */
#define UPIU_FLAG_READ   0x40u
#define UPIU_FLAG_WRITE  0x20u

/* Query function (byte 5), opcode (TSF byte 0 == UPIU byte 12) and IDNs */
#define QUERY_FUNC_READ      0x01u
#define QUERY_FUNC_WRITE     0x81u
#define QUERY_OP_READ_DESC   0x01u
#define QUERY_OP_READ_FLAG   0x05u
#define QUERY_OP_SET_FLAG    0x06u
#define FLAG_IDN_DEVICE_INIT 0x01u
#define DESC_IDN_UNIT        0x02u
/* Flag value byte within the query RESPONSE UPIU (vendor layout, RE'd). */
#define QUERY_RESP_FLAG_BYTE 0x17u

/* Unit Descriptor fields */
#define UD_LOGICAL_BLK_SIZE  0x0au   /* bLogicalBlockSize: log2(bytes)      */
#define UD_LOGICAL_BLK_COUNT 0x0bu   /* qLogicalBlockCount: big-endian u64  */

/* ---- SCSI (carried in the COMMAND UPIU CDB) --------------------------- */
#define SCSI_TEST_UNIT_READY 0x00u
#define SCSI_REQUEST_SENSE   0x03u   /* drains a pending CHECK CONDITION     */
#define SCSI_READ10          0x28u
#define SCSI_WRITE10         0x2au
#define SCSI_FLAG_FUA        0x08u   /* CDB byte 1: force unit access       */

/* SCSI status byte (UFS Response UPIU byte 7) */
#define SCSI_STAT_GOOD       0x00u
#define SCSI_STAT_CHECK_COND 0x02u   /* sense data pending (e.g. UNIT ATTN)  */
/* REQUEST SENSE(6) fixed-format reply: 18 bytes, sense key = byte2 & 0x0f,
 * ASC = byte12, ASCQ = byte13. */
#define REQ_SENSE_LEN        18u
#define SENSE_KEY_OFF        2u
#define SENSE_ASC_OFF        12u
#define SENSE_ASCQ_OFF       13u

/* ---- UTP transfer request descriptor (UTRD) --------------------------- */
#define UTRD_CT_UFS      BIT(28)  /* command type 1 (UFS)                   */
#define UTRD_TO_DEVICE   BIT(25)  /* data direction host -> device (write)  */
#define UTRD_FROM_DEVICE BIT(26)  /* data direction device -> host (read)   */
#define OCS_INVALID      0x0fu    /* OCS seed; controller writes the result */
#define OCS_MASK         0x0fu

/* DWORD0 by command class */
#define UTRD_DW0_CMD     (UTRD_CT_UFS)                      /* NOP/QUERY/TUR */
#define UTRD_DW0_READ    (UTRD_CT_UFS | UTRD_FROM_DEVICE)
#define UTRD_DW0_WRITE   (UTRD_CT_UFS | UTRD_TO_DEVICE)

/* Fixed layout within the command descriptor, in DWORDs (see ufs_ucd_t) */
#define UTRD_RSP_OFF_DW  0x80u    /* response UPIU at UCD + 0x200           */
#define UTRD_PRDT_OFF_DW 0x100u   /* PRDT at UCD + 0x400                    */

/* Response UPIU length by command class (DWORDs) */
#define RSP_LEN_SHORT_DW 0x08u    /* NOP IN / flag query response (32 B)    */
#define RSP_LEN_DESC_DW  0x80u    /* descriptor read response + data        */
#define RSP_LEN_SCSI_DW  0x0du    /* SCSI RESPONSE UPIU incl. sense (52 B)  */

#define PRD_MAX_BYTES    0x40000u /* max bytes per PRDT entry (256 KiB)     */

typedef struct {
	uint32_t dw0, dw1, ocs, dw3;
	uint32_t ucd_lo, ucd_hi;
	uint16_t rsp_len, rsp_off;     /* DWORDs: length [15:0], offset [31:16] */
	uint16_t prdt_len, prdt_off;   /* entries [15:0], DWORD offset [31:16]  */
} ufs_utrd_t;

typedef struct {
	uint8_t type, flags, lun, tag;
	uint8_t cmd_set, function, response, status;
	uint8_t ehs_len, device_info, data_len[2];  /* data_len: big-endian u16 */
	uint8_t tsf[20];               /* command: expected-length(be32) + CDB  */
} ufs_upiu_t;

typedef struct {
	uint32_t dw0, dw1, ocs, dw3;
	ufs_upiu_t req, rsp;
} ufs_utmrd_t;

typedef struct {
	uint32_t base_lo, base_hi, rsvd, dbc;  /* dbc = byte count minus one */
} ufs_prd_t;

/* Command descriptor (UCD). The response area is reserved whole so a descriptor
 * read's data segment lands at +0x220 (right after the 32-byte query response);
 * the PRDT sits at +0x400. */
typedef struct {
	ufs_upiu_t req;
	uint8_t pad[0x200 - sizeof(ufs_upiu_t)];
	ufs_upiu_t rsp;
	uint8_t data[0x200 - sizeof(ufs_upiu_t)];
	ufs_prd_t prdt[8];
} ufs_ucd_t;

_Static_assert(sizeof(ufs_utrd_t) == 32, "UTRD size");
_Static_assert(sizeof(ufs_upiu_t) == 32, "UPIU size");
_Static_assert(sizeof(ufs_utmrd_t) == 80, "UTMRD size");
_Static_assert(sizeof(ufs_prd_t) == 16, "PRD size");
_Static_assert(__builtin_offsetof(ufs_ucd_t, rsp) == 0x200, "response offset");
_Static_assert(__builtin_offsetof(ufs_ucd_t, data) == 0x220, "resp data offset");
_Static_assert(__builtin_offsetof(ufs_ucd_t, prdt) == 0x400, "PRDT offset");

#endif /* __UFS_REGS_H__ */
