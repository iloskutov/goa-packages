/*
 * \brief  UNIX-domain socket pairs and shared memory within one component
 * \date   2026-11-29
 *
 * SPDX-License-Identifier: MIT
 *
 * See 'include/inproc_unix.h'. One lock protects all objects: the traffic
 * is that of a browser's IPC, so contention is low, and one lock keeps the
 * passing of descriptors between objects simple.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/filio.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>

#include <atomic>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include <inproc_unix.h>
#include "internal.h"

extern "C" {
	int     __real_socketpair(int, int, int, int *);
	ssize_t __real_sendmsg(int, struct msghdr const *, int);
	ssize_t __real_recvmsg(int, struct msghdr *, int);
	ssize_t __real_send(int, void const *, size_t, int);
	ssize_t __real_recv(int, void *, size_t, int);
	ssize_t __real_sendto(int, void const *, size_t, int, struct sockaddr const *, socklen_t);
	ssize_t __real_recvfrom(int, void *, size_t, int, struct sockaddr *, socklen_t *);
	ssize_t __real_read(int, void *, size_t);
	ssize_t __real_write(int, void const *, size_t);
	ssize_t __real_readv(int, struct iovec const *, int);
	ssize_t __real_writev(int, struct iovec const *, int);
	ssize_t __real_pread(int, void *, size_t, off_t);
	ssize_t __real_pwrite(int, void const *, size_t, off_t);
	int     __real_close(int);
	int     __real_dup(int);
	int     __real_dup2(int, int);
	int     __real_fcntl(int, int, ...);
	int     __real_ioctl(int, unsigned long, ...);
	int     __real_poll(struct pollfd *, nfds_t, int);
	int     __real_ppoll(struct pollfd *, nfds_t, struct timespec const *, sigset_t const *);
	int     __real_shutdown(int, int);
	int     __real_setsockopt(int, int, int, void const *, socklen_t);
	int     __real_getsockopt(int, int, int, void *, socklen_t *);
	int     __real_fstat(int, struct stat *);
	int     __real_ftruncate(int, off_t);
	off_t   __real_lseek(int, off_t, int);
	void   *__real_mmap(void *, size_t, int, int, int, off_t);
	int     __real_munmap(void *, size_t);
	int     __real_shm_open(char const *, int, mode_t);
	int     __real_shm_unlink(char const *);
}

extern "C" int __wrap_close(int);

namespace {

enum { MAX_FDS = 8192, PAGE = 4096 };

struct Object
{
	enum class Kind { ENDPOINT, SHM } const kind;

	std::vector<int> fds { };   /* descriptors that refer to the object */
	bool nonblocking = false;   /* O_NONBLOCK of its open file description */

	Object(Kind kind) : kind(kind) { }
	virtual ~Object() { }
};


struct Segment
{
	std::vector<uint8_t> bytes { };
	size_t               offset = 0;
	std::vector<int>     fds { };    /* delivered with the first byte */
};


struct Channel;

struct Endpoint : Object
{
	Channel  &channel;
	unsigned  side;
	int       signal_fd;            /* write end of the pipe of 'fds' */
	bool      signaled = false;     /* the pipe holds one byte */

	Endpoint(Channel &channel, unsigned side, int signal_fd)
	: Object(Kind::ENDPOINT), channel(channel), side(side), signal_fd(signal_fd) { }
};


struct Channel
{
	std::deque<Segment> queue[2];   /* what side i reads */
	bool closed[2]      { false, false };
	bool shut_write[2]  { false, false };
	bool shut_read[2]   { false, false };
	Endpoint *end[2]    { nullptr, nullptr };
};


/*
 * The mappings of shared memory at an address: each mapping of a memory at an
 * offset gets the same address, e.g. a buffer mapped by two of the processes,
 * so they are counted, and only the last munmap releases them.
 */
struct Mapping { struct Shm *shm; size_t size; bool priv; unsigned count; };

struct Shm : Object
{
	std::string name { };
	bool        linked = false;
	uint8_t    *mem = nullptr;
	size_t      size = 0, capacity = 0;
	unsigned    mappings = 0;
	off_t       position = 0;

	Shm() : Object(Kind::SHM) { }
};


pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t  cond  = PTHREAD_COND_INITIALIZER;

std::atomic<Object *> table[MAX_FDS];

/* closes to skip: descriptors that a parent hands to an emulated child process */
std::atomic<int> held[MAX_FDS];

std::map<std::string, Shm *>  *shm_names;
std::map<uintptr_t, Mapping>  *mappings;

struct Guard
{
	Guard()  { pthread_mutex_lock(&mutex); }
	~Guard() { pthread_mutex_unlock(&mutex); }
};


Object *lookup(int fd)
{
	if (fd < 0 || fd >= MAX_FDS) return nullptr;
	return table[fd].load(std::memory_order_acquire);
}


