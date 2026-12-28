/*
 * unisoc-dl: host tool for the Unisoc/Spreadtrum download agent.
 *
 * Two stacked protocols (design §6):
 *   stage 0  the stock Spreadtrum BSL loader handshake, to upload + exec our
 *            payload into iRAM   -> `load`
 *   stage 1  our custom framed protocol, once the agent is running -> everything else
 *
 * Partition names are resolved host-side from the GPT over raw block I/O.
 */
#include "usb_transport.h"
#include "bsl.h"
#include "daclient.h"
#include "gpt.h"
#include "sparse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <errno.h>

static const char *part_names[] = { "user", "boot1", "boot2", "rpmb" };

static int parse_part(const char *s, uint8_t *out)
{
	int i;
	for (i = 0; i < 4; i++)
		if (strcasecmp(s, part_names[i]) == 0) { *out = (uint8_t)i; return 0; }
	return -1;
}

static int parse_u32(const char *s, uint32_t *out)
{
	char *end;
	unsigned long v = strtoul(s, &end, 0);
	if (*end || end == s)
		return -1;
	*out = (uint32_t)v;
	return 0;
}

/* ---- per-SoC loader profile ----------------------------------------------
 * The custom protocol and the BSL handshake (VID/PID 0x1782/0x4d00) are the
 * same across SoCs; only the iRAM load address the payload is linked at and the
 * BootROM saved-LR slot used by the (optional) --exec-lr workaround differ.
 * Select with `--soc <name>`; default is the first entry. */
typedef struct {
	const char *name;
	uint32_t    iram_load;      /* must match the payload's DA_LOAD_ADDRESS */
	uint32_t    exec_lr_slot;   /* BootROM saved-LR slot for --exec-lr      */
} soc_profile_t;

static const soc_profile_t soc_profiles[] = {
	{ "sc9832e", 0x00005000u, 0x4f18u },   /* HW-verified: iRAM is low-based */
	/* ums512: iRAM base/geometry match sc9832e; exec-lr slot unconfirmed on
	 * hardware (only used with --exec-lr, which defaults off). */
	{ "ums512",  0x50003000u, 0x4f18u },
	/* ums9230 (qogirl6): iRAM download address UNCONFIRMED from source --
	 * placeholder in the SharkL6 AON public-SRAM region; must match the
	 * payload's DA_LOAD_ADDRESS (override with a trailing [addr] to `load`,
	 * or rebuild both sides). exec-lr slot unknown (only used with --exec-lr). */
	{ "ums9230", 0x65000000u, 0u },
};
#define N_SOC (sizeof(soc_profiles) / sizeof(soc_profiles[0]))

static const soc_profile_t *g_soc = &soc_profiles[0];

static int set_soc(const char *name)
{
	size_t i;
	for (i = 0; i < N_SOC; i++)
		if (strcasecmp(name, soc_profiles[i].name) == 0) {
			g_soc = &soc_profiles[i];
			return 0;
		}
	return -1;
}

static void usage(void)
{
	printf(
"unisoc-dl - Unisoc/Spreadtrum download-agent host tool\n\n"
"Usage: unisoc-dl [--soc NAME] [--wait MS] <command> [args]\n\n"
"  --soc NAME   target SoC: sc9832e (default) | ums512 | ums9230\n"
"               (sets the default iRAM load address and exec-lr slot)\n\n"
"Loader (stage 0, device in BootROM download mode):\n"
"  load <payload.bin> [addr] [--exec-lr [slot]]   upload payload to iRAM and run it\n"
"  stage <payload.bin> [addr]        upload to iRAM but do NOT run (debug)\n"
"  peek <addr> <len> [-o file]       read device memory (BSL_CMD_READ_FLASH, debug)\n\n"
"Agent (stage 1, payload running):\n"
"  init  [plat|emmc|all]             bring up a peripheral on demand (default all)\n"
"  info                              HELLO: chip/eMMC info, max chunk\n"
"  ping                              liveness check\n"
"  gpt                               read + print the GPT\n"
"  read  <part> <lba> <count> [-o f] raw block read (part: user/boot1/boot2/rpmb)\n"
"  write <part> <lba> <file>         raw block write\n"
"  erase <part> <lba> <count>        erase/trim blocks\n"
"  dump  <name> -o <file>            resolve a GPT partition and read it out\n"
"  flash <name> <file>               resolve a GPT partition and write an image\n"
"  pull-log [-o file]                fetch the device iRAM log\n"
"  read-reg  <addr>                  32-bit MMIO peek\n"
"  write-reg <addr> <val>            32-bit MMIO poke\n"
"  reset [normal|loader]             reboot the device\n\n"
"  autoload <payload.bin> [addr] ... load, then run an agent command, e.g.:\n"
"           autoload da.bin -- info\n");
}

