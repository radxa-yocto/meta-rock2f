// SPDX-License-Identifier: MIT
/*
 * simplink-test - LG Simplink diagnostic for Linux CEC adapters
 *
 * Claims a logical address on a Linux CEC adapter, follows the bus as the
 * exclusive passthrough follower and answers the LG Simplink vendor
 * handshake itself, logging every received and transmitted frame. The goal
 * is to find out whether a completed handshake makes an LG TV forward the
 * number keys (User Control Pressed 0x20-0x29).
 *
 * The Simplink replies follow the behaviour of libCEC's SLCommandHandler, in
 * two variants: libCEC 6.0.2 (the version in this image) and libCEC master as
 * of 2026-09 (--sl). This is an independent implementation: no libCEC code is
 * used. LG does not publish the protocol; every vendor reply here is
 * reverse-engineered behaviour and is logged as such.
 *
 * Stop Kodi first: it uses the same adapter.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <inttypes.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include <linux/cec.h>

#define VERSION "0.1"

/* LG Simplink vendor command sub-opcodes (first operand of <Vendor Command>) */
#define SL_INIT                 0x01
#define SL_ACK_INIT             0x02
#define SL_POWER_ON             0x03
#define SL_CONNECT_REQUEST      0x04
#define SL_SET_DEVICE_MODE      0x05
#define SL_REQUEST_RECONNECT    0x0b
#define SL_REQUEST_POWER_STATUS 0xa0

/* Operands libCEC sends in its replies */
#define SL_TYPE_HDDRECORDER     0x05 /* in <ACK init> */
#define SL_DEVICE_MODE_RECORDER 0x01 /* in <set device mode> */
#define SL_DECK_INFO_LG         0x20 /* non-standard deck info LG expects */

#define POWER_ON_DELAY_MS       2000 /* 6.0.2: pause between SL power on replies */
#define POWER_ON_SETTLE_MS      3000 /* master: activate source this long after SL power on */
#define TV_ROUTE_IGNORE_MS      30000 /* master: ignore TV routing for this long */
#define TV_ROUTE_SETTLE_MS      1000 /* master: re-assert the source after this long */
#define POWER_QUERY_WINDOW_MS   5000 /* libCEC "LG bugged out" detection window */
#define RECONF_FIRST_MS         3000
#define RECONF_MAX_MS           60000
#define RECONF_MAX_ATTEMPTS     8
#define TX_QUEUE_LEN            32
#define TX_GAP_DEFAULT_MS       0
#define TX_RETRIES              5   /* our retries after the kernel gave up */
#define TX_BUS_WAIT_MS          150 /* max wait for the bus after a failed frame */

struct options {
	const char *device;
	uint8_t prim_type;     /* CEC_OP_PRIM_DEVTYPE_* */
	uint8_t la_type;       /* CEC_LOG_ADDR_TYPE_* */
	uint8_t all_types;     /* CEC_OP_ALL_DEVTYPE_* */
	uint8_t cec_version;   /* CEC_OP_CEC_VERSION_* */
	uint32_t vendor_id;
	char osd_name[15];
	bool passthrough;
	bool simplink;
	bool sl_master;        /* libCEC master behaviour, else 6.0.2 */
	bool activate;
	bool keep;
	int tx_gap_ms;         /* pause after each completed transmit, 0 = none */
	bool tx_retry;         /* resend frames that failed while the bus was busy */
};

struct pending_tx {
	struct cec_msg msg;
	char why[64];
	int retries;
};

struct state {
	int fd;
	struct options opt;
	int64_t t0_ms;

	uint16_t pa;
	uint8_t la;
	bool configured;

	/* emulated device state */
	bool sl_initialised;
	uint8_t power;         /* CEC_OP_POWER_STATUS_* */
	bool active_source;
	bool menu_active;
	bool activated_once;

	/* timers, 0 = not armed */
	int64_t power_on_due_ms;
	int64_t activate_due_ms;
	int64_t ignore_tv_route_until_ms;
	int64_t power_query_until_ms;
	int64_t reconf_due_ms;
	int reconf_backoff_ms;
	int reconf_attempts;

	/* transmit pacing */
	struct pending_tx txq[TX_QUEUE_LEN];
	unsigned txq_len;
	bool tx_inflight;
	struct pending_tx tx_current;   /* the frame in flight */
	int64_t tx_ready_ms;
	int64_t tx_bus_wait_until_ms;   /* waiting for the bus after an error */

	/* counters */
	unsigned rx, tx_queued, tx_ok, tx_failed, tx_suppressed, tx_retried;
	unsigned keys[256];
	unsigned vendor_buttons;
};

static volatile sig_atomic_t stop_requested;

static void on_signal(int sig)
{
	(void)sig;
	stop_requested = 1;
}

static int64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static struct state *g_state;

static void logmsg(const char *tag, const char *fmt, ...)
{
	struct timespec ts;
	va_list ap;
	double t;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	t = (double)ts.tv_sec + ts.tv_nsec / 1e9 - (g_state ? g_state->t0_ms / 1000.0 : 0);
	printf("[%10.3f] %-5s ", t, tag);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
}

/* ---------------------------------------------------------------- decode */

static const char *opcode_name(uint8_t op)
{
	switch (op) {
	case 0x00: return "FEATURE_ABORT";
	case 0x04: return "IMAGE_VIEW_ON";
	case 0x0d: return "TEXT_VIEW_ON";
	case 0x1a: return "GIVE_DECK_STATUS";
	case 0x1b: return "DECK_STATUS";
	case 0x32: return "SET_MENU_LANGUAGE";
	case 0x36: return "STANDBY";
	case 0x44: return "USER_CONTROL_PRESSED";
	case 0x45: return "USER_CONTROL_RELEASED";
	case 0x46: return "GIVE_OSD_NAME";
	case 0x47: return "SET_OSD_NAME";
	case 0x70: return "SYSTEM_AUDIO_MODE_REQUEST";
	case 0x71: return "GIVE_AUDIO_STATUS";
	case 0x72: return "SET_SYSTEM_AUDIO_MODE";
	case 0x7a: return "REPORT_AUDIO_STATUS";
	case 0x7d: return "GIVE_SYSTEM_AUDIO_MODE_STATUS";
	case 0x7e: return "SYSTEM_AUDIO_MODE_STATUS";
	case 0x80: return "ROUTING_CHANGE";
	case 0x81: return "ROUTING_INFORMATION";
	case 0x82: return "ACTIVE_SOURCE";
	case 0x83: return "GIVE_PHYSICAL_ADDR";
	case 0x84: return "REPORT_PHYSICAL_ADDR";
	case 0x85: return "REQUEST_ACTIVE_SOURCE";
	case 0x86: return "SET_STREAM_PATH";
	case 0x87: return "DEVICE_VENDOR_ID";
	case 0x89: return "VENDOR_COMMAND";
	case 0x8a: return "VENDOR_REMOTE_BUTTON_DOWN";
	case 0x8b: return "VENDOR_REMOTE_BUTTON_UP";
	case 0x8c: return "GIVE_DEVICE_VENDOR_ID";
	case 0x8d: return "MENU_REQUEST";
	case 0x8e: return "MENU_STATUS";
	case 0x8f: return "GIVE_DEVICE_POWER_STATUS";
	case 0x90: return "REPORT_POWER_STATUS";
	case 0x91: return "GET_MENU_LANGUAGE";
	case 0x9d: return "INACTIVE_SOURCE";
	case 0x9e: return "CEC_VERSION";
	case 0x9f: return "GET_CEC_VERSION";
	case 0xa0: return "VENDOR_COMMAND_WITH_ID";
	case 0xa5: return "GIVE_FEATURES";
	case 0xa6: return "REPORT_FEATURES";
	case 0xff: return "ABORT";
	default:   return "?";
	}
}