Endpoint *endpoint(int fd)
{
	Object *o = lookup(fd);
	return (o && o->kind == Object::Kind::ENDPOINT) ? static_cast<Endpoint *>(o) : nullptr;
}


Shm *shm(int fd)
{
	Object *o = lookup(fd);
	return (o && o->kind == Object::Kind::SHM) ? static_cast<Shm *>(o) : nullptr;
}


int fail(int error) { errno = error; return -1; }


/* a trace of the sockets, enabled by the environment variable INPROC_UNIX_DEBUG */
bool debug_enabled()
{
	static int enabled = -1;
	if (enabled < 0) enabled = getenv("INPROC_UNIX_DEBUG") ? 1 : 0;
	return enabled;
}

#define TRACE(...) do { if (debug_enabled()) { \
	char line[256]; int n = snprintf(line, sizeof(line), "inproc_unix: " __VA_ARGS__); \
	if (n > 0) { line[n < 255 ? n : 254] = '\n'; __real_write(2, line, (n < 255 ? n : 254) + 1); } } } while (0)


void register_fd(int fd, Object &o)
{
	o.fds.push_back(fd);
	table[fd].store(&o, std::memory_order_release);
}


/* called with the lock held */
bool readable(Channel &c, unsigned side)
{
	return !c.queue[side].empty() || c.closed[!side] || c.shut_write[!side]
	    || c.shut_read[side];
}


/* called with the lock held: keep one byte in the pipe while readable */
void update_signal(Channel &c, unsigned side)
{
	Endpoint *e = c.end[side];
	if (!e || c.closed[side] || e->fds.empty()) return;

	bool const want = readable(c, side);
	if (want == e->signaled) return;

	if (want) {
		char const byte = 1;
		if (__real_write(e->signal_fd, &byte, 1) == 1) e->signaled = true;
	} else {
		char byte;
		if (__real_read(e->fds.front(), &byte, 1) == 1) e->signaled = false;
	}
}


/* new descriptor of an object, with the lock held */
int dup_locked(int fd)
{
	Object *o = lookup(fd);
	int const result = __real_dup(fd);
	if (result < 0 || !o) return result;
	if (result >= MAX_FDS) { __real_close(result); return fail(EMFILE); }
	register_fd(result, *o);
	return result;
}


/*
 * Drop a descriptor, with the lock held. Returns descriptors that are to be
 * closed after the lock is released (those queued for a closed endpoint).
 */
void release_locked(int fd, Object &o, std::vector<int> &to_close)
{
	table[fd].store(nullptr, std::memory_order_release);
	for (auto it = o.fds.begin(); it != o.fds.end(); ++it)
		if (*it == fd) { o.fds.erase(it); break; }

	if (!o.fds.empty()) return;

	if (o.kind == Object::Kind::ENDPOINT) {
		Endpoint &e = static_cast<Endpoint &>(o);
		Channel  &c = e.channel;
		c.closed[e.side] = true;
		for (Segment &s : c.queue[e.side])
			for (int queued : s.fds) to_close.push_back(queued);
		c.queue[e.side].clear();
		__real_close(e.signal_fd);
		c.end[e.side] = nullptr;
		update_signal(c, !e.side);
		pthread_cond_broadcast(&cond);
		delete &e;
		if (!c.end[0] && !c.end[1]) delete &c;
		return;
	}

	Shm &s = static_cast<Shm &>(o);
	if (!s.linked && s.mappings == 0) {
		if (s.mem) __real_munmap(s.mem, s.capacity);
		delete &s;
	}
}


int create_placeholder()
{
	int p[2];
	if (pipe(p) < 0) return -1;
	__real_close(p[1]);
	if (p[0] >= MAX_FDS) { __real_close(p[0]); return fail(EMFILE); }
	return p[0];
}


/* grow the memory of a shared-memory object, with the lock held */
int reserve(Shm &s, size_t size)
{
	if (size <= s.capacity) return 0;
	if (s.mappings) return fail(ENOMEM);

	size_t capacity = s.capacity ? s.capacity : PAGE;
	while (capacity < size) capacity *= 2;

	void *mem = __real_mmap(nullptr, capacity, PROT_READ | PROT_WRITE,
	                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) return fail(ENOMEM);
	if (s.mem) {
		memcpy(mem, s.mem, s.size);
		__real_munmap(s.mem, s.capacity);
	}
	s.mem      = (uint8_t *)mem;
	s.capacity = capacity;
	return 0;
}


int resize(Shm &s, size_t size)
{
	if (reserve(s, size) < 0) return -1;
	if (size > s.size) memset(s.mem + s.size, 0, size - s.size);
	s.size = size;
	return 0;
}


ssize_t shm_read(Shm &s, void *buf, size_t n, off_t offset)
{
	if (offset < 0) return fail(EINVAL);
	if ((size_t)offset >= s.size) return 0;
	size_t const count = (n < s.size - offset) ? n : s.size - offset;
	memcpy(buf, s.mem + offset, count);
	return count;
}


