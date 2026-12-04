/*
 * \brief  Test of the in-process socket pairs and shared memory
 * \date   2026-11-29
 *
 * SPDX-License-Identifier: MIT
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <inproc_unix.h>

#include <libc/component.h>

static int failures = 0;

#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d: %s (errno %d)\n", __FILE__, __LINE__, #cond, errno); failures++; } } while (0)

static long long now_ms()
{
	timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}

static int send_fd(int sock, char const *bytes, int fd)
{
	iovec iov { (void *)bytes, strlen(bytes) };
	char control[CMSG_SPACE(sizeof(int))] { };
	msghdr msg { };
	msg.msg_iov = &iov; msg.msg_iovlen = 1;
	if (fd >= 0) {
		msg.msg_control = control; msg.msg_controllen = sizeof(control);
		cmsghdr *c = CMSG_FIRSTHDR(&msg);
		c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}
	return sendmsg(sock, &msg, MSG_NOSIGNAL);
}

static int recv_fd(int sock, char *buf, size_t len, int *fd)
{
	iovec iov { buf, len };
	char control[CMSG_SPACE(4 * sizeof(int))] { };
	msghdr msg { };
	msg.msg_iov = &iov; msg.msg_iovlen = 1;
	msg.msg_control = control; msg.msg_controllen = sizeof(control);
	*fd = -1;
	int n = recvmsg(sock, &msg, 0);
	for (cmsghdr *c = CMSG_FIRSTHDR(&msg); c && msg.msg_controllen; c = CMSG_NXTHDR(&msg, c))
		if (c->cmsg_type == SCM_RIGHTS) memcpy(fd, CMSG_DATA(c), sizeof(int));
	return n;
}

static int sv[2];

static void *echo_thread(void *)
{
	char buf[256];
	for (;;) {
		pollfd p { sv[1], POLLIN, 0 };
		if (poll(&p, 1, -1) < 0) break;
		int fd;
		int n = recv_fd(sv[1], buf, sizeof(buf), &fd);
		if (n <= 0) break;
		if (fd >= 0) {
			/* map the memory, check the pattern, write an answer */
			struct stat st; fstat(fd, &st);
			unsigned char *m = (unsigned char *)mmap(nullptr, st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			bool ok = m != MAP_FAILED;
			for (off_t i = 0; ok && i < st.st_size; i++) ok = m[i] == (unsigned char)i;
			if (ok) m[0] = 0xaa;
			munmap(m, st.st_size);
			close(fd);
			send(sv[1], ok ? "ok" : "bad", ok ? 2 : 3, 0);
			continue;
		}
		send(sv[1], buf, n, 0);
	}
	close(sv[1]);
	return nullptr;
}