/* ---- stage 1 context setup ---- */

static int agent_connect(da_ctx *c, unsigned wait_ms, int reconfigure)
{
	memset(c, 0, sizeof(*c));
	c->dev = usb_open(wait_ms);
	if (!c->dev)
		return -1;
	if (reconfigure)
		usb_reconfigure(c->dev);

	da_hello_t hi;
	int rc = da_hello(c, &hi);
	if (rc != DA_OK) {
		fprintf(stderr, "agent: HELLO failed (%d) - is the payload running?\n", rc);
		usb_close(c->dev);
		return -1;
	}
	return 0;
}

static void print_hello(const da_hello_t *hi)
{
	printf("proto version : %u\n", hi->proto_version);
	printf("fw version    : %u.%u.%u\n", (hi->fw_version >> 16) & 0xff,
	       (hi->fw_version >> 8) & 0xff, hi->fw_version & 0xff);
	printf("max chunk     : %u bytes\n", hi->max_chunk);
	printf("block size    : %u bytes\n", hi->block_size);
	printf("capacity      : %llu blocks (%.2f GiB)\n",
	       (unsigned long long)hi->sec_count,
	       (double)hi->sec_count * hi->block_size / (1024.0 * 1024 * 1024));
	printf("bus width     : %u-bit%s\n", hi->bus_width, hi->hs ? " HS" : "");
	printf("eMMC CID      : %08x %08x %08x %08x\n",
	       hi->cid[3], hi->cid[2], hi->cid[1], hi->cid[0]);
}

/* ---- commands ---- */

static int cmd_load(int argc, char **argv, unsigned wait_ms)
{
	uint32_t addr = g_soc->iram_load, lr = 0;
	const char *file = NULL;
	int use_lr = 0, i;

	for (i = 0; i < argc; i++) {
		if (strcmp(argv[i], "--exec-lr") == 0) {
			use_lr = 1;
			lr = g_soc->exec_lr_slot;
			if (i + 1 < argc && argv[i + 1][0] != '-') {
				uint32_t v;
				if (parse_u32(argv[++i], &v) == 0) lr = v;
			}
		} else if (!file) {
			file = argv[i];
		} else {
			parse_u32(argv[i], &addr);
		}
	}
	if (!file) { fprintf(stderr, "load: need <payload.bin>\n"); return 2; }

	FILE *f = fopen(file, "rb");
	if (!f) { fprintf(stderr, "load: %s: %s\n", file, strerror(errno)); return 1; }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (sz <= 0) { fprintf(stderr, "load: empty file\n"); fclose(f); return 1; }
	uint8_t *blob = malloc(sz);
	if (!blob) { fprintf(stderr, "load: out of memory\n"); fclose(f); return 1; }
	if (fread(blob, 1, sz, f) != (size_t)sz) { fclose(f); free(blob); return 1; }
	fclose(f);

	usb_dev_t *d = usb_open(wait_ms);
	if (!d) { free(blob); return 1; }

	printf("load: %s (%ld bytes) -> iRAM 0x%08x%s\n", file, sz, addr,
	       use_lr ? " [exec-lr]" : "");
	int rc = bsl_load_and_exec(d, addr, blob, sz, 528, use_lr ? lr : 0);
	usb_close(d);
	free(blob);

	if (rc != 0) { fprintf(stderr, "load: failed\n"); return 1; }
	printf("load: payload executing\n");
	return 0;
}