ssize_t shm_write(Shm &s, void const *buf, size_t n, off_t offset)
{
	if (offset < 0) return fail(EINVAL);
	if (offset + n > s.size && resize(s, offset + n) < 0) return -1;
	memcpy(s.mem + offset, buf, n);
	return n;
}


ssize_t endpoint_send(Endpoint &e, struct iovec const *iov, int iovcnt,
                      int const *fds, unsigned num_fds)
{
	Channel &c = e.channel;
	unsigned const peer = !e.side;

	if (c.closed[peer] || c.shut_write[e.side] || c.shut_read[peer])
		return fail(EPIPE);

	Segment segment;
	for (int i = 0; i < iovcnt; i++) {
		uint8_t const *base = (uint8_t const *)iov[i].iov_base;
		segment.bytes.insert(segment.bytes.end(), base, base + iov[i].iov_len);
	}

	for (unsigned i = 0; i < num_fds; i++) {
		int const copy = dup_locked(fds[i]);
		if (copy < 0) {
			for (int done : segment.fds) {
				std::vector<int> ignored;
				if (Object *o = lookup(done)) release_locked(done, *o, ignored);
				__real_close(done);
			}
			return -1;
		}
		segment.fds.push_back(copy);
	}

	ssize_t const count = segment.bytes.size();
	if (count == 0 && segment.fds.empty()) return 0;

	TRACE("send fd %d (side %u): %zd bytes, %zu fds", e.fds.empty() ? -1 : e.fds.front(), e.side, count, segment.fds.size());
	c.queue[peer].push_back(std::move(segment));
	update_signal(c, peer);
	pthread_cond_broadcast(&cond);
	return count;
}


/*
 * Receive into 'iov', the descriptors of a segment come with its first byte
 * and a read never continues into a segment with descriptors.
 */
ssize_t endpoint_recv(Endpoint &e, struct iovec const *iov, int iovcnt,
                      std::vector<int> &fds, bool nonblocking, bool peek)
{
	Channel &c = e.channel;
	unsigned const side = e.side;

	size_t capacity = 0;
	for (int i = 0; i < iovcnt; i++) capacity += iov[i].iov_len;

	while (c.queue[side].empty()) {
		if (c.closed[!side] || c.shut_write[!side] || c.shut_read[side])
			return 0;
		if (nonblocking)
			return fail(EAGAIN);
		pthread_cond_wait(&cond, &mutex);
	}

	if (capacity == 0) return 0;

	std::deque<Segment> &queue = c.queue[side];

	size_t total = 0;
	int    vec = 0; size_t vec_offset = 0;
	size_t index = 0;            /* segment copied from */
	size_t offset = queue.front().offset;

	while (index < queue.size() && total < capacity) {
		Segment &s = queue[index];
		if (!s.fds.empty() && index > 0) break;
		if (!s.fds.empty() && !peek) {
			fds.insert(fds.end(), s.fds.begin(), s.fds.end());
			s.fds.clear();
		}

		while (offset < s.bytes.size() && total < capacity) {
			size_t const room  = iov[vec].iov_len - vec_offset;
			size_t const avail = s.bytes.size() - offset;
			size_t const n     = room < avail ? room : avail;
			memcpy((uint8_t *)iov[vec].iov_base + vec_offset, s.bytes.data() + offset, n);
			offset += n; vec_offset += n; total += n;
			if (vec_offset == iov[vec].iov_len) { vec++; vec_offset = 0; }
		}

		if (offset < s.bytes.size()) break;

		index++;
		if (index < queue.size()) offset = queue[index].offset;
	}

	TRACE("recv fd %d (side %u): %zu bytes, %zu fds", e.fds.empty() ? -1 : e.fds.front(), side, total, fds.size());
	if (!peek) {
		/* drop the segments copied entirely, the next one keeps its rest */
		queue.erase(queue.begin(), queue.begin() + index);
		if (!queue.empty()) queue.front().offset = offset;
	}

	update_signal(c, side);
	return total;
}


ssize_t emulated_recvmsg(Endpoint &e, struct msghdr *msg, int flags, bool fd_nonblocking)
{
	std::vector<int> fds;
	ssize_t result;
	{
		Guard guard;
		result = endpoint_recv(e, msg->msg_iov, msg->msg_iovlen, fds,
		                       fd_nonblocking || (flags & MSG_DONTWAIT), flags & MSG_PEEK);
	}
	msg->msg_flags = 0;
	if (result < 0) return result;

	size_t const room = msg->msg_control ? msg->msg_controllen : 0;
	size_t const need = fds.empty() ? 0 : CMSG_SPACE(fds.size() * sizeof(int));

	if (fds.empty() || room < CMSG_LEN(sizeof(int))) {
		msg->msg_controllen = 0;
		if (!fds.empty()) {
			msg->msg_flags |= MSG_CTRUNC;
			for (int fd : fds) __wrap_close(fd);
		}
		return result;
	}

	unsigned fit = fds.size();
	if (room < need) {
		fit = (room - CMSG_LEN(0)) / sizeof(int);
		msg->msg_flags |= MSG_CTRUNC;
		for (unsigned i = fit; i < fds.size(); i++) __wrap_close(fds[i]);
	}

	struct cmsghdr *cmsg = (struct cmsghdr *)msg->msg_control;
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type  = SCM_RIGHTS;
	cmsg->cmsg_len   = CMSG_LEN(fit * sizeof(int));
	memcpy(CMSG_DATA(cmsg), fds.data(), fit * sizeof(int));
	msg->msg_controllen = CMSG_SPACE(fit * sizeof(int));
	return result;
}