static void test_reservations()
{
	/* like LibGC: 64 GiB, of which an aligned 32 GiB stay */
	size_t const GiB = 1ull << 30;
	unsigned char *r = (unsigned char *)mmap(nullptr, 64 * GiB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	CHECK(r != MAP_FAILED);
	if (r == MAP_FAILED) return;
	uintptr_t const aligned = ((uintptr_t)r + 32 * GiB - 1) & ~(32 * GiB - 1);
	size_t const head = aligned - (uintptr_t)r;
	if (head) CHECK(munmap(r, head) == 0);
	CHECK(munmap((void *)(aligned + 32 * GiB), 32 * GiB - head) == 0);
	unsigned char *a = (unsigned char *)aligned;

	/* commit by mmap with MAP_FIXED, write, decommit, commit anew: zeros */
	unsigned char *p = a + 5 * GiB;
	CHECK(mmap(p, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == p);
	memset(p, 0x5a, 1 << 20);
	CHECK(p[12345] == 0x5a);
	CHECK(mmap(p, 1 << 20, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == p);
	CHECK(mprotect(p, 4096, PROT_READ | PROT_WRITE) == 0);
	CHECK(p[0] == 0 && p[4095] == 0);
	p[0] = 1;

	/* madvise(DONTNEED) zeroes */
	CHECK(madvise(p, 4096, MADV_DONTNEED) == 0 && p[0] == 0);

	/* many small commits, like the columns of LibJS's parser */
	for (int i = 0; i < 200; i++) {
		unsigned char *q = a + 8 * GiB + (size_t)i * 3 * 4096;
		CHECK(mprotect(q, 4096, PROT_READ | PROT_WRITE) == 0);
		q[0] = (unsigned char)i;
	}
	CHECK(a[8 * GiB + 199 * 3 * 4096] == 199);
	CHECK(munmap(a, 32 * GiB) == 0);

	/* a cage of 1 TiB */
	void *cage = mmap(nullptr, 1024 * GiB, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	printf("reservation of 1 TiB: %s\n", cage == MAP_FAILED ? "failed" : "ok");
	if (cage != MAP_FAILED) munmap(cage, 1024 * GiB);
	printf("reservations: done\n");
}

/* a thread waits in poll() for a socket that another thread (not the main one) writes */
static int  wake_sv[2];
static long long wake_written_ms, wake_seen_ms;

static void *wake_poller(void *)
{
	pollfd p { wake_sv[1], POLLIN, 0 };
	poll(&p, 1, 5000);
	wake_seen_ms = now_ms();
	return nullptr;
}

static void *wake_writer(void *)
{
	usleep(200 * 1000);
	wake_written_ms = now_ms();
	write(wake_sv[0], "w", 1);
	return nullptr;
}

/* a shared memory mapped twice, as two processes of the browser do, stays until both mappings are gone */
static void test_shared_memory_mapped_twice()
{
	int const fd = memfd_create("", 0);
	CHECK(fd >= 0);
	CHECK(ftruncate(fd, 4096) == 0);
	unsigned char *a = (unsigned char *)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	unsigned char *b = (unsigned char *)mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	CHECK(a != MAP_FAILED && b != MAP_FAILED);
	a[0] = 42;
	CHECK(b[0] == 42);
	CHECK(munmap(a, 4096) == 0);
	CHECK(b[0] == 42);
	CHECK(munmap(b, 4096) == 0);
	CHECK(close(fd) == 0);
}

static void test_thread_to_thread_wakeup()
{
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, wake_sv) == 0);
	pthread_t poller, writer;
	pthread_create(&poller, nullptr, wake_poller, nullptr);
	pthread_create(&writer, nullptr, wake_writer, nullptr);
	pthread_join(writer, nullptr);
	pthread_join(poller, nullptr);
	long long const latency = wake_seen_ms - wake_written_ms;
	printf("thread-to-thread wakeup after %lld ms\n", latency);
	CHECK(latency >= 0 && latency < 100);
	close(wake_sv[0]); close(wake_sv[1]);
}

static int test_main()
{
	test_thread_to_thread_wakeup();
	printf("inproc_unix test\n");
	test_reservations();
	test_shared_memory_mapped_twice();

	CHECK(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
	CHECK(inproc_unix_is_emulated(sv[0]) && inproc_unix_is_emulated(sv[1]));

	/* a poll of an empty socket times out */
	{
		pollfd p { sv[0], POLLIN, 0 };
		long long t = now_ms();
		int r = poll(&p, 1, 100);
		long long d = now_ms() - t;
		CHECK(r == 0);
		CHECK(d >= 90 && d < 1000);
		printf("poll timeout after %lld ms\n", d);
		p.events = POLLOUT;
		CHECK(poll(&p, 1, 0) == 1 && (p.revents & POLLOUT));
	}

	/* non-blocking receive */
	{
		char b;
		CHECK(recv(sv[0], &b, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN);
	}

	pthread_t thread;
	pthread_create(&thread, nullptr, echo_thread, nullptr);

	/* echo */
	{
		CHECK(write(sv[0], "hello", 5) == 5);
		char buf[16] { };
		pollfd p { sv[0], POLLIN, 0 };
		CHECK(poll(&p, 1, 2000) == 1);
		CHECK(read(sv[0], buf, sizeof(buf)) == 5 && !strcmp(buf, "hello"));
		printf("echo: %s\n", buf);
	}

	/* shared memory across the socket */
	{
		int fd = memfd_create("test", MFD_CLOEXEC);
		CHECK(fd >= 0);
		size_t const size = 1 << 20;
		CHECK(ftruncate(fd, size) == 0);
		unsigned char *m = (unsigned char *)mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		CHECK(m != MAP_FAILED);
		for (size_t i = 0; i < size; i++) m[i] = (unsigned char)i;
		CHECK(send_fd(sv[0], "M", fd) == 1);
		close(fd);
		char buf[8] { };
		CHECK(read(sv[0], buf, sizeof(buf)) == 2 && !strcmp(buf, "ok"));
		CHECK(m[0] == 0xaa);
		printf("shared memory: %s, first byte %#x\n", buf, m[0]);
		munmap(m, size);
	}

	/* the descriptors of a segment come with its first byte, no merge */
	{
		int a[2];
		CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, a) == 0);
		int shm = shm_open(SHM_ANON, O_RDWR | O_CREAT, 0600);
		CHECK(shm >= 0);
		CHECK(write(shm, "payload", 7) == 7);
		CHECK(send_fd(a[0], "A", -1) == 1);
		CHECK(send_fd(a[0], "BC", shm) == 2);
		char buf[16] { }; int fd;
		CHECK(recv_fd(a[1], buf, sizeof(buf), &fd) == 1 && buf[0] == 'A' && fd == -1);
		memset(buf, 0, sizeof(buf));
		CHECK(recv_fd(a[1], buf, 1, &fd) == 1 && buf[0] == 'B' && fd >= 0);
		char data[8] { };
		CHECK(pread(fd, data, 7, 0) == 7 && !strcmp(data, "payload"));
		CHECK(recv_fd(a[1], buf, sizeof(buf), &fd) == 1 && buf[0] == 'C');
		close(shm);
		/* EOF and POLLHUP after the peer closes */
		close(a[0]);
		pollfd p { a[1], POLLIN, 0 };
		CHECK(poll(&p, 1, 1000) == 1 && (p.revents & (POLLIN | POLLHUP)));
		CHECK(read(a[1], buf, 1) == 0);
		CHECK(write(a[1], "x", 1) == -1 && errno == EPIPE);
		close(a[1]);
		printf("descriptor passing and EOF: done\n");
	}

	/* named shared memory */
	{
		int f = shm_open("/lb-test", O_RDWR | O_CREAT | O_EXCL, 0600);
		CHECK(f >= 0);
		CHECK(shm_open("/lb-test", O_RDWR | O_CREAT | O_EXCL, 0600) == -1 && errno == EEXIST);
		CHECK(shm_unlink("/lb-test") == 0);
		CHECK(shm_open("/lb-test", O_RDWR, 0600) == -1 && errno == ENOENT);
		struct stat st; CHECK(fstat(f, &st) == 0 && st.st_size == 0);
		close(f);
	}

	/* throughput */
	{
		static char block[4096];
		long long t = now_ms();
		long long total = 0;
		for (int i = 0; i < 2000; i++) {
			CHECK(write(sv[0], block, 256) == 256);
			size_t got = 0;
			while (got < 256) {
				int n = read(sv[0], block, 256 - got);
				if (n <= 0) break;
				got += n;
			}
			total += got;
		}
		printf("round trips: 2000 x 256 bytes in %lld ms\n", now_ms() - t);
	}

	close(sv[0]);
	pthread_join(thread, nullptr);

	printf("inproc_unix test %s (%d failures)\n", failures ? "failed" : "succeeded", failures);
	return failures ? 1 : 0;
}

void Libc::Component::construct(Libc::Env &env)
{
	inproc_unix_init(env);
	Libc::with_libc([&] { exit(test_main()); });
}