/* Debug (stage 0): upload a payload to iRAM WITHOUT executing it, so the bytes
 * can be read back with `peek` to confirm the BootROM actually honoured the
 * target address. */
static int cmd_stage(int argc, char **argv, unsigned wait_ms)
{
	uint32_t addr = g_soc->iram_load;
	const char *file = NULL;
	int i;

	for (i = 0; i < argc; i++) {
		if (!file) file = argv[i];
		else parse_u32(argv[i], &addr);
	}
	if (!file) { fprintf(stderr, "stage: need <payload.bin>\n"); return 2; }

	FILE *f = fopen(file, "rb");
	if (!f) { fprintf(stderr, "stage: %s: %s\n", file, strerror(errno)); return 1; }
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (sz <= 0) { fprintf(stderr, "stage: empty file\n"); fclose(f); return 1; }
	uint8_t *blob = malloc(sz);
	if (!blob) { fprintf(stderr, "stage: out of memory\n"); fclose(f); return 1; }
	if (fread(blob, 1, sz, f) != (size_t)sz) { fclose(f); free(blob); return 1; }
	fclose(f);

	usb_dev_t *d = usb_open(wait_ms);
	if (!d) { free(blob); return 1; }
	printf("stage: %s (%ld bytes) -> iRAM 0x%08x (no exec)\n", file, sz, addr);
	int rc = bsl_stage(d, addr, blob, sz, 528);
	usb_close(d);
	free(blob);
	if (rc != 0) { fprintf(stderr, "stage: failed\n"); return 1; }
	printf("stage: ok (read back with: peek 0x%08x <len>)\n", addr);
	return 0;
}

/* Debug (stage 0): read device memory via BSL_CMD_READ_FLASH and hexdump it
 * (or -o to a file). Lets us check what the BootROM has at an iRAM address. */
static int cmd_peek(int argc, char **argv, unsigned wait_ms)
{
	uint32_t addr, len;
	const char *ofile = NULL;
	int i;

	if (argc < 2 || parse_u32(argv[0], &addr) || parse_u32(argv[1], &len)) {
		fprintf(stderr, "peek: <addr> <len> [-o file]\n"); return 2;
	}
	for (i = 2; i < argc; i++)
		if (!strcmp(argv[i], "-o") && i + 1 < argc) ofile = argv[++i];
	if (len == 0 || len > (16u << 20)) { fprintf(stderr, "peek: bad len\n"); return 2; }

	uint8_t *buf = calloc(1, len);
	if (!buf) return 1;
	usb_dev_t *d = usb_open(wait_ms);
	if (!d) { free(buf); return 1; }
	int got = bsl_read_mem(d, addr, buf, len);
	usb_close(d);
	if (got < 0) {
		fprintf(stderr, "peek: read failed (BootROM may not support READ_FLASH)\n");
		free(buf); return 1;
	}

	if (ofile) {
		FILE *o = fopen(ofile, "wb");
		if (!o) { free(buf); return 1; }
		fwrite(buf, 1, got, o); fclose(o);
		printf("peek: %d bytes @0x%08x -> %s\n", got, addr, ofile);
	} else {
		int off;
		printf("peek: %d bytes @0x%08x\n", got, addr);
		for (off = 0; off < got; off += 16) {
			int j, n = got - off < 16 ? got - off : 16;
			printf("%08x  ", addr + off);
			for (j = 0; j < 16; j++) {
				if (j < n) printf("%02x ", buf[off + j]);
				else printf("   ");
				if (j == 7) printf(" ");
			}
			printf(" |");
			for (j = 0; j < n; j++)
				putchar(buf[off + j] >= 0x20 && buf[off + j] < 0x7f ? buf[off + j] : '.');
			printf("|\n");
		}
	}
	free(buf);
	return 0;
}

static int cmd_info(da_ctx *c)
{
	da_hello_t hi;
	if (da_hello(c, &hi) != DA_OK)
		return 1;
	print_hello(&hi);
	return 0;
}