static const char *ui_cmd_name(uint8_t k)
{
	static char buf[16];

	if (k >= 0x20 && k <= 0x29) {
		snprintf(buf, sizeof(buf), "NUMBER_%u", k - 0x20);
		return buf;
	}
	switch (k) {
	case 0x00: return "SELECT";
	case 0x01: return "UP";
	case 0x02: return "DOWN";
	case 0x03: return "LEFT";
	case 0x04: return "RIGHT";
	case 0x09: return "ROOT_MENU";
	case 0x0a: return "SETUP_MENU";
	case 0x0b: return "CONTENTS_MENU";
	case 0x0c: return "FAVORITE_MENU";
	case 0x0d: return "BACK";
	case 0x2a: return "DOT";
	case 0x2b: return "ENTER";
	case 0x2c: return "CLEAR";
	case 0x30: return "CHANNEL_UP";
	case 0x31: return "CHANNEL_DOWN";
	case 0x32: return "PREVIOUS_CHANNEL";
	case 0x35: return "DISPLAY_INFO";
	case 0x40: return "POWER";
	case 0x41: return "VOLUME_UP";
	case 0x42: return "VOLUME_DOWN";
	case 0x43: return "MUTE";
	case 0x44: return "PLAY";
	case 0x45: return "STOP";
	case 0x46: return "PAUSE";
	case 0x47: return "RECORD";
	case 0x48: return "REWIND";
	case 0x49: return "FAST_FORWARD";
	case 0x4b: return "FORWARD";
	case 0x4c: return "BACKWARD";
	case 0x53: return "EPG";
	case 0x6b: return "POWER_TOGGLE";
	case 0x6c: return "POWER_OFF";
	case 0x6d: return "POWER_ON";
	case 0x71: return "F1_BLUE";
	case 0x72: return "F2_RED";
	case 0x73: return "F3_GREEN";
	case 0x74: return "F4_YELLOW";
	default:   return "?";
	}
}

static const char *power_name(uint8_t p)
{
	switch (p) {
	case CEC_OP_POWER_STATUS_ON:      return "on";
	case CEC_OP_POWER_STATUS_STANDBY: return "standby";
	case CEC_OP_POWER_STATUS_TO_ON:   return "standby->on";
	case CEC_OP_POWER_STATUS_TO_STANDBY: return "on->standby";
	default: return "?";
	}
}

static const char *abort_reason(uint8_t r)
{
	switch (r) {
	case CEC_OP_ABORT_UNRECOGNIZED_OP: return "unrecognized opcode";
	case CEC_OP_ABORT_INCORRECT_MODE:  return "not in correct mode";
	case CEC_OP_ABORT_NO_SOURCE:       return "cannot provide source";
	case CEC_OP_ABORT_INVALID_OP:      return "invalid operand";
	case CEC_OP_ABORT_REFUSED:         return "refused";
	case CEC_OP_ABORT_UNDETERMINED:    return "unable to determine";
	default: return "?";
	}
}

static const char *sl_name(uint8_t c)
{
	switch (c) {
	case SL_INIT:                 return "SL init";
	case SL_ACK_INIT:             return "SL ack init";
	case SL_POWER_ON:             return "SL power on";
	case SL_CONNECT_REQUEST:      return "SL connect request";
	case SL_SET_DEVICE_MODE:      return "SL set device mode";
	case SL_REQUEST_RECONNECT:    return "SL request reconnect";
	case SL_REQUEST_POWER_STATUS: return "SL request power status";
	default: return "SL unknown";
	}
}

static void fmt_pa(char *buf, size_t sz, uint16_t pa)
{
	if (pa == CEC_PHYS_ADDR_INVALID)
		snprintf(buf, sz, "f.f.f.f");
	else
		snprintf(buf, sz, "%x.%x.%x.%x",
			 pa >> 12, (pa >> 8) & 0xf, (pa >> 4) & 0xf, pa & 0xf);
}

static void fmt_hex(char *buf, size_t sz, const uint8_t *b, unsigned len)
{
	size_t o = 0;

	buf[0] = 0;
	for (unsigned i = 0; i < len && o + 4 < sz; i++)
		o += snprintf(buf + o, sz - o, "%s%02x", i ? " " : "", b[i]);
}

/* One-line human readable description of a frame */
static void describe(char *buf, size_t sz, const struct cec_msg *m)
{
	const uint8_t *p = m->msg + 2;
	unsigned n = m->len >= 2 ? m->len - 2 : 0;
	char pa[16];
	uint8_t op;

	if (m->len < 2) {
		snprintf(buf, sz, "POLL");
		return;
	}
	op = m->msg[1];
	switch (op) {
	case 0x00:
		if (n >= 2)
			snprintf(buf, sz, "FEATURE_ABORT op=0x%02x (%s) reason=%s",
				 p[0], opcode_name(p[0]), abort_reason(p[1]));
		else
			snprintf(buf, sz, "FEATURE_ABORT (short, %u operands)", n);
		return;
	case 0x44:
		if (n >= 1)
			snprintf(buf, sz, "USER_CONTROL_PRESSED %s (0x%02x)",
				 ui_cmd_name(p[0]), p[0]);
		else
			snprintf(buf, sz, "USER_CONTROL_PRESSED (no operand)");
		return;
	case 0x89:
		if (n >= 1)
			snprintf(buf, sz, "VENDOR_COMMAND [%s]", sl_name(p[0]));
		else
			snprintf(buf, sz, "VENDOR_COMMAND (empty)");
		return;
	case 0x90:
		if (n >= 1) {
			snprintf(buf, sz, "REPORT_POWER_STATUS %s", power_name(p[0]));
			return;
		}
		break;
	case 0x82: case 0x86: case 0x84:
		if (n >= 2) {
			fmt_pa(pa, sizeof(pa), (uint16_t)(p[0] << 8 | p[1]));
			snprintf(buf, sz, "%s %s", opcode_name(op), pa);
			return;
		}
		break;
	case 0x80:
		if (n >= 4) {
			char pb[16];

			fmt_pa(pa, sizeof(pa), (uint16_t)(p[0] << 8 | p[1]));
			fmt_pa(pb, sizeof(pb), (uint16_t)(p[2] << 8 | p[3]));
			snprintf(buf, sz, "ROUTING_CHANGE %s -> %s", pa, pb);
			return;
		}
		break;
	case 0x87:
		if (n >= 3) {
			snprintf(buf, sz, "DEVICE_VENDOR_ID 0x%02x%02x%02x",
				 p[0], p[1], p[2]);
			return;
		}
		break;
	case 0x47:
		snprintf(buf, sz, "SET_OSD_NAME \"%.*s\"", (int)n, (const char *)p);
		return;
	default:
		break;
	}
	snprintf(buf, sz, "%s", opcode_name(op));
}