ssize_t emulated_sendmsg(Endpoint &e, struct msghdr const *msg)
{
	std::vector<int> fds;
	if (msg->msg_control && msg->msg_controllen) {
		for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(msg); cmsg;
		     cmsg = CMSG_NXTHDR((struct msghdr *)msg, cmsg)) {
			if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS)
				continue;
			unsigned const n = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			int const *data = (int const *)CMSG_DATA(cmsg);
			fds.insert(fds.end(), data, data + n);
		}
	}
	Guard guard;
	return endpoint_send(e, msg->msg_iov, msg->msg_iovlen, fds.data(), fds.size());
}

} /* anonymous namespace */


extern "C" {

int inproc_unix_is_emulated(int fd) { return lookup(fd) != nullptr; }


int __wrap_socketpair(int domain, int type, int protocol, int sv[2])
{
	if (domain != AF_UNIX)
		return __real_socketpair(domain, type, protocol, sv);

	if ((type & ~(SOCK_CLOEXEC | SOCK_NONBLOCK)) != SOCK_STREAM)
		return fail(EPROTONOSUPPORT);

	int a[2], b[2];
	if (pipe(a) < 0) return -1;
	if (pipe(b) < 0) { __real_close(a[0]); __real_close(a[1]); return -1; }

	if (a[0] >= MAX_FDS || b[0] >= MAX_FDS) {
		__real_close(a[0]); __real_close(a[1]);
		__real_close(b[0]); __real_close(b[1]);
		return fail(EMFILE);
	}

	/* the reader drains the pipe without blocking */
	__real_fcntl(a[0], F_SETFL, O_NONBLOCK);
	__real_fcntl(b[0], F_SETFL, O_NONBLOCK);

	Guard guard;
	Channel *c = new Channel;
	c->end[0] = new Endpoint(*c, 0, a[1]);
	c->end[1] = new Endpoint(*c, 1, b[1]);
	c->end[0]->nonblocking = c->end[1]->nonblocking = (type & SOCK_NONBLOCK);
	register_fd(a[0], *c->end[0]);
	register_fd(b[0], *c->end[1]);
	sv[0] = a[0];
	sv[1] = b[0];
	TRACE("socketpair %d %d", sv[0], sv[1]);
	return 0;
}


ssize_t __wrap_sendmsg(int fd, struct msghdr const *msg, int flags)
{
	if (Endpoint *e = endpoint(fd)) return emulated_sendmsg(*e, msg);
	if (lookup(fd)) return fail(ENOTSOCK);
	return __real_sendmsg(fd, msg, flags);
}


ssize_t __wrap_recvmsg(int fd, struct msghdr *msg, int flags)
{
	if (Endpoint *e = endpoint(fd)) return emulated_recvmsg(*e, msg, flags, e->nonblocking);
	if (lookup(fd)) return fail(ENOTSOCK);
	return __real_recvmsg(fd, msg, flags);
}


ssize_t __wrap_send(int fd, void const *buf, size_t n, int flags)
{
	if (Endpoint *e = endpoint(fd)) {
		struct iovec iov { (void *)buf, n };
		Guard guard;
		return endpoint_send(*e, &iov, 1, nullptr, 0);
	}
	if (lookup(fd)) return fail(ENOTSOCK);
	return __real_send(fd, buf, n, flags);
}


ssize_t __wrap_recv(int fd, void *buf, size_t n, int flags)
{
	if (Endpoint *e = endpoint(fd)) {
		struct iovec iov { buf, n };
		struct msghdr msg { };
		msg.msg_iov = &iov; msg.msg_iovlen = 1;
		return emulated_recvmsg(*e, &msg, flags, e->nonblocking);
	}
	if (lookup(fd)) return fail(ENOTSOCK);
	return __real_recv(fd, buf, n, flags);
}


ssize_t __wrap_sendto(int fd, void const *buf, size_t n, int flags,
                      struct sockaddr const *addr, socklen_t len)
{
	if (lookup(fd)) return __wrap_send(fd, buf, n, flags);
	return __real_sendto(fd, buf, n, flags, addr, len);
}


ssize_t __wrap_recvfrom(int fd, void *buf, size_t n, int flags,
                        struct sockaddr *addr, socklen_t *len)
{
	if (lookup(fd)) {
		if (len) *len = 0;
		return __wrap_recv(fd, buf, n, flags);
	}
	return __real_recvfrom(fd, buf, n, flags, addr, len);
}


ssize_t __wrap_read(int fd, void *buf, size_t n)
{
	if (Endpoint *e = endpoint(fd)) {
		(void)e;
		return __wrap_recv(fd, buf, n, 0);
	}
	if (Shm *s = shm(fd)) {
		Guard guard;
		ssize_t r = shm_read(*s, buf, n, s->position);
		if (r > 0) s->position += r;
		return r;
	}
	return __real_read(fd, buf, n);
}


ssize_t __wrap_write(int fd, void const *buf, size_t n)
{
	if (endpoint(fd)) return __wrap_send(fd, buf, n, 0);
	if (Shm *s = shm(fd)) {
		Guard guard;
		ssize_t r = shm_write(*s, buf, n, s->position);
		if (r > 0) s->position += r;
		return r;
	}
	return __real_write(fd, buf, n);
}


ssize_t __wrap_readv(int fd, struct iovec const *iov, int iovcnt)
{
	if (Endpoint *e = endpoint(fd)) {
		struct msghdr msg { };
		msg.msg_iov = (struct iovec *)iov; msg.msg_iovlen = iovcnt;
		return emulated_recvmsg(*e, &msg, 0, e->nonblocking);
	}
	if (lookup(fd)) {
		ssize_t total = 0;
		for (int i = 0; i < iovcnt; i++) {
			ssize_t r = __wrap_read(fd, iov[i].iov_base, iov[i].iov_len);
			if (r < 0) return total ? total : r;
			total += r;
			if ((size_t)r < iov[i].iov_len) break;
		}
		return total;
	}
	return __real_readv(fd, iov, iovcnt);
}


ssize_t __wrap_writev(int fd, struct iovec const *iov, int iovcnt)
{
	if (Endpoint *e = endpoint(fd)) {
		Guard guard;
		return endpoint_send(*e, iov, iovcnt, nullptr, 0);
	}
	if (lookup(fd)) {
		ssize_t total = 0;
		for (int i = 0; i < iovcnt; i++) {
			ssize_t r = __wrap_write(fd, iov[i].iov_base, iov[i].iov_len);
			if (r < 0) return total ? total : r;
			total += r;
		}
		return total;
	}
	return __real_writev(fd, iov, iovcnt);
}


ssize_t __wrap_pread(int fd, void *buf, size_t n, off_t offset)
{
	if (Shm *s = shm(fd)) { Guard guard; return shm_read(*s, buf, n, offset); }
	if (lookup(fd)) return fail(ESPIPE);
	return __real_pread(fd, buf, n, offset);
}


ssize_t __wrap_pwrite(int fd, void const *buf, size_t n, off_t offset)
{
	if (Shm *s = shm(fd)) { Guard guard; return shm_write(*s, buf, n, offset); }
	if (lookup(fd)) return fail(ESPIPE);
	return __real_pwrite(fd, buf, n, offset);
}


void inproc_unix_hold_fd(int fd)
{
	if (fd >= 0 && fd < MAX_FDS) held[fd]++;
}


/*
 * Genode's libc polls with pointers to the file descriptors, which a close by
 * another thread frees under it. As on Linux, where a poll keeps the files of
 * its descriptors, a descriptor that a poll waits for is closed when the poll
 * returns.
 */
static pthread_mutex_t poll_mutex = PTHREAD_MUTEX_INITIALIZER;
static unsigned        polling[MAX_FDS];
static bool            close_deferred[MAX_FDS];

static void poll_begin(struct pollfd const *fds, nfds_t n)
{
	pthread_mutex_lock(&poll_mutex);
	for (nfds_t i = 0; i < n; i++)
		if (fds[i].fd >= 0 && fds[i].fd < MAX_FDS) polling[fds[i].fd]++;
	pthread_mutex_unlock(&poll_mutex);
}

static void poll_end(struct pollfd const *fds, nfds_t n)
{
	std::vector<int> to_close;
	pthread_mutex_lock(&poll_mutex);
	for (nfds_t i = 0; i < n; i++) {
		int const fd = fds[i].fd;
		if (fd < 0 || fd >= MAX_FDS) continue;
		if (--polling[fd] == 0 && close_deferred[fd]) {
			close_deferred[fd] = false;
			to_close.push_back(fd);
		}
	}
	pthread_mutex_unlock(&poll_mutex);
	for (int fd : to_close) __real_close(fd);
}

/*
 * The libc's poll, with only the descriptors it knows: its poll of sockets
 * takes a negative or closed descriptor for a valid one. Those have no events
 * or, if closed, POLLNVAL, as POSIX says.
 */
static int real_poll(struct pollfd *fds, nfds_t n, int timeout)
{
	std::vector<struct pollfd> valid;
	std::vector<nfds_t>        index;
	int invalid = 0;
	for (nfds_t i = 0; i < n; i++) {
		fds[i].revents = 0;
		if (fds[i].fd < 0) continue;
		if (__real_fcntl(fds[i].fd, F_GETFD) < 0) {
			fds[i].revents = POLLNVAL;
			invalid++;
			continue;
		}
		valid.push_back(fds[i]);
		index.push_back(i);
	}

	poll_begin(valid.data(), valid.size());
	int const result = __real_poll(valid.data(), valid.size(), invalid ? 0 : timeout);
	poll_end(valid.data(), valid.size());
	if (result < 0) return result;

	for (size_t j = 0; j < valid.size(); j++)
		fds[index[j]].revents = valid[j].revents;
	return result + invalid;
}


static int close_unless_polled(int fd)
{
	pthread_mutex_lock(&poll_mutex);
	bool const defer = fd >= 0 && fd < MAX_FDS && polling[fd];
	if (defer) close_deferred[fd] = true;
	pthread_mutex_unlock(&poll_mutex);
	return defer ? 0 : __real_close(fd);
}


int __wrap_close(int fd)
{
	if (fd >= 0 && fd < MAX_FDS) {
		int h = held[fd].load();
		while (h > 0)
			if (held[fd].compare_exchange_weak(h, h - 1)) return 0;
	}

	Object *o = lookup(fd);
	if (!o) return close_unless_polled(fd);

	std::vector<int> to_close;
	{
		Guard guard;
		if (lookup(fd) != o) return fail(EBADF);
		release_locked(fd, *o, to_close);
	}
	close_unless_polled(fd);
	for (int queued : to_close) __wrap_close(queued);
	return 0;
}


int __wrap_dup(int fd)
{
	if (!lookup(fd)) return __real_dup(fd);
	Guard guard;
	return dup_locked(fd);
}


int __wrap_dup2(int fd, int to)
{
	if (fd == to) return to;
	if (!lookup(fd) && !lookup(to)) return __real_dup2(fd, to);
	if (to < 0 || to >= MAX_FDS) return fail(EBADF);

	if (lookup(to)) __wrap_close(to);

	Guard guard;
	int const result = __real_dup2(fd, to);
	if (result < 0) return result;
	if (Object *o = lookup(fd)) register_fd(result, *o);
	return result;
}


int __wrap_fcntl(int fd, int cmd, ...)
{
	va_list ap;
	va_start(ap, cmd);
	intptr_t const arg = va_arg(ap, intptr_t);
	va_end(ap);

	Object *o = lookup(fd);
	if (!o) return __real_fcntl(fd, cmd, arg);

	switch (cmd) {
	case F_GETFL:
		return O_RDWR | (o->nonblocking ? O_NONBLOCK : 0);
	case F_SETFL:
		{ Guard guard; o->nonblocking = arg & O_NONBLOCK; }
		return 0;
	case F_GETFD:
	case F_SETFD:
		return 0;
	case F_DUPFD:
	case F_DUPFD_CLOEXEC:
		return __wrap_dup(fd);
	default:
		return fail(EINVAL);
	}
}


int __wrap_ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	va_start(ap, request);
	void *arg = va_arg(ap, void *);
	va_end(ap);

	Object *o = lookup(fd);
	if (!o) {
		/* Genode's libc knows FIONBIO for sockets only, the flag of fcntl does it for all */
		if (request == FIONBIO) {
			int flags = __real_fcntl(fd, F_GETFL, 0);
			if (flags < 0) return -1;
			flags = *(int *)arg ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
			return __real_fcntl(fd, F_SETFL, flags);
		}
		return __real_ioctl(fd, request, arg);
	}

	if (request == FIONREAD) {
		Guard guard;
		int count = 0;
		if (Endpoint *e = endpoint(fd))
			for (Segment const &s : e->channel.queue[e->side])
				count += s.bytes.size() - s.offset;
		*(int *)arg = count;
		return 0;
	}
	if (request == FIONBIO) {
		Guard guard;
		o->nonblocking = *(int *)arg;
		return 0;
	}
	return fail(ENOTTY);
}