static int write_blocks_to_fd(da_ctx *c, uint8_t part, uint32_t lba,
			      uint32_t count, FILE *out)
{
	uint32_t bs = c->block_size ? c->block_size : 512;
	uint32_t cb = (c->max_chunk ? c->max_chunk : 8192) / bs;
	uint8_t *buf = malloc((size_t)cb * bs);
	uint32_t done = 0;

	if (!buf) return 1;
	while (done < count) {
		uint32_t n = count - done;
		if (n > cb) n = cb;
		if (da_read(c, part, lba + done, n, buf) != DA_OK) {
			fprintf(stderr, "read failed at lba %u\n", lba + done);
			free(buf); return 1;
		}
		if (fwrite(buf, bs, n, out) != n) { free(buf); return 1; }
		done += n;
	}
	free(buf);
	return 0;
}

static int cmd_read(da_ctx *c, int argc, char **argv)
{
	uint8_t part; uint32_t lba, count; const char *ofile = NULL;
	int i;
	if (argc < 3) { fprintf(stderr, "read: <part> <lba> <count> [-o file]\n"); return 2; }
	if (parse_part(argv[0], &part) || parse_u32(argv[1], &lba) || parse_u32(argv[2], &count)) {
		fprintf(stderr, "read: bad args\n"); return 2;
	}
	for (i = 3; i < argc; i++)
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) ofile = argv[++i];

	FILE *out = ofile ? fopen(ofile, "wb") : stdout;
	if (!out) { fprintf(stderr, "read: cannot open %s\n", ofile); return 1; }
	int rc = write_blocks_to_fd(c, part, lba, count, out);
	if (out != stdout) fclose(out);
	return rc;
}

static int cmd_write(da_ctx *c, int argc, char **argv)
{
	uint8_t part; uint32_t lba;
	if (argc < 3) { fprintf(stderr, "write: <part> <lba> <file>\n"); return 2; }
	if (parse_part(argv[0], &part) || parse_u32(argv[1], &lba)) {
		fprintf(stderr, "write: bad args\n"); return 2;
	}

	FILE *f = fopen(argv[2], "rb");
	if (!f) { fprintf(stderr, "write: %s: %s\n", argv[2], strerror(errno)); return 1; }

	/* Streams, and auto-expands an Android sparse image. No partition-size
	 * bound here (raw target at an explicit lba). */
	int rc = flash_image(c, f, part, lba, 0, part_names[part]);
	fclose(f);
	if (rc != DA_OK) { fprintf(stderr, "write: failed (%d)\n", rc); return 1; }
	printf("write: ok\n");
	return 0;
}

static int cmd_erase(da_ctx *c, int argc, char **argv)
{
	uint8_t part; uint32_t lba, count;
	if (argc < 3) { fprintf(stderr, "erase: <part> <lba> <count>\n"); return 2; }
	if (parse_part(argv[0], &part) || parse_u32(argv[1], &lba) || parse_u32(argv[2], &count))
		return 2;
	if (da_erase(c, part, lba, count) != DA_OK) { fprintf(stderr, "erase: failed\n"); return 1; }
	printf("erase: ok\n");
	return 0;
}

static int cmd_gpt(da_ctx *c)
{
	gpt_t g;
	if (gpt_load(c, &g) != DA_OK) return 1;
	gpt_print(&g);
	return 0;
}

static int cmd_dump(da_ctx *c, int argc, char **argv)
{
	gpt_t g; uint64_t first, count; const char *ofile = NULL;
	int i;
	if (argc < 1) { fprintf(stderr, "dump: <name> -o <file>\n"); return 2; }
	for (i = 1; i < argc; i++)
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) ofile = argv[++i];
	if (!ofile) { fprintf(stderr, "dump: need -o <file>\n"); return 2; }

	if (gpt_load(c, &g) != DA_OK) return 1;
	if (gpt_find(&g, argv[0], &first, &count) != 0) {
		fprintf(stderr, "dump: no partition named '%s'\n", argv[0]); return 1;
	}
	FILE *out = fopen(ofile, "wb");
	if (!out) { fprintf(stderr, "dump: cannot open %s\n", ofile); return 1; }
	printf("dump: %s lba %llu count %llu -> %s\n", argv[0],
	       (unsigned long long)first, (unsigned long long)count, ofile);
	int rc = write_blocks_to_fd(c, 0, (uint32_t)first, (uint32_t)count, out);
	fclose(out);
	return rc;
}