static void tx_status_str(char *buf, size_t sz, uint8_t s)
{
	static const struct { uint8_t bit; const char *name; } f[] = {
		{ CEC_TX_STATUS_OK, "OK" }, { CEC_TX_STATUS_ARB_LOST, "ARB_LOST" },
		{ CEC_TX_STATUS_NACK, "NACK" }, { CEC_TX_STATUS_LOW_DRIVE, "LOW_DRIVE" },
		{ CEC_TX_STATUS_ERROR, "ERROR" }, { CEC_TX_STATUS_MAX_RETRIES, "MAX_RETRIES" },
		{ CEC_TX_STATUS_ABORTED, "ABORTED" }, { CEC_TX_STATUS_TIMEOUT, "TIMEOUT" },
	};
	size_t o = 0;

	buf[0] = 0;
	for (size_t i = 0; i < sizeof(f) / sizeof(f[0]); i++)
		if (s & f[i].bit)
			o += snprintf(buf + o, sz - o, "%s%s", o ? "|" : "", f[i].name);
	if (!o)
		snprintf(buf, sz, "0x%02x", s);
}

/* -------------------------------------------------------------- transmit */

static void tx_submit(struct state *s, struct cec_msg *m, const char *why, int retries)
{
	struct cec_msg copy = *m;

	char hex[64], desc[128];

	fmt_hex(hex, sizeof(hex), m->msg, m->len);
	describe(desc, sizeof(desc), m);
	if (!s->configured || s->la == CEC_LOG_ADDR_INVALID) {
		s->tx_suppressed++;
		logmsg("TX--", "suppressed, no logical address: %s  %s (%s)", hex, desc, why);
		return;
	}
	if (ioctl(s->fd, CEC_TRANSMIT, m) < 0) {
		s->tx_failed++;
		logmsg("TX!!", "%s  %s (%s): CEC_TRANSMIT: %s", hex, desc, why, strerror(errno));
		return;
	}
	s->tx_queued++;
	s->tx_inflight = true;
	s->tx_current.msg = copy;
	snprintf(s->tx_current.why, sizeof(s->tx_current.why), "%s", why);
	s->tx_current.retries = retries;
	logmsg("TX", "%s  %s (%s) seq=%u", hex, desc, why, m->sequence);
}

/*
 * Frames are sent one at a time, each after the previous one completed (plus
 * --tx-gap). The RK3528 DW-HDMI CEC does not wait when another initiator
 * holds the bus: the frame fails with ERROR within ~1 ms and the kernel spends
 * all its attempts while the TV is still talking. A frame that failed that way
 * goes back to the head of the queue and is sent again once the TV's frame
 * has been received (the bus is free), or after TX_BUS_WAIT_MS.
 */
static void tx_pump(struct state *s)
{
	struct pending_tx p;
	int64_t now = now_ms();

	if (s->tx_inflight || !s->txq_len || now < s->tx_ready_ms)
		return;
	if (s->tx_bus_wait_until_ms) {
		if (now < s->tx_bus_wait_until_ms)
			return;
		logmsg("TX--", "no frame received within %d ms, retrying anyway",
		       TX_BUS_WAIT_MS);
		s->tx_bus_wait_until_ms = 0;
	}
	p = s->txq[0];
	memmove(s->txq, s->txq + 1, --s->txq_len * sizeof(s->txq[0]));
	/* the logical address may have changed while the frame waited */
	p.msg.msg[0] = (uint8_t)((s->la << 4) | (p.msg.msg[0] & 0xf));
	tx_submit(s, &p.msg, p.why, p.retries);
}

/* A received frame ended: the bus is free again */
static void tx_bus_free(struct state *s)
{
	if (s->tx_bus_wait_until_ms) {
		s->tx_bus_wait_until_ms = 0;
		s->tx_ready_ms = 0;
	}
}

static void tx_retry_after_bus(struct state *s)
{
	if (s->txq_len == TX_QUEUE_LEN)
		s->txq_len--; /* drop the newest to make room */
	memmove(s->txq + 1, s->txq, s->txq_len * sizeof(s->txq[0]));
	s->txq[0] = s->tx_current;
	s->txq[0].retries++;
	s->txq_len++;
	s->tx_retried++;
	s->tx_bus_wait_until_ms = now_ms() + TX_BUS_WAIT_MS;
	logmsg("TXRTY", "retry %d/%d when the bus is free: %s", s->txq[0].retries,
	       TX_RETRIES, s->txq[0].why);
}

static void tx_flush(struct state *s, const char *why)
{
	if (s->txq_len)
		logmsg("TX--", "%u queued frames dropped (%s)", s->txq_len, why);
	s->tx_suppressed += s->txq_len;
	s->txq_len = 0;
	s->tx_inflight = false;
	s->tx_bus_wait_until_ms = 0;
}

static void tx(struct state *s, uint8_t dest, const char *why,
	       const uint8_t *frame, unsigned n)
{
	struct cec_msg m;

	if (n < 1 || n > CEC_MAX_MSG_SIZE - 1)
		return;
	memset(&m, 0, sizeof(m));
	m.len = n + 1;
	m.msg[0] = (uint8_t)((s->la << 4) | (dest & 0xf));
	memcpy(m.msg + 1, frame, n);

	if (!s->configured) {
		tx_submit(s, &m, why, 0);
		return;
	}
	if (s->txq_len == TX_QUEUE_LEN) {
		s->tx_suppressed++;
		logmsg("TX--", "queue full, frame dropped (%s)", why);
		return;
	}
	s->txq[s->txq_len].msg = m;
	snprintf(s->txq[s->txq_len].why, sizeof(s->txq[0].why), "%s", why);
	s->txq[s->txq_len].retries = 0;
	s->txq_len++;
	tx_pump(s);
}

/* TX(s, dest, why, opcode, operands...) */
#define TX(s, dest, why, ...) \
	tx((s), (dest), (why), (const uint8_t[]){ __VA_ARGS__ }, \
	   sizeof((const uint8_t[]){ __VA_ARGS__ }))

static void tx_feature_abort(struct state *s, uint8_t dest, uint8_t op, uint8_t reason)
{
	TX(s, dest, "feature abort", CEC_MSG_FEATURE_ABORT, op, reason);
}

static void report_power(struct state *s, uint8_t dest, const char *why)
{
	TX(s, dest, why, CEC_MSG_REPORT_POWER_STATUS, s->power);
}

static void report_pa(struct state *s, const char *why)
{
	TX(s, CEC_LOG_ADDR_BROADCAST, why, CEC_MSG_REPORT_PHYSICAL_ADDR,
	   (uint8_t)(s->pa >> 8), (uint8_t)s->pa, s->opt.prim_type);
}

static void tx_active_source(struct state *s, const char *why)
{
	s->active_source = true;
	TX(s, CEC_LOG_ADDR_BROADCAST, why, CEC_MSG_ACTIVE_SOURCE,
	   (uint8_t)(s->pa >> 8), (uint8_t)s->pa);
}

static uint8_t deck_info(const struct state *s)
{
	/* libCEC reports a non-standard 0x20 to LG TVs */
	return s->opt.simplink ? SL_DECK_INFO_LG : CEC_OP_DECK_INFO_OTHER;
}

/* libCEC CSLCommandHandler::ActivateSource: Image View On, then Active Source */
static void activate_source(struct state *s, const char *why)
{
	TX(s, CEC_LOG_ADDR_TV, why, CEC_MSG_IMAGE_VIEW_ON);
	tx_active_source(s, why);
}

static void sl_ack_init(struct state *s, uint8_t dest, const char *why)
{
	TX(s, dest, why, CEC_MSG_VENDOR_COMMAND, SL_ACK_INIT, SL_TYPE_HDDRECORDER);
	if (!s->sl_initialised)
		logmsg("SL", "Simplink initialised");
	s->sl_initialised = true;
}