/* fill in the events of the emulated descriptors, with the lock held */
static int emulated_events(struct pollfd *fds, nfds_t n)
{
	int ready = 0;
	for (nfds_t i = 0; i < n; i++) {
		Object *o = lookup(fds[i].fd);
		if (!o) continue;

		short revents = 0;
		if (o->kind == Object::Kind::SHM) {
			revents = fds[i].events & (POLLIN | POLLOUT);
		} else {
			Endpoint &e = static_cast<Endpoint &>(*o);
			Channel  &c = e.channel;
			if (readable(c, e.side)) revents |= fds[i].events & (POLLIN | POLLRDNORM);
			bool const peer_gone = c.closed[!e.side];
			if (peer_gone || c.shut_write[!e.side]) revents |= POLLHUP;
			if (!peer_gone && !c.shut_write[e.side])
				revents |= fds[i].events & (POLLOUT | POLLWRNORM);
		}
		fds[i].revents = revents;
		if (revents) ready++;
	}
	return ready;
}


int __wrap_poll(struct pollfd *fds, nfds_t n, int timeout)
{
	bool any = false;
	for (nfds_t i = 0; i < n && !any; i++) any = lookup(fds[i].fd);
	if (!any) return real_poll(fds, n, timeout);

	int ready;
	{ Guard guard; ready = emulated_events(fds, n); }

	/* the emulated endpoints wait for the byte of their pipe */
	std::vector<struct pollfd> native(fds, fds + n);
	for (struct pollfd &p : native) {
		Object *o = lookup(p.fd);
		if (!o) continue;
		if (o->kind == Object::Kind::SHM) p.fd = -1;
		else p.events = POLLIN;
	}

	if (debug_enabled() && !ready) {
		char list[128]; int len = 0;
		for (nfds_t i = 0; i < n && len < 100; i++)
			len += snprintf(list + len, sizeof(list) - len, " %d%s/%x", fds[i].fd, lookup(fds[i].fd) ? "e" : "", fds[i].events);
		TRACE("poll%s timeout %d", list, timeout);
	}
	int const result = real_poll(native.data(), n, ready ? 0 : timeout);
	if (result < 0) return result;

	Guard guard;
	ready = emulated_events(fds, n);
	for (nfds_t i = 0; i < n; i++) {
		if (lookup(fds[i].fd)) continue;
		fds[i].revents = native[i].revents;
		if (fds[i].revents) ready++;
	}
	return ready;
}