static int cmd_flash(da_ctx *c, int argc, char **argv)
{
	gpt_t g; uint64_t first, count;
	if (argc < 2) { fprintf(stderr, "flash: <name> <file>\n"); return 2; }
	if (gpt_load(c, &g) != DA_OK) return 1;
	if (gpt_find(&g, argv[0], &first, &count) != 0) {
		fprintf(stderr, "flash: no partition named '%s'\n", argv[0]); return 1;
	}

	FILE *f = fopen(argv[1], "rb");
	if (!f) { fprintf(stderr, "flash: %s: %s\n", argv[1], strerror(errno)); return 1; }

	/* Streams to the partition and auto-expands an Android sparse image;
	 * `count` bounds the write to the partition size. */
	int rc = flash_image(c, f, 0, first, count, argv[0]);
	fclose(f);
	if (rc != DA_OK) { fprintf(stderr, "flash: failed (%d)\n", rc); return 1; }
	printf("flash: ok\n");
	return 0;
}

static int cmd_pull_log(da_ctx *c, int argc, char **argv)
{
	uint8_t buf[8192]; uint32_t n = 0; const char *ofile = NULL;
	int i;
	for (i = 0; i < argc; i++)
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) ofile = argv[++i];
	if (da_dump_log(c, buf, sizeof(buf), &n) != DA_OK) { fprintf(stderr, "pull-log: failed\n"); return 1; }
	if (ofile) {
		FILE *o = fopen(ofile, "wb");
		if (!o) return 1;
		fwrite(buf, 1, n, o); fclose(o);
		printf("pull-log: %u bytes -> %s\n", n, ofile);
	} else {
		fwrite(buf, 1, n, stdout);
		if (n && buf[n - 1] != '\n') putchar('\n');
	}
	return 0;
}

static int cmd_read_reg(da_ctx *c, int argc, char **argv)
{
	uint32_t addr, val;
	if (argc < 1 || parse_u32(argv[0], &addr)) { fprintf(stderr, "read-reg: <addr>\n"); return 2; }
	if (da_read_reg(c, addr, &val) != DA_OK) return 1;
	printf("[0x%08x] = 0x%08x\n", addr, val);
	return 0;
}

static int cmd_write_reg(da_ctx *c, int argc, char **argv)
{
	uint32_t addr, val;
	if (argc < 2 || parse_u32(argv[0], &addr) || parse_u32(argv[1], &val)) {
		fprintf(stderr, "write-reg: <addr> <val>\n"); return 2;
	}
	if (da_write_reg(c, addr, val) != DA_OK) return 1;
	printf("[0x%08x] <- 0x%08x\n", addr, val);
	return 0;
}

static int cmd_reset(da_ctx *c, int argc, char **argv)
{
	uint32_t mode = DA_RESET_NORMAL;
	if (argc >= 1 && strcasecmp(argv[0], "loader") == 0)
		mode = DA_RESET_LOADER;
	da_reset(c, mode);   /* device halts/reboots; reply may not arrive */
	printf("reset: requested (%s)\n", mode == DA_RESET_LOADER ? "loader" : "normal");
	return 0;
}

/* Bring up a peripheral on the running DA. Peripherals are NOT initialized at
 * boot; each is probed only by this command, so a hang or fault is isolated to
 * the init that triggered it (the DA stays enumerated; use pull-log to see how
 * far a failing init got). Order matters: `plat` before `emmc`. */
static int cmd_init(da_ctx *c, int argc, char **argv)
{
	static const struct { const char *name; uint32_t which; } tbl[] = {
		{ "plat", DA_INIT_PLAT }, { "emmc", DA_INIT_EMMC },
	};
	const char *what = (argc >= 1) ? argv[0] : "all";
	int all = !strcmp(what, "all");
	size_t i;
	int any = 0;

	for (i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
		if (!all && strcmp(what, tbl[i].name))
			continue;
		any = 1;
		printf("init %-4s ... ", tbl[i].name);
		fflush(stdout);
		int rc = da_init(c, tbl[i].which);
		printf("%s\n", rc == DA_OK ? "ok" : "FAILED");
		if (rc != DA_OK)
			return 1;
	}
	if (!any) {
		fprintf(stderr, "init: unknown target '%s' (use: plat | emmc | all)\n", what);
		return 2;
	}
	return 0;
}