static void sl_reset(struct state *s, const char *why)
{
	if (s->sl_initialised)
		logmsg("SL", "Simplink state reset (%s)", why);
	s->sl_initialised = false;
	s->power = CEC_OP_POWER_STATUS_TO_ON;
	s->power_on_due_ms = 0;
	s->activate_due_ms = 0;
	s->ignore_tv_route_until_ms = 0;
	s->power_query_until_ms = 0;
}

/* master: the TV routes to itself while it powers on; ignore that for a while */
static void ignore_tv_routing(struct state *s)
{
	if (s->opt.simplink && s->opt.sl_master)
		s->ignore_tv_route_until_ms = now_ms() + TV_ROUTE_IGNORE_MS;
}

static void schedule_activate(struct state *s, int delay_ms, const char *why)
{
	s->activate_due_ms = now_ms() + delay_ms;
	logmsg("SL", "activate source in %d ms (%s)", delay_ms, why);
}

/* ------------------------------------------------------------ handlers */

static void handle_vendor_command(struct state *s, const struct cec_msg *m)
{
	uint8_t init = cec_msg_initiator(m), dest = cec_msg_destination(m);
	const uint8_t *p = m->msg + 2;
	unsigned n = m->len - 2;

	if (!s->opt.simplink) {
		if (dest != CEC_LOG_ADDR_BROADCAST)
			tx_feature_abort(s, init, CEC_MSG_VENDOR_COMMAND,
					 CEC_OP_ABORT_UNRECOGNIZED_OP);
		return;
	}
	if (n == 0) {
		logmsg("SL", "empty vendor command, ignored");
		return;
	}

	if (n == 1 && p[0] == SL_INIT) {
		if (dest == CEC_LOG_ADDR_BROADCAST)
			return; /* libCEC only answers when addressed */
		ignore_tv_routing(s);
		if (!s->active_source) {
			s->power = CEC_OP_POWER_STATUS_STANDBY;
			report_power(s, init, "SL init while not active source");
		}
		sl_ack_init(s, init, "SL init");
	} else if (n == 2 && p[0] == SL_POWER_ON) {
		if (init != CEC_LOG_ADDR_TV)
			return;
		ignore_tv_routing(s);
		s->sl_initialised = true;
		s->active_source = true;
		s->power = CEC_OP_POWER_STATUS_TO_ON;
		report_power(s, init, "SL power on");
		if (s->opt.sl_master) {
			/* answer 'on' from now on; claim the source once the TV switched */
			s->power = CEC_OP_POWER_STATUS_ON;
			report_pa(s, "SL power on");
			schedule_activate(s, POWER_ON_SETTLE_MS, "SL power on");
		} else {
			s->power_on_due_ms = now_ms() + POWER_ON_DELAY_MS;
			logmsg("SL", "power on: step 2 in %d ms", POWER_ON_DELAY_MS);
		}
	} else if (n == 2 && p[0] == SL_CONNECT_REQUEST) {
		if (!s->sl_initialised)
			logmsg("SL", "Simplink initialised (connect request)");
		s->sl_initialised = true;
		TX(s, init, "SL connect request", CEC_MSG_VENDOR_COMMAND,
		   SL_SET_DEVICE_MODE, SL_DEVICE_MODE_RECORDER);
		if (s->active_source) {
			TX(s, init, "SL connect request, active source",
			   CEC_MSG_DECK_STATUS, deck_info(s));
			report_power(s, init, "SL connect request, active source");
		}
	} else if (n == 1 && (p[0] == SL_REQUEST_RECONNECT ||
			      p[0] == SL_REQUEST_POWER_STATUS)) {
		if (dest == CEC_LOG_ADDR_BROADCAST)
			return;
		s->power = CEC_OP_POWER_STATUS_TO_ON;
		report_power(s, init, sl_name(p[0]));
		s->power = CEC_OP_POWER_STATUS_ON;
	} else {
		char hex[64];

		fmt_hex(hex, sizeof(hex), p, n);
		logmsg("SL", "UNVERIFIED: vendor command [%s] not handled by libCEC, "
		       "no reply sent (operands: %s)", hex, hex);
	}
}

static void handle_give_power(struct state *s, const struct cec_msg *m)
{
	uint8_t init = cec_msg_initiator(m);
	int64_t now = now_ms();

	if (!s->opt.simplink || init != CEC_LOG_ADDR_TV) {
		report_power(s, init, "power status request");
		return;
	}
	if (s->opt.sl_master) {
		/* the TV gets confused when a source it is not showing claims to be on */
		if (!s->active_source) {
			s->power = CEC_OP_POWER_STATUS_STANDBY;
			report_power(s, init, "SL power query, not active source");
			return;
		}
		if (s->power_query_until_ms && now < s->power_query_until_ms) {
			logmsg("SL", "TV asks again within %d ms: libCEC master reads this as "
			       "'TV gets no signal at our physical address' and stalls with "
			       "standby->on", POWER_QUERY_WINDOW_MS);
			s->power = CEC_OP_POWER_STATUS_TO_ON;
			report_power(s, init, "SL power query, stall");
		} else {
			s->power = CEC_OP_POWER_STATUS_ON;
			report_power(s, init, "SL power query");
		}
		s->power = CEC_OP_POWER_STATUS_ON;
		s->power_query_until_ms = now + POWER_QUERY_WINDOW_MS;
		return;
	}

	/* libCEC 6.0.2 CSLCommandHandler::HandleGiveDevicePowerStatus */
	if (s->power != CEC_OP_POWER_STATUS_ON) {
		report_power(s, init, "SL power query, not on yet");
		s->power = CEC_OP_POWER_STATUS_ON;
	} else if (s->power_query_until_ms && now < s->power_query_until_ms) {
		logmsg("SL", "second power query within %d ms: libCEC treats this as "
		       "LG stuck and re-reports standby->on", POWER_QUERY_WINDOW_MS);
		s->power = CEC_OP_POWER_STATUS_TO_ON;
		report_power(s, init, "SL power query, LG stuck workaround");
		s->power = CEC_OP_POWER_STATUS_ON;
		s->power_query_until_ms = now + POWER_QUERY_WINDOW_MS;
	} else {
		report_power(s, init, "SL power query");
		s->power_query_until_ms = now + POWER_QUERY_WINDOW_MS;
	}
}

static void handle_give_deck(struct state *s, const struct cec_msg *m)
{
	uint8_t init = cec_msg_initiator(m);

	if (m->len < 3) {
		tx_feature_abort(s, init, CEC_MSG_GIVE_DECK_STATUS, CEC_OP_ABORT_INVALID_OP);
		return;
	}
	if (s->opt.simplink && s->opt.sl_master && !s->active_source) {
		/* LG's deck code marks the source on screen: report stopped instead */
		if (m->msg[2] == CEC_OP_STATUS_REQ_ON || m->msg[2] == CEC_OP_STATUS_REQ_ONCE)
			TX(s, init, "deck status, not active source", CEC_MSG_DECK_STATUS,
			   CEC_OP_DECK_INFO_STOP);
		else if (m->msg[2] != CEC_OP_STATUS_REQ_OFF)
			tx_feature_abort(s, init, CEC_MSG_GIVE_DECK_STATUS, CEC_OP_ABORT_INVALID_OP);
		return;
	}
	switch (m->msg[2]) {
	case CEC_OP_STATUS_REQ_ON:
		TX(s, init, "deck status on", CEC_MSG_DECK_STATUS, deck_info(s));
		if (s->opt.simplink)
			activate_source(s, "SL deck status on");
		break;
	case CEC_OP_STATUS_REQ_ONCE:
		TX(s, init, "deck status once", CEC_MSG_DECK_STATUS, deck_info(s));
		break;
	case CEC_OP_STATUS_REQ_OFF:
		break;
	default:
		tx_feature_abort(s, init, CEC_MSG_GIVE_DECK_STATUS, CEC_OP_ABORT_INVALID_OP);
	}
}