int __wrap_ppoll(struct pollfd *fds, nfds_t n, struct timespec const *timeout,
                 sigset_t const *sigmask)
{
	(void)sigmask;

	int ms = -1;
	if (timeout) {
		long long const total = (long long)timeout->tv_sec * 1000
		                      + (timeout->tv_nsec + 999999) / 1000000;
		ms = total > INT32_MAX ? INT32_MAX : (int)total;
	}
	return __wrap_poll(fds, n, ms);
}


int __wrap_shutdown(int fd, int how)
{
	Endpoint *e = endpoint(fd);
	if (!e) {
		if (lookup(fd)) return fail(ENOTSOCK);
		return __real_shutdown(fd, how);
	}
	Guard guard;
	Channel &c = e->channel;
	if (how == SHUT_RD || how == SHUT_RDWR) c.shut_read[e->side]  = true;
	if (how == SHUT_WR || how == SHUT_RDWR) c.shut_write[e->side] = true;
	update_signal(c, 0);
	update_signal(c, 1);
	pthread_cond_broadcast(&cond);
	return 0;
}


int __wrap_setsockopt(int fd, int level, int name, void const *value, socklen_t len)
{
	if (endpoint(fd)) return 0;
	if (lookup(fd)) return fail(ENOTSOCK);
	return __real_setsockopt(fd, level, name, value, len);
}


