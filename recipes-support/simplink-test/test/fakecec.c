// SPDX-License-Identifier: MIT
// Host test shim: fake /dev/cec0 for simplink-test (LD_PRELOAD). Replays a
// scripted LG TV conversation and prints every frame the program transmits.
// Set FAKE_LOSS=1 to also simulate a lost logical address, FAKE_B2B_BUG=1 to
// make back-to-back transmits fail, FAKE_TIMED=1 to replay a real LG log with
// its timing, where a transmit fails while the TV holds the bus.
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/cec.h>

static int fake_fd = -1;
static struct cec_msg q[64];
static int qn;
static struct cec_event ev[16];
static int evn;
static unsigned seq;
static int configured, injected;
static struct timespec t0;
/* FAKE_B2B_BUG: a frame sent within 17 ms of our previous one, with nothing
 * received in between, fails like on the RK3528 DW-HDMI CEC */
static double last_tx_done = -1;
static int rx_since_tx = 1;

/* FAKE_TIMED: replay TV frames at their real times; a TV frame holds the bus
 * for its duration, and a transmit started while the bus is held fails with
 * ERROR within 1 ms, as on the RK3528 DW-HDMI CEC. */
struct timed { double t; const char *hex; int sent; };
static struct timed timed[] = {
	{ 0.492, "01 46" }, { 0.718, "01 8c" }, { 0.919, "01 8f" },
	{ 1.095, "01 89 0b" }, { 1.272, "01 89 01" }, { 1.424, "01 8f" },
	{ 1.494, "01 8f" }, { 1.678, "01 89 0b" }, { 1.854, "01 89 01" },
	{ 2.007, "01 8f" }, { 2.818, "0f 87 00 e0 91" }, { 3.500, "01 44 21" },
	{ 3.575, "01 45" },
};
#define NTIMED (sizeof(timed) / sizeof(timed[0]))
static struct cec_msg tx_pending;
static double tx_pending_due = -1;
static double bus_busy_until;

static double frame_s(unsigned len)
{
	return 0.0045 + len * 0.024;
}

static int bus_busy(double t)
{
	if (t < bus_busy_until)
		return 1;
	for (unsigned i = 0; i < NTIMED; i++) {
		unsigned len = (strlen(timed[i].hex) + 1) / 3;
		if (t >= timed[i].t - frame_s(len) && t < timed[i].t)
			return 1;
	}
	return 0;
}

static void qmsg(const char *hex);
static double el(void);

static void timed_tick(void)
{
	double t = el();

	for (unsigned i = 0; i < NTIMED; i++)
		if (!timed[i].sent && t >= timed[i].t) {
			timed[i].sent = 1;
			qmsg(timed[i].hex);
		}
	if (tx_pending_due >= 0 && t >= tx_pending_due) {
		tx_pending_due = -1;
		q[qn++] = tx_pending;
	}
}

static double el(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (t.tv_sec - t0.tv_sec) + (t.tv_nsec - t0.tv_nsec) / 1e9;
}

static void qmsg(const char *hex)
{
	struct cec_msg *m = &q[qn++];
	memset(m, 0, sizeof(*m));
	for (const char *p = hex; *p;) {
		while (*p == ' ')
			p++;
		if (!*p)
			break;
		m->msg[m->len++] = (unsigned char)strtoul(p, (char **)&p, 16);
	}
	m->rx_status = CEC_RX_STATUS_OK;
}

static void qevent(unsigned short pa, unsigned short mask, int initial)
{
	struct cec_event *e = &ev[evn++];
	memset(e, 0, sizeof(*e));
	e->event = CEC_EVENT_STATE_CHANGE;
	e->flags = initial ? CEC_EVENT_FL_INITIAL_STATE : 0;
	e->state_change.phys_addr = pa;
	e->state_change.log_addr_mask = mask;
}

int open(const char *path, int flags, ...)
{
	static int (*real)(const char *, int, ...);
	va_list ap;
	int mode;

	if (!real)
		real = dlsym(RTLD_NEXT, "open");
	if (!strcmp(path, "/dev/fakecec")) {
		clock_gettime(CLOCK_MONOTONIC, &t0);
		fake_fd = real("/dev/null", O_RDWR);
		qevent(0x1000, 0, 1);
		return fake_fd;
	}
	va_start(ap, flags);
	mode = va_arg(ap, int);
	va_end(ap);
	return real(path, flags, mode);
}

static void inject_script(void)
{
	/* real sequence from the handover log, then extra steps */
	qmsg("01 46");
	qmsg("01 8c");
	qmsg("01 8f");
	qmsg("01 89 0b");
	qmsg("01 89 01");
	qmsg("01 8f");
	qmsg("0f 85");
	qmsg("0f 86 10 00");
	qmsg("01 8f");
	qmsg("01 8f");
	qmsg("01 1a 01");
	qmsg("01 89 03 00");
	qmsg("01 44 21");
	qmsg("01 45");
	qmsg("01 44 01");
	qmsg("01 8a 05");
	qmsg("01 99");
	qmsg("0f 99");
	qmsg("01 00 89 00");
	qmsg("01 89 04 01");
	qmsg("01 89 7f");
}