static void handle_key(struct state *s, const struct cec_msg *m)
{
	uint8_t k;

	if (m->len < 3)
		return;
	k = m->msg[2];
	s->keys[k]++;
	if (k >= 0x20 && k <= 0x29)
		logmsg("KEY", "*** NUMBER %u RECEIVED ***", k - 0x20);
	else
		logmsg("KEY", "%s (0x%02x)", ui_cmd_name(k), k);
}

/* master: keep our source while the TV reroutes to itself after powering on */
static bool suppress_tv_routing(struct state *s, const struct cec_msg *m)
{
	if (!s->opt.simplink || !s->opt.sl_master ||
	    cec_msg_initiator(m) != CEC_LOG_ADDR_TV || !s->active_source ||
	    !s->ignore_tv_route_until_ms || now_ms() >= s->ignore_tv_route_until_ms)
		return false;
	logmsg("SL", "ignoring the TV's routing change, keeping our source");
	schedule_activate(s, TV_ROUTE_SETTLE_MS, "TV routed away while powering on");
	return true;
}

/* Opcodes that are reports or replies: never answer them with an abort */
static bool never_abort(uint8_t op)
{
	switch (op) {
	case 0x00: case 0x04: case 0x0d: case 0x1b: case 0x32: case 0x45:
	case 0x47: case 0x72: case 0x7a: case 0x7e: case 0x80: case 0x81:
	case 0x82: case 0x84: case 0x87: case 0x8a: case 0x8b: case 0x8e:
	case 0x90: case 0x9d: case 0x9e: case 0xa0: case 0xa6:
		return true;
	default:
		return false;
	}
}

static void handle_rx(struct state *s, const struct cec_msg *m)
{
	uint8_t init = cec_msg_initiator(m), dest = cec_msg_destination(m);
	bool bcast = dest == CEC_LOG_ADDR_BROADCAST;
	const uint8_t *p = m->msg + 2;
	unsigned n = m->len - 2;
	char hex[64], desc[160], pa[16];
	uint8_t op;

	s->rx++;
	tx_bus_free(s);
	fmt_hex(hex, sizeof(hex), m->msg, m->len);
	describe(desc, sizeof(desc), m);
	logmsg("RX", "%s  %x->%x %s", hex, init, dest, desc);
	if (m->len < 2)
		return;
	op = m->msg[1];

	switch (op) {
	/* Answered by the core unless passthrough is on */
	case CEC_MSG_GET_CEC_VERSION:
		if (!bcast && init != CEC_LOG_ADDR_UNREGISTERED)
			TX(s, init, "cec version", CEC_MSG_CEC_VERSION, s->opt.cec_version);
		break;
	case CEC_MSG_GIVE_PHYSICAL_ADDR:
		if (!bcast)
			report_pa(s, "physical address request");
		break;
	case CEC_MSG_GIVE_DEVICE_VENDOR_ID:
		if (bcast)
			break;
		if (s->opt.vendor_id == CEC_VENDOR_ID_NONE)
			tx_feature_abort(s, init, op, CEC_OP_ABORT_UNRECOGNIZED_OP);
		else
			TX(s, CEC_LOG_ADDR_BROADCAST, "vendor id request",
			   CEC_MSG_DEVICE_VENDOR_ID, (uint8_t)(s->opt.vendor_id >> 16),
			   (uint8_t)(s->opt.vendor_id >> 8), (uint8_t)s->opt.vendor_id);
		break;
	case CEC_MSG_GIVE_OSD_NAME: {
		uint8_t f[1 + 14];
		size_t len = strlen(s->opt.osd_name);

		if (bcast || init == CEC_LOG_ADDR_UNREGISTERED)
			break;
		f[0] = CEC_MSG_SET_OSD_NAME;
		memcpy(f + 1, s->opt.osd_name, len);
		tx(s, init, "osd name request", f, 1 + len);
		break;
	}
	case CEC_MSG_GIVE_FEATURES:
		if (bcast)
			break;
		if (s->opt.cec_version >= CEC_OP_CEC_VERSION_2_0)
			TX(s, CEC_LOG_ADDR_BROADCAST, "features request",
			   CEC_MSG_REPORT_FEATURES, s->opt.cec_version,
			   s->opt.all_types, 0x00, 0x00);
		else
			tx_feature_abort(s, init, op, CEC_OP_ABORT_UNRECOGNIZED_OP);
		break;
	case CEC_MSG_ABORT:
		if (!bcast && init != CEC_LOG_ADDR_UNREGISTERED)
			tx_feature_abort(s, init, op, CEC_OP_ABORT_REFUSED);
		break;

	/* Power, deck, menu */
	case CEC_MSG_GIVE_DEVICE_POWER_STATUS:
		if (!bcast && init != CEC_LOG_ADDR_UNREGISTERED)
			handle_give_power(s, m);
		break;
	case CEC_MSG_GIVE_DECK_STATUS:
		if (!bcast)
			handle_give_deck(s, m);
		break;
	case CEC_MSG_MENU_REQUEST:
		if (bcast)
			break;
		if (n < 1) {
			tx_feature_abort(s, init, op, CEC_OP_ABORT_INVALID_OP);
			break;
		}
		if (p[0] == CEC_OP_MENU_REQUEST_ACTIVATE)
			s->menu_active = true;
		else if (p[0] == CEC_OP_MENU_REQUEST_DEACTIVATE)
			s->menu_active = false;
		TX(s, init, "menu request", CEC_MSG_MENU_STATUS,
		   s->menu_active ? CEC_OP_MENU_STATE_ACTIVATED
				  : CEC_OP_MENU_STATE_DEACTIVATED);
		break;

	/* Routing */
	case CEC_MSG_REQUEST_ACTIVE_SOURCE:
		if (s->opt.simplink && !s->sl_initialised)
			sl_ack_init(s, CEC_LOG_ADDR_TV, "SL: request active source before init");
		if (s->active_source)
			tx_active_source(s, "request active source");
		break;
	case CEC_MSG_SET_STREAM_PATH:
		if (n < 2 || suppress_tv_routing(s, m))
			break;
		if ((uint16_t)(p[0] << 8 | p[1]) == s->pa) {
			if (s->active_source)
				tx_active_source(s, "stream path is ours");
			else
				activate_source(s, "stream path is ours");
		} else if (s->active_source) {
			s->active_source = false;
			logmsg("STATE", "no longer active source (stream path elsewhere)");
		}
		break;
	case CEC_MSG_ACTIVE_SOURCE:
		if (suppress_tv_routing(s, m))
			break;
		if (n >= 2 && (uint16_t)(p[0] << 8 | p[1]) != s->pa && s->active_source) {
			s->active_source = false;
			fmt_pa(pa, sizeof(pa), (uint16_t)(p[0] << 8 | p[1]));
			logmsg("STATE", "no longer active source (%s is)", pa);
		}
		break;
	case CEC_MSG_STANDBY:
		s->active_source = false;
		sl_reset(s, "standby");
		break;

	/* Keys */
	case CEC_MSG_USER_CONTROL_PRESSED:
		handle_key(s, m);
		break;
	case CEC_MSG_USER_CONTROL_RELEASED:
		break;
	case CEC_MSG_VENDOR_REMOTE_BUTTON_DOWN:
		s->vendor_buttons++;
		fmt_hex(hex, sizeof(hex), p, n);
		logmsg("KEY", "VENDOR REMOTE BUTTON: %s (may carry LG proprietary keys)", hex);
		break;

	/* LG Simplink */
	case CEC_MSG_VENDOR_COMMAND:
		handle_vendor_command(s, m);
		break;
	case CEC_MSG_FEATURE_ABORT:
		/* libCEC: an abort without operands from the TV restarts the handshake */
		if (s->opt.simplink && n == 0 && init == CEC_LOG_ADDR_TV &&
		    s->power == CEC_OP_POWER_STATUS_ON && !s->sl_initialised &&
		    s->active_source)
			sl_ack_init(s, init, "SL: empty feature abort from TV");
		break;

	default:
		if (!bcast && init != CEC_LOG_ADDR_UNREGISTERED && !never_abort(op))
			tx_feature_abort(s, init, op, CEC_OP_ABORT_UNRECOGNIZED_OP);
		break;
	}
}