int __wrap_getsockopt(int fd, int level, int name, void *value, socklen_t *len)
{
	if (endpoint(fd)) {
		int v = 0;
		if (level == SOL_SOCKET && name == SO_TYPE) v = SOCK_STREAM;
		if (level == SOL_SOCKET && (name == SO_SNDBUF || name == SO_RCVBUF)) v = 1 << 20;
		if (value && len && *len >= sizeof(int)) { memcpy(value, &v, sizeof(int)); *len = sizeof(int); }
		return 0;
	}
	if (lookup(fd)) return fail(ENOTSOCK);
	return __real_getsockopt(fd, level, name, value, len);
}


int __wrap_fstat(int fd, struct stat *st)
{
	Object *o = lookup(fd);
	if (!o) return __real_fstat(fd, st);

	memset(st, 0, sizeof(*st));
	st->st_blksize = PAGE;
	if (o->kind == Object::Kind::ENDPOINT) {
		st->st_mode = S_IFSOCK | 0600;
	} else {
		Guard guard;
		Shm &s = static_cast<Shm &>(*o);
		st->st_mode   = S_IFREG | 0600;
		st->st_size   = s.size;
		st->st_blocks = (s.size + 511) / 512;
	}
	return 0;
}


int __wrap_ftruncate(int fd, off_t size)
{
	if (Shm *s = shm(fd)) {
		if (size < 0) return fail(EINVAL);
		Guard guard;
		return resize(*s, size);
	}
	if (lookup(fd)) return fail(EINVAL);
	return __real_ftruncate(fd, size);
}