int ioctl(int fd, unsigned long req, ...)
{
	static int (*real)(int, unsigned long, ...);
	va_list ap;
	void *arg;

	va_start(ap, req);
	arg = va_arg(ap, void *);
	va_end(ap);
	if (!real)
		real = dlsym(RTLD_NEXT, "ioctl");
	if (fd != fake_fd)
		return real(fd, req, arg);

	if (req == CEC_ADAP_G_CAPS) {
		struct cec_caps *c = arg;
		memset(c, 0, sizeof(*c));
		strcpy(c->driver, "fake");
		strcpy(c->name, "fake");
		c->available_log_addrs = 4;
		c->capabilities = 0x10e;
		return 0;
	}
	if (req == CEC_S_MODE || req == CEC_G_MODE)
		return 0;
	if (req == CEC_ADAP_G_PHYS_ADDR) {
		*(unsigned short *)arg = 0x1000;
		return 0;
	}
	if (req == CEC_ADAP_S_LOG_ADDRS) {
		struct cec_log_addrs *l = arg;
		fprintf(stderr, "%8.3f FAKE  S_LOG_ADDRS num=%u ver=%u vendor=0x%06x osd=%s type=%u flags=0x%x\n",
			el(), l->num_log_addrs, l->cec_version, l->vendor_id, l->osd_name,
			l->log_addr_type[0], l->flags);
		if (l->num_log_addrs == 0) {
			if (configured)
				qevent(0x1000, 0, 0);
			configured = 0;
			return 0;
		}
		configured = 1;
		qevent(0x1000, 0x0002, 0);
		if (!injected++ && !getenv("FAKE_TIMED"))
			inject_script();
		return 0;
	}
	if (req == CEC_ADAP_G_LOG_ADDRS) {
		struct cec_log_addrs *l = arg;
		memset(l, 0, sizeof(*l));
		if (configured) {
			l->num_log_addrs = 1;
			l->log_addr[0] = 1;
			l->log_addr_mask = 2;
		}
		return 0;
	}
	if (req == CEC_DQEVENT) {
		if (!evn) {
			errno = EAGAIN;
			return -1;
		}
		*(struct cec_event *)arg = ev[0];
		memmove(ev, ev + 1, --evn * sizeof(ev[0]));
		return 0;
	}
	if (req == CEC_RECEIVE) {
		if (!qn) {
			errno = EAGAIN;
			return -1;
		}
		*(struct cec_msg *)arg = q[0];
		memmove(q, q + 1, --qn * sizeof(q[0]));
		if (!((struct cec_msg *)arg)->tx_status)
			rx_since_tx = 1;
		return 0;
	}
	if (req == CEC_TRANSMIT) {
		struct cec_msg *m = arg;
		fprintf(stderr, "%8.3f FAKE  bus got:", el());
		for (unsigned i = 0; i < m->len; i++)
			fprintf(stderr, " %02x", m->msg[i]);
		fprintf(stderr, "\n");
		m->sequence = ++seq;
		if (getenv("FAKE_TIMED")) {
			double t = el();
			int fail = bus_busy(t);

			tx_pending = *m;
			tx_pending.rx_status = 0;
			tx_pending.tx_status = fail ? CEC_TX_STATUS_ERROR | CEC_TX_STATUS_MAX_RETRIES
						    : CEC_TX_STATUS_OK;
			tx_pending.tx_error_cnt = fail ? 4 : 0;
			tx_pending_due = t + (fail ? 0.001 : 0.012 + frame_s(m->len));
			if (!fail)
				bus_busy_until = tx_pending_due;
			return 0;
		}
		if (qn < 64) {
			int fail = getenv("FAKE_B2B_BUG") && !rx_since_tx &&
				   last_tx_done >= 0 && el() - last_tx_done < 0.017;
			q[qn] = *m;
			q[qn].tx_status = fail ? CEC_TX_STATUS_ERROR | CEC_TX_STATUS_MAX_RETRIES
					       : CEC_TX_STATUS_OK;
			q[qn].tx_error_cnt = fail ? 4 : 0;
			last_tx_done = el();
			rx_since_tx = 0;
			q[qn].rx_status = 0;
			qn++;
		}
		return 0;
	}
	errno = ENOTTY;
	return -1;
}

int poll(struct pollfd *fds, nfds_t n, int timeout)
{
	static int (*real)(struct pollfd *, nfds_t, int);

	if (!real)
		real = dlsym(RTLD_NEXT, "poll");
	if (n != 1 || fds[0].fd != fake_fd)
		return real(fds, n, timeout);
	fds[0].revents = 0;
	if (getenv("FAKE_TIMED"))
		timed_tick();
	{
		static int lost;
		if (getenv("FAKE_LOSS") && !lost && injected && !qn && el() > 0.5) {
			lost = 1;
			configured = 0;
			fprintf(stderr, "%8.3f FAKE  >>> simulating LA loss (PA still valid)\n", el());
			qevent(0x1000, 0, 0);
		}
	}
	if (evn)
		fds[0].revents |= POLLPRI;
	if (qn)
		fds[0].revents |= POLLIN;
	if (fds[0].revents)
		return 1;
	if (timeout < 0 || timeout > 50)
		timeout = getenv("FAKE_TIMED") ? 1 : 50;
	if (getenv("FAKE_TIMED") && timeout > 1)
		timeout = 1;
	if (usleep(timeout * 1000) < 0)
		return -1; /* EINTR */
	return 0;
}