static void handle_tx_done(struct state *s, const struct cec_msg *m)
{
	char hex[64], desc[128], st[64];

	fmt_hex(hex, sizeof(hex), m->msg, m->len);
	describe(desc, sizeof(desc), m);
	tx_status_str(st, sizeof(st), m->tx_status);
	s->tx_inflight = false;
	s->tx_ready_ms = now_ms() + s->opt.tx_gap_ms;
	if (m->tx_status & CEC_TX_STATUS_OK) {
		s->tx_ok++;
		logmsg("TXOK", "seq=%u %s  %s", m->sequence, hex, desc);
	} else {
		s->tx_failed++;
		logmsg("TXERR", "seq=%u %s  %s  status=%s arb_lost=%u nack=%u low_drive=%u error=%u",
		       m->sequence, hex, desc, st, m->tx_arb_lost_cnt, m->tx_nack_cnt,
		       m->tx_low_drive_cnt, m->tx_error_cnt);
		if ((m->tx_status & (CEC_TX_STATUS_ERROR | CEC_TX_STATUS_ARB_LOST)) &&
		    s->opt.tx_retry && s->tx_current.retries < TX_RETRIES)
			tx_retry_after_bus(s);
	}
}

/* ------------------------------------------------------- configuration */

static int configure(struct state *s, const char *why)
{
	struct cec_log_addrs la;

	logmsg("CONF", "(re)configuring logical address (%s)", why);
	memset(&la, 0, sizeof(la));
	if (ioctl(s->fd, CEC_ADAP_S_LOG_ADDRS, &la) < 0)
		logmsg("CONF", "clear logical addresses: %s", strerror(errno));

	memset(&la, 0, sizeof(la));
	la.cec_version = s->opt.cec_version;
	la.num_log_addrs = 1;
	la.vendor_id = s->opt.vendor_id;
	la.flags = CEC_LOG_ADDRS_FL_ALLOW_RC_PASSTHRU;
	snprintf(la.osd_name, sizeof(la.osd_name), "%s", s->opt.osd_name);
	la.primary_device_type[0] = s->opt.prim_type;
	la.log_addr_type[0] = s->opt.la_type;
	la.all_device_types[0] = s->opt.all_types;
	if (ioctl(s->fd, CEC_ADAP_S_LOG_ADDRS, &la) < 0) {
		logmsg("CONF", "CEC_ADAP_S_LOG_ADDRS: %s", strerror(errno));
		return -1;
	}
	return 0;
}

static void schedule_reconfigure(struct state *s)
{
	if (s->reconf_attempts >= RECONF_MAX_ATTEMPTS) {
		logmsg("CONF", "giving up after %d reconfiguration attempts; "
		       "restart the program to try again", s->reconf_attempts);
		s->reconf_due_ms = 0;
		return;
	}
	if (!s->reconf_backoff_ms)
		s->reconf_backoff_ms = RECONF_FIRST_MS;
	s->reconf_due_ms = now_ms() + s->reconf_backoff_ms;
	logmsg("CONF", "no logical address with a valid physical address: "
	       "retry in %d ms if the core does not recover", s->reconf_backoff_ms);
}

static void handle_state_change(struct state *s, const struct cec_event *ev)
{
	uint16_t pa = ev->state_change.phys_addr;
	uint16_t mask = ev->state_change.log_addr_mask;
	char pas[16];

	fmt_pa(pas, sizeof(pas), pa);
	logmsg("EVENT", "state change: PA %s, LA mask 0x%04x%s", pas, mask,
	       (ev->flags & CEC_EVENT_FL_INITIAL_STATE) ? " (initial state)" : "");
	s->pa = pa;

	if (mask) {
		struct cec_log_addrs la;

		memset(&la, 0, sizeof(la));
		if (ioctl(s->fd, CEC_ADAP_G_LOG_ADDRS, &la) == 0 && la.num_log_addrs)
			s->la = la.log_addr[0];
		else
			s->la = (uint8_t)__builtin_ctz(mask);
		if (!s->configured) {
			logmsg("STATE", "logical address %u acquired", s->la);
			ignore_tv_routing(s);
		}
		s->configured = true;
		s->reconf_due_ms = 0;
		s->reconf_backoff_ms = 0;
		s->reconf_attempts = 0;
		if (s->opt.activate && !s->activated_once) {
			s->activated_once = true;
			s->power = CEC_OP_POWER_STATUS_ON;
			activate_source(s, "--activate");
		}
		return;
	}

	if (ev->flags & CEC_EVENT_FL_INITIAL_STATE)
		return; /* not a loss: main() configures right after */
	if (s->configured)
		logmsg("STATE", "logical address %u lost", s->la);
	s->configured = false;
	s->la = CEC_LOG_ADDR_INVALID;
	tx_flush(s, "logical address lost");
	s->active_source = false;
	sl_reset(s, "logical address lost");
	if (pa == CEC_PHYS_ADDR_INVALID) {
		s->reconf_due_ms = 0; /* wait for hotplug */
		return;
	}
	schedule_reconfigure(s);
}

static void drain_events(struct state *s)
{
	struct cec_event ev;

	for (;;) {
		memset(&ev, 0, sizeof(ev));
		if (ioctl(s->fd, CEC_DQEVENT, &ev) < 0) {
			if (errno != EAGAIN && errno != EINTR)
				logmsg("ERROR", "CEC_DQEVENT: %s", strerror(errno));
			return;
		}
		if (ev.flags & CEC_EVENT_FL_DROPPED_EVENTS)
			logmsg("EVENT", "WARNING: earlier events were dropped");
		switch (ev.event) {
		case CEC_EVENT_STATE_CHANGE:
			handle_state_change(s, &ev);
			break;
		case CEC_EVENT_LOST_MSGS:
			logmsg("EVENT", "WARNING: %u received messages lost",
			       ev.lost_msgs.lost_msgs);
			break;
		default:
			logmsg("EVENT", "event %u", ev.event);
			break;
		}
	}
}