off_t __wrap_lseek(int fd, off_t offset, int whence)
{
	Shm *s = shm(fd);
	if (!s) {
		if (lookup(fd)) return fail(ESPIPE);
		return __real_lseek(fd, offset, whence);
	}

	Guard guard;
	off_t base;
	switch (whence) {
	case SEEK_SET: base = 0;           break;
	case SEEK_CUR: base = s->position; break;
	case SEEK_END: base = s->size;     break;
#ifdef SEEK_DATA
	case SEEK_DATA: return offset < (off_t)s->size ? offset : fail(ENXIO);
	case SEEK_HOLE: return offset < (off_t)s->size ? (off_t)s->size : fail(ENXIO);
#endif
	default: return fail(EINVAL);
	}
	if (base + offset < 0) return fail(EINVAL);
	s->position = base + offset;
	return s->position;
}


void *__wrap_mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset)
{
	void *reserved;
	if (Inproc_unix::reservation_mmap(addr, len, prot, flags, &reserved))
		return reserved;

	Shm *s = (flags & MAP_ANONYMOUS) ? nullptr : shm(fd);
	if (!s) {
		if (!(flags & MAP_ANONYMOUS) && lookup(fd)) { errno = ENODEV; return MAP_FAILED; }
		return __real_mmap(addr, len, prot, flags, fd, offset);
	}

	if (offset < 0 || len == 0) { errno = EINVAL; return MAP_FAILED; }

	Guard guard;
	if (!mappings) mappings = new std::map<uintptr_t, Mapping>;

	if (flags & MAP_PRIVATE) {
		void *copy = __real_mmap(nullptr, len, PROT_READ | PROT_WRITE,
		                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (copy == MAP_FAILED) return MAP_FAILED;
		if ((size_t)offset < s->size) {
			size_t const n = (len < s->size - offset) ? len : s->size - offset;
			memcpy(copy, s->mem + offset, n);
		}
		(*mappings)[(uintptr_t)copy] = Mapping { nullptr, len, true, 1 };
		return copy;
	}

	if (reserve(*s, offset + len) < 0) { errno = ENOMEM; return MAP_FAILED; }
	s->mappings++;
	void *result = s->mem + offset;
	auto const existing = mappings->find((uintptr_t)result);
	if (existing != mappings->end() && existing->second.shm == s) {
		existing->second.count++;
		if (len > existing->second.size) existing->second.size = len;
	} else {
		(*mappings)[(uintptr_t)result] = Mapping { s, len, false, 1 };
	}
	return result;
}


int __wrap_munmap(void *addr, size_t len)
{
	if (Inproc_unix::reservation_munmap(addr, len))
		return 0;

	{
		Guard guard;
		if (mappings) {
			auto it = mappings->find((uintptr_t)addr);
			if (it != mappings->end()) {
				Mapping const m = it->second;
				if (it->second.count > 1)
					it->second.count--;
				else
					mappings->erase(it);
				if (m.priv) return __real_munmap(addr, m.size);
				Shm &s = *m.shm;
				s.mappings--;
				if (!s.mappings && s.fds.empty() && !s.linked) {
					if (s.mem) __real_munmap(s.mem, s.capacity);
					delete &s;
				}
				return 0;
			}
			/* a part of a mapping of shared memory stays */
			auto above = mappings->upper_bound((uintptr_t)addr);
			if (above != mappings->begin()) {
				--above;
				if ((uintptr_t)addr < above->first + above->second.size)
					return 0;
			}
		}
	}
	return __real_munmap(addr, len);
}


int memfd_create(char const *, unsigned)
{
	int const fd = create_placeholder();
	if (fd < 0) return -1;
	Guard guard;
	register_fd(fd, *new Shm);
	return fd;
}


int __wrap_shm_open(char const *name, int oflag, mode_t)
{
	bool const anonymous = (name == SHM_ANON);

	Guard guard;
	if (!shm_names) shm_names = new std::map<std::string, Shm *>;

	Shm *s = nullptr;
	if (!anonymous) {
		auto it = shm_names->find(name);
		if (it != shm_names->end()) {
			if ((oflag & O_CREAT) && (oflag & O_EXCL)) return fail(EEXIST);
			s = it->second;
		} else if (!(oflag & O_CREAT)) {
			return fail(ENOENT);
		}
	}

	int const fd = create_placeholder();
	if (fd < 0) return -1;

	if (!s) {
		s = new Shm;
		if (!anonymous) {
			s->name   = name;
			s->linked = true;
			(*shm_names)[name] = s;
		}
	}
	if (oflag & O_TRUNC) resize(*s, 0);
	register_fd(fd, *s);
	return fd;
}


int __wrap_shm_unlink(char const *name)
{
	Guard guard;
	if (!shm_names) return fail(ENOENT);
	auto it = shm_names->find(name);
	if (it == shm_names->end()) return fail(ENOENT);
	Shm &s = *it->second;
	shm_names->erase(it);
	s.linked = false;
	if (s.fds.empty() && !s.mappings) {
		if (s.mem) __real_munmap(s.mem, s.capacity);
		delete &s;
	}
	return 0;
}

} /* extern "C" */
