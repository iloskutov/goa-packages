/*
 * \brief  Throughput of a fifo between two Android programs
 *
 * The pattern of lhd and gpsd: the writer sends framed messages (a 4-byte
 * length, then the body, in one write) with blocking writes, in bursts
 * every 10 ms, at rates that double every few seconds. The reader waits in
 * select() for the data fifo and an idle control fifo, then reads the
 * length and the body. The writer reports per rate the messages it got
 * out and its longest write, the reader the messages it read per second
 * and the time it spent in select().
 *
 * Arguments: 'writer' or 'reader', the fifos are /fifo/data and /fifo/ctrl.
 */

/*
 * SPDX-License-Identifier: MIT
 */

extern "C" {
	struct timespec { long tv_sec; long tv_nsec; };
	struct timeval  { long tv_sec; long tv_usec; };

	int  open(char const *, int, ...);
	long read(int, void *, unsigned long);
	long write(int, void const *, unsigned long);
	int  close(int);
	int  select(int, unsigned long *, unsigned long *, unsigned long *, timeval *);
	int  clock_gettime(int, timespec *);
	int  nanosleep(timespec const *, timespec *);
	int  printf(char const *, ...);
	void exit(int);
}

enum { O_RDONLY = 0, O_WRONLY = 1, CLOCK_MONOTONIC = 1 };

static long now_us()
{
	timespec t { };
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static void sleep_until_us(long t)
{
	long const left = t - now_us();
	if (left <= 0) return;
	timespec const ts { left / 1000000, (left % 1000000) * 1000 };
	nanosleep(&ts, nullptr);
}

static bool same(char const *a, char const *b)
{
	for (; *a && *a == *b; a++, b++) ;
	return *a == *b;
}

static int open_or_exit(char const *path, int flags)
{
	int const fd = open(path, flags);
	if (fd < 0) { printf("test-android_pipe: open %s failed\n", path); exit(1); }
	return fd;
}

static bool read_all(int fd, void *buf, unsigned n)
{
	for (unsigned done = 0; done < n; ) {
		long const r = read(fd, (char *)buf + done, n - done);
		if (r <= 0) return false;
		done += unsigned(r);
	}
	return true;
}

static constexpr unsigned STEP_S = 4, BODY_MIN = 60, BODY_MAX = 300;

static int writer()
{
	int const data = open_or_exit("/fifo/data", O_WRONLY);
	int const ctrl = open_or_exit("/fifo/ctrl", O_WRONLY);   /* stays idle */

	static char msg[4 + BODY_MAX];
	for (unsigned i = 0; i < sizeof(msg); i++) msg[i] = char(i);

	static unsigned const rates[] = { 100, 200, 400, 800, 1600, 3200 };
	unsigned body = BODY_MIN;

	for (unsigned const rate : rates) {
		unsigned const per_tick = rate / 100;          /* a burst each 10 ms */
		long const start = now_us();
		long max_write = 0, busy = 0;
		unsigned sent = 0;

		for (unsigned tick = 0; tick < STEP_S * 100; tick++) {
			for (unsigned i = 0; i < per_tick; i++) {
				*(unsigned *)msg = body;
				long const t0 = now_us();
				if (write(data, msg, 4 + body) != long(4 + body)) {
					printf("test-android_pipe: write failed\n"); return 1; }
				long const d = now_us() - t0;
				busy += d;
				if (d > max_write) max_write = d;
				sent++;
				body = body + 37 > BODY_MAX ? BODY_MIN : body + 37;
			}
			sleep_until_us(start + (tick + 1) * 10000);
		}
		long const took = now_us() - start;
		printf("writer: rate %u/s: %u msgs in %ld ms (%ld/s), max write %ld ms, "
		       "writing %ld%% of the time\n", rate, sent, took / 1000,
		       sent * 1000000L / took, max_write / 1000, busy * 100 / took);
	}

	*(unsigned *)msg = 0;                              /* the end */
	write(data, msg, 4);
	close(ctrl);
	close(data);
	printf("writer: done\n");
	return 0;
}

static int reader()
{
	int const data = open_or_exit("/fifo/data", O_RDONLY);
	int const ctrl = open_or_exit("/fifo/ctrl", O_RDONLY);
	int const nfds = (data > ctrl ? data : ctrl) + 1;

	static char body[BODY_MAX];
	long second = now_us(), in_select = 0, max_select = 0;
	unsigned msgs = 0, total = 0;

	for (;;) {
		unsigned long rd[16] { };
		rd[data / 64] |= 1ul << (data % 64);
		rd[ctrl / 64] |= 1ul << (ctrl % 64);
		timeval tv { 0, 100000 };

		long const t0 = now_us();
		int const r = select(nfds, rd, nullptr, nullptr, &tv);
		long const d = now_us() - t0;
		in_select += d;
		if (d > max_select) max_select = d;

		if (r < 0) { printf("test-android_pipe: select failed\n"); return 1; }

		if (rd[data / 64] & (1ul << (data % 64))) {
			unsigned len = 0;
			if (!read_all(data, &len, 4) || len > BODY_MAX) {
				printf("test-android_pipe: bad header\n"); return 1; }
			if (len == 0) break;
			if (!read_all(data, body, len)) {
				printf("test-android_pipe: short body\n"); return 1; }
			msgs++; total++;
		}

		long const t = now_us();
		if (t - second >= 1000000) {
			printf("reader: %u msgs/s, in select %ld ms, longest select %ld ms\n",
			       msgs, in_select / 1000, max_select / 1000);
			second = t; msgs = 0; in_select = 0; max_select = 0;
		}
	}
	printf("reader: done, %u msgs\n", total);
	close(ctrl);
	close(data);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && same(argv[1], "writer")) return writer();
	if (argc > 1 && same(argv[1], "reader")) return reader();
	printf("test-android_pipe: argument 'writer' or 'reader' missing\n");
	return 1;
}