static void drain_messages(struct state *s)
{
	struct cec_msg m;

	for (;;) {
		memset(&m, 0, sizeof(m));
		if (ioctl(s->fd, CEC_RECEIVE, &m) < 0) {
			if (errno != EAGAIN && errno != EINTR)
				logmsg("ERROR", "CEC_RECEIVE: %s", strerror(errno));
			return;
		}
		if (m.tx_status)
			handle_tx_done(s, &m);
		else
			handle_rx(s, &m);
	}
}

static void run_timers(struct state *s)
{
	int64_t now = now_ms();

	tx_pump(s);

	if (s->power_on_due_ms && now >= s->power_on_due_ms) {
		s->power_on_due_ms = 0;
		s->power = CEC_OP_POWER_STATUS_ON;
		report_power(s, CEC_LOG_ADDR_TV, "SL power on, step 2");
		report_pa(s, "SL power on, step 2");
		activate_source(s, "SL power on, step 2");
	}
	if (s->activate_due_ms && now >= s->activate_due_ms) {
		s->activate_due_ms = 0;
		activate_source(s, "scheduled");
	}
	tx_pump(s);
	if (s->reconf_due_ms && now >= s->reconf_due_ms) {
		s->reconf_due_ms = 0;
		if (s->configured || s->pa == CEC_PHYS_ADDR_INVALID)
			return;
		s->reconf_attempts++;
		s->reconf_backoff_ms = s->reconf_backoff_ms * 2 > RECONF_MAX_MS
				       ? RECONF_MAX_MS : s->reconf_backoff_ms * 2;
		if (configure(s, "core did not recover the logical address") < 0)
			schedule_reconfigure(s);
	}
}

static int next_timeout(const struct state *s)
{
	int64_t now = now_ms(), next = 0;
	const int64_t due[] = { s->power_on_due_ms, s->activate_due_ms, s->reconf_due_ms };

	for (size_t i = 0; i < sizeof(due) / sizeof(due[0]); i++)
		if (due[i] && (!next || due[i] < next))
			next = due[i];
	if (s->txq_len && !s->tx_inflight) {
		int64_t t = s->tx_bus_wait_until_ms ? s->tx_bus_wait_until_ms
						    : (s->tx_ready_ms ? s->tx_ready_ms : now);
		if (!next || t < next)
			next = t;
	}
	if (!next)
		return -1;
	return next <= now ? 0 : (int)(next - now);
}

/* ---------------------------------------------------------------- main */

static void print_summary(const struct state *s)
{
	unsigned digits = 0;

	printf("\n==== simplink-test summary ====\n");
	printf("frames received: %u\n", s->rx);
	printf("frames transmitted: %u queued, %u ok, %u failed, %u retried, "
	       "%u suppressed (no LA)\n",
	       s->tx_queued, s->tx_ok, s->tx_failed, s->tx_retried, s->tx_suppressed);
	printf("Simplink initialised at exit: %s\n", s->sl_initialised ? "yes" : "no");
	printf("keys received:");
	for (unsigned k = 0; k < 256; k++)
		if (s->keys[k]) {
			printf(" %s x%u", ui_cmd_name((uint8_t)k), s->keys[k]);
			if (k >= 0x20 && k <= 0x29)
				digits += s->keys[k];
		}
	printf("%s\n", digits || s->keys[0] || s->rx ? "" : " none");
	printf("number keys (0-9): %s\n", digits ? "RECEIVED" : "not received");
	printf("vendor remote buttons: %u\n", s->vendor_buttons);
}

static void usage(const char *prog)
{
	printf("Usage: %s [options]\n"
	       "LG Simplink (HDMI-CEC) diagnostic. Stop Kodi first. Ctrl+C to quit.\n\n"
	       "  -d, --device PATH        CEC device (default /dev/cec0)\n"
	       "  -t, --type TYPE          record | playback | tuner (default record)\n"
	       "  -c, --cec-version VER    1.3a | 1.4 | 2.0 (default 1.4)\n"
	       "  -V, --vendor-id ID       vendor id, hex, or 'none' (default 0x00e091, LG)\n"
	       "  -n, --osd-name NAME      OSD name, max 14 chars (default Kodi)\n"
	       "      --no-passthrough     exclusive follower without passthrough:\n"
	       "                           the kernel answers version, PA, vendor id, OSD name\n"
	       "      --no-simplink        do not answer the LG handshake (abort vendor\n"
	       "                           commands, standard deck/power replies), for A/B\n"
	       "      --sl VARIANT         Simplink behaviour: master (libCEC master, 2026-09,\n"
	       "                           default) or 6.0.2 (libCEC in this image)\n"
	       "  -a, --activate           become active source once a logical address is held\n"
	       "  -k, --keep               keep the logical address configured at exit\n"
	       "  -g, --tx-gap MS          extra pause after each completed frame (default 0)\n"
	       "      --no-tx-retry        do not resend frames that failed with ERROR while\n"
	       "                           the TV held the bus\n"
	       "  -h, --help               this help\n", prog);
}