/* dispatch a stage-1 command given an already-connected context */
static int run_agent_cmd(da_ctx *c, const char *cmd, int argc, char **argv)
{
	if (!strcmp(cmd, "init"))       return cmd_init(c, argc, argv);
	if (!strcmp(cmd, "info"))       return cmd_info(c);
	if (!strcmp(cmd, "ping"))       return da_ping(c) == DA_OK ? (printf("pong\n"), 0) : 1;
	if (!strcmp(cmd, "gpt"))        return cmd_gpt(c);
	if (!strcmp(cmd, "read"))       return cmd_read(c, argc, argv);
	if (!strcmp(cmd, "write"))      return cmd_write(c, argc, argv);
	if (!strcmp(cmd, "erase"))      return cmd_erase(c, argc, argv);
	if (!strcmp(cmd, "dump"))       return cmd_dump(c, argc, argv);
	if (!strcmp(cmd, "flash"))      return cmd_flash(c, argc, argv);
	if (!strcmp(cmd, "pull-log"))   return cmd_pull_log(c, argc, argv);
	if (!strcmp(cmd, "read-reg"))   return cmd_read_reg(c, argc, argv);
	if (!strcmp(cmd, "write-reg"))  return cmd_write_reg(c, argc, argv);
	if (!strcmp(cmd, "reset"))      return cmd_reset(c, argc, argv);
	fprintf(stderr, "unknown command: %s\n", cmd);
	return 2;
}

int main(int argc, char **argv)
{
	unsigned wait_ms = 3000;
	int i = 1;

	while (i < argc && strncmp(argv[i], "--", 2) == 0) {
		if (!strcmp(argv[i], "--wait") && i + 1 < argc) {
			wait_ms = (unsigned)atoi(argv[++i]); i++;
		} else if (!strcmp(argv[i], "--soc") && i + 1 < argc) {
			if (set_soc(argv[i + 1]) != 0) {
				fprintf(stderr, "unknown --soc '%s'\n", argv[i + 1]);
				return 2;
			}
			i += 2;
		} else if (!strcmp(argv[i], "--help")) {
			usage(); return 0;
		} else break;
	}
	if (i >= argc) { usage(); return 2; }

	const char *cmd = argv[i++];
	int rest = argc - i;
	char **ra = argv + i;

	if (!strcmp(cmd, "help") || !strcmp(cmd, "-h")) { usage(); return 0; }

	if (!strcmp(cmd, "load"))
		return cmd_load(rest, ra, wait_ms);

	if (!strcmp(cmd, "stage"))
		return cmd_stage(rest, ra, wait_ms);

	if (!strcmp(cmd, "peek"))
		return cmd_peek(rest, ra, wait_ms);

	if (!strcmp(cmd, "autoload")) {
		/* load then run an agent command after `--` */
		int sep = -1, k;
		for (k = 0; k < rest; k++)
			if (!strcmp(ra[k], "--")) { sep = k; break; }
		int lrc = cmd_load(sep < 0 ? rest : sep, ra, wait_ms);
		if (lrc != 0 || sep < 0 || sep + 1 >= rest)
			return lrc;
		da_ctx c;
		if (agent_connect(&c, wait_ms, 1) != 0)
			return 1;
		int rc = run_agent_cmd(&c, ra[sep + 1], rest - sep - 2, ra + sep + 2);
		usb_close(c.dev);
		return rc;
	}

	/* stage-1 commands: connect to the running agent */
	da_ctx c;
	if (agent_connect(&c, wait_ms, 1) != 0)
		return 1;
	int rc = run_agent_cmd(&c, cmd, rest, ra);
	usb_close(c.dev);
	return rc;
}
