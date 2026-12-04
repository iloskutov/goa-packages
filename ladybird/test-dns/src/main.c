/*
 * \brief  Test of the libc's name resolution with the socket file system
 * \date   2026-11-30
 *
 * SPDX-License-Identifier: MIT
 */

#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <resolv.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <poll.h>

static void lookup(char const *name, int family)
{
	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family   = family;
	hints.ai_socktype = SOCK_STREAM;
	int r = getaddrinfo(name, NULL, &hints, &res);
	printf("getaddrinfo(%s, family %d): %d (%s), errno %d\n", name, family, r, r ? gai_strerror(r) : "ok", errno);
	for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
		char buf[64];
		void *addr = ai->ai_family == AF_INET ? (void *)&((struct sockaddr_in *)ai->ai_addr)->sin_addr
		                                      : (void *)&((struct sockaddr_in6 *)ai->ai_addr)->sin6_addr;
		inet_ntop(ai->ai_family, addr, buf, sizeof(buf));
		printf("  address %s\n", buf);
	}
	if (res) freeaddrinfo(res);
}

int main(void)
{
	sleep(3);
	unsigned char answer[512];
	int n = res_query("example.com", 1 /* C_IN */, 1 /* T_A */, answer, sizeof(answer));
	printf("res_query: %d, h_errno %d, errno %d\n", n, h_errno, errno);
	lookup("example.com", AF_INET);
	lookup("example.com", AF_UNSPEC);
	struct hostent *he = gethostbyname("example.com");
	printf("gethostbyname: %s, h_errno %d\n", he ? "ok" : "failed", h_errno);

	/* a connection to github.com:443 as curl makes it: non-blocking, poll for writable */
	struct addrinfo hints, *res = NULL;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
	int r = getaddrinfo("github.com", "443", &hints, &res);
	printf("getaddrinfo(github.com): %d\n", r);
	if (r) return 1;
	int fd = socket(res->ai_family, res->ai_socktype | SOCK_NONBLOCK, res->ai_protocol);
	printf("socket: %d errno %d\n", fd, errno);
	int flags = fcntl(fd, F_GETFL, 0);
	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	r = connect(fd, res->ai_addr, res->ai_addrlen);
	printf("connect: %d errno %d (%s)\n", r, errno, strerror(errno));
	/* what curl sees: polls without waiting right after the connect */
	for (int i = 0; i < 20; i++) {
		struct pollfd q = { fd, POLLOUT, 0 };
		int rq = poll(&q, 1, 0);
		printf("poll(0) #%d: %d revents %#x\n", i, rq, q.revents);
		if (rq) break;
		usleep(2000);
	}
	struct pollfd p = { fd, POLLOUT, 0 };
	r = poll(&p, 1, 5000);
	int err = 0; socklen_t len = sizeof(err);
	getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
	printf("poll: %d revents %#x, SO_ERROR %d (%s)\n", r, p.revents, err, strerror(err));

	/* libcurl on its own */
	curl_global_trace("all");
	CURL *curl = curl_easy_init();
	curl_easy_setopt(curl, CURLOPT_URL, "https://github.com/");
	curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
	curl_easy_setopt(curl, CURLOPT_NOBODY, 1L);
	CURLcode cr = curl_easy_perform(curl);
	long code = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
	printf("curl: %d (%s), HTTP %ld\n", cr, curl_easy_strerror(cr), code);
	return 0;
}