static int parse_options(int argc, char **argv, struct options *o)
{
	static const struct option lo[] = {
		{ "device", required_argument, NULL, 'd' },
		{ "type", required_argument, NULL, 't' },
		{ "cec-version", required_argument, NULL, 'c' },
		{ "vendor-id", required_argument, NULL, 'V' },
		{ "osd-name", required_argument, NULL, 'n' },
		{ "no-passthrough", no_argument, NULL, 'P' },
		{ "no-simplink", no_argument, NULL, 'S' },
		{ "sl", required_argument, NULL, 'L' },
		{ "activate", no_argument, NULL, 'a' },
		{ "keep", no_argument, NULL, 'k' },
		{ "tx-gap", required_argument, NULL, 'g' },
		{ "no-tx-retry", no_argument, NULL, 'R' },
		{ "help", no_argument, NULL, 'h' },
		{ NULL, 0, NULL, 0 },
	};
	int c;

	o->device = "/dev/cec0";
	o->prim_type = CEC_OP_PRIM_DEVTYPE_RECORD;
	o->la_type = CEC_LOG_ADDR_TYPE_RECORD;
	o->all_types = CEC_OP_ALL_DEVTYPE_RECORD;
	o->cec_version = CEC_OP_CEC_VERSION_1_4;
	o->vendor_id = 0x00e091;
	snprintf(o->osd_name, sizeof(o->osd_name), "Kodi");
	o->passthrough = true;
	o->simplink = true;
	o->sl_master = true;
	o->tx_gap_ms = TX_GAP_DEFAULT_MS;
	o->tx_retry = true;

	while ((c = getopt_long(argc, argv, "d:t:c:V:n:akg:h", lo, NULL)) != -1) {
		switch (c) {
		case 'd':
			o->device = optarg;
			break;
		case 't':
			if (!strcmp(optarg, "record")) {
				o->prim_type = CEC_OP_PRIM_DEVTYPE_RECORD;
				o->la_type = CEC_LOG_ADDR_TYPE_RECORD;
				o->all_types = CEC_OP_ALL_DEVTYPE_RECORD;
			} else if (!strcmp(optarg, "playback")) {
				o->prim_type = CEC_OP_PRIM_DEVTYPE_PLAYBACK;
				o->la_type = CEC_LOG_ADDR_TYPE_PLAYBACK;
				o->all_types = CEC_OP_ALL_DEVTYPE_PLAYBACK;
			} else if (!strcmp(optarg, "tuner")) {
				o->prim_type = CEC_OP_PRIM_DEVTYPE_TUNER;
				o->la_type = CEC_LOG_ADDR_TYPE_TUNER;
				o->all_types = CEC_OP_ALL_DEVTYPE_TUNER;
			} else {
				fprintf(stderr, "unknown type '%s'\n", optarg);
				return -1;
			}
			break;
		case 'c':
			if (!strcmp(optarg, "1.3a"))
				o->cec_version = CEC_OP_CEC_VERSION_1_3A;
			else if (!strcmp(optarg, "1.4"))
				o->cec_version = CEC_OP_CEC_VERSION_1_4;
			else if (!strcmp(optarg, "2.0"))
				o->cec_version = CEC_OP_CEC_VERSION_2_0;
			else {
				fprintf(stderr, "unknown CEC version '%s'\n", optarg);
				return -1;
			}
			break;
		case 'V':
			if (!strcmp(optarg, "none")) {
				o->vendor_id = CEC_VENDOR_ID_NONE;
			} else {
				char *end;
				unsigned long v = strtoul(optarg, &end, 16);

				if (*end || v > 0xffffff) {
					fprintf(stderr, "invalid vendor id '%s'\n", optarg);
					return -1;
				}
				o->vendor_id = (uint32_t)v;
			}
			break;
		case 'n':
			if (strlen(optarg) > 14) {
				fprintf(stderr, "OSD name longer than 14 characters\n");
				return -1;
			}
			snprintf(o->osd_name, sizeof(o->osd_name), "%s", optarg);
			break;
		case 'P':
			o->passthrough = false;
			break;
		case 'S':
			o->simplink = false;
			break;
		case 'L':
			if (!strcmp(optarg, "master"))
				o->sl_master = true;
			else if (!strcmp(optarg, "6.0.2"))
				o->sl_master = false;
			else {
				fprintf(stderr, "unknown Simplink variant '%s'\n", optarg);
				return -1;
			}
			break;
		case 'a':
			o->activate = true;
			break;
		case 'k':
			o->keep = true;
			break;
		case 'R':
			o->tx_retry = false;
			break;
		case 'g': {
			char *end;
			long v = strtol(optarg, &end, 10);

			if (*end || v < 0 || v > 2000) {
				fprintf(stderr, "invalid --tx-gap '%s' (0-2000 ms)\n", optarg);
				return -1;
			}
			o->tx_gap_ms = (int)v;
			break;
		}
		case 'h':
			usage(argv[0]);
			exit(0);
		default:
			usage(argv[0]);
			return -1;
		}
	}
	if (optind < argc) {
		fprintf(stderr, "unexpected argument '%s'\n", argv[optind]);
		return -1;
	}
	return 0;
}

int main(int argc, char **argv)
{
	static struct state st;
	struct state *s = &st;
	struct sigaction sa;
	struct cec_caps caps;
	uint32_t mode;
	char pas[16];

	setvbuf(stdout, NULL, _IOLBF, 0);
	memset(s, 0, sizeof(*s));
	if (parse_options(argc, argv, &s->opt) < 0)
		return 2;
	g_state = s;
	s->t0_ms = now_ms();
	s->la = CEC_LOG_ADDR_INVALID;
	s->pa = CEC_PHYS_ADDR_INVALID;
	s->power = CEC_OP_POWER_STATUS_ON;
	s->menu_active = true;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal; /* no SA_RESTART: poll() returns EINTR */
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);

	s->fd = open(s->opt.device, O_RDWR | O_NONBLOCK);
	if (s->fd < 0) {
		fprintf(stderr, "%s: %s\n", s->opt.device, strerror(errno));
		return 1;
	}

	memset(&caps, 0, sizeof(caps));
	if (ioctl(s->fd, CEC_ADAP_G_CAPS, &caps) < 0) {
		fprintf(stderr, "CEC_ADAP_G_CAPS: %s\n", strerror(errno));
		return 1;
	}
	logmsg("INFO", "simplink-test %s on %s: driver %s, adapter %s, %u LAs, caps 0x%08x",
	       VERSION, s->opt.device, caps.driver, caps.name,
	       caps.available_log_addrs, caps.capabilities);
	logmsg("INFO", "config: prim type %u, CEC version %s, vendor id 0x%06x, OSD \"%s\", "
	       "%s, Simplink replies %s%s%s",
	       s->opt.prim_type,
	       s->opt.cec_version == CEC_OP_CEC_VERSION_2_0 ? "2.0" :
	       s->opt.cec_version == CEC_OP_CEC_VERSION_1_4 ? "1.4" : "1.3a",
	       s->opt.vendor_id, s->opt.osd_name,
	       s->opt.passthrough ? "passthrough" : "no passthrough",
	       s->opt.simplink ? "on" : "off",
	       s->opt.simplink ? (s->opt.sl_master ? " (libCEC master)" : " (libCEC 6.0.2)") : "",
	       s->opt.activate ? ", activate" : "");
	logmsg("INFO", "transmit: one frame at a time, +%d ms after each; retry after the "
	       "bus is free: %s (up to %d)", s->opt.tx_gap_ms,
	       s->opt.tx_retry ? "on" : "off", TX_RETRIES);

	if (s->opt.passthrough && !(caps.capabilities & CEC_CAP_PASSTHROUGH)) {
		fprintf(stderr, "adapter does not support passthrough; use --no-passthrough\n");
		return 1;
	}
	mode = CEC_MODE_INITIATOR |
	       (s->opt.passthrough ? CEC_MODE_EXCL_FOLLOWER_PASSTHRU : CEC_MODE_EXCL_FOLLOWER);
	if (ioctl(s->fd, CEC_S_MODE, &mode) < 0) {
		fprintf(stderr, "CEC_S_MODE: %s%s\n", strerror(errno),
			errno == EBUSY ? " (another program is the follower: stop Kodi, "
					 "check with: fuser -v /dev/cec0)" : "");
		return 1;
	}
	logmsg("INFO", "follower mode set (%s)",
	       s->opt.passthrough ? "exclusive, passthrough" : "exclusive");

	if (ioctl(s->fd, CEC_ADAP_G_PHYS_ADDR, &s->pa) < 0)
		logmsg("ERROR", "CEC_ADAP_G_PHYS_ADDR: %s", strerror(errno));
	fmt_pa(pas, sizeof(pas), s->pa);
	logmsg("INFO", "physical address %s", pas);

	drain_events(s); /* initial state */
	if (configure(s, "startup") < 0)
		schedule_reconfigure(s);

	while (!stop_requested) {
		struct pollfd pfd = { .fd = s->fd, .events = POLLIN | POLLPRI };
		int r = poll(&pfd, 1, next_timeout(s));

		if (r < 0) {
			if (errno == EINTR)
				continue;
			logmsg("ERROR", "poll: %s", strerror(errno));
			break;
		}
		if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			logmsg("ERROR", "device error or removed (revents 0x%x)", pfd.revents);
			break;
		}
		if (pfd.revents & POLLPRI)
			drain_events(s);
		if (pfd.revents & POLLIN)
			drain_messages(s);
		run_timers(s);
	}

	if (!s->opt.keep) {
		struct cec_log_addrs la;

		memset(&la, 0, sizeof(la));
		if (ioctl(s->fd, CEC_ADAP_S_LOG_ADDRS, &la) < 0)
			logmsg("INFO", "clear logical addresses: %s", strerror(errno));
		else
			logmsg("INFO", "logical addresses cleared");
	}
	close(s->fd);
	print_summary(s);
	return 0;
}
