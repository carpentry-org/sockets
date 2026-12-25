#ifndef CARP_SOCK_COMMON_H
#define CARP_SOCK_COMMON_H

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define SOCK_BUF_SIZE 4096

/* A write to a peer that has closed/reset the connection otherwise raises
   SIGPIPE, which by default kills the whole process. Ignore it at load so
   send/write return EPIPE instead. Runs before main via the constructor. */
__attribute__((constructor))
static void carp_sock_ignore_sigpipe(void) {
  signal(SIGPIPE, SIG_IGN);
}

/* getaddrinfo reports through its return code and leaves errno alone, so a
   resolution failure cannot be told from a connect failure by errno, and
   reporting strerror(errno) there prints whatever happened to be left over.
   The connect paths stash the code here instead. */
static int sock_last_gai = 0;

__attribute__((unused))
static String sock_gai_string() {
  const char* msg = gai_strerror(sock_last_gai);
  size_t len = strlen(msg);
  String s = CARP_MALLOC(len + 1);
  memcpy(s, msg, len + 1);
  return s;
}

__attribute__((unused))
static String sock_error_string() {
  const char* msg = strerror(errno);
  size_t len = strlen(msg);
  String s = CARP_MALLOC(len + 1);
  memcpy(s, msg, len + 1);
  return s;
}

__attribute__((unused))
static String sockaddr_to_string(struct sockaddr_storage* addr, socklen_t len) {
  char buf[INET6_ADDRSTRLEN];
  buf[0] = '\0';
  if (addr->ss_family == AF_INET) {
    struct sockaddr_in* v4 = (struct sockaddr_in*)addr;
    inet_ntop(AF_INET, &v4->sin_addr, buf, sizeof(buf));
  } else if (addr->ss_family == AF_INET6) {
    struct sockaddr_in6* v6 = (struct sockaddr_in6*)addr;
    inet_ntop(AF_INET6, &v6->sin6_addr, buf, sizeof(buf));
  }
  size_t slen = strlen(buf);
  String s = CARP_MALLOC(slen + 1);
  memcpy(s, buf, slen + 1);
  return s;
}

__attribute__((unused))
static int sockaddr_port(struct sockaddr_storage* addr) {
  if (addr->ss_family == AF_INET) {
    return ntohs(((struct sockaddr_in*)addr)->sin_port);
  } else if (addr->ss_family == AF_INET6) {
    return ntohs(((struct sockaddr_in6*)addr)->sin6_port);
  }
  return 0;
}

/* Resolves host:port to a sockaddr_storage, preferring a candidate of family
   prefer_family (AF_UNSPEC for no preference, falling back to the first
   candidate). Returns 0 on success, -1 on error. */
__attribute__((unused))
static int resolve_address(const char* host, int port, int socktype,
                           int prefer_family, struct sockaddr_storage* out,
                           socklen_t* out_len) {
  struct addrinfo hints, *result, *rp, *chosen;
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%d", port);

  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = socktype;
  hints.ai_flags = AI_ADDRCONFIG;

  if (getaddrinfo(host, port_str, &hints, &result) != 0) return -1;
  if (!result) return -1;

  chosen = result;
  for (rp = result; rp != NULL; rp = rp->ai_next) {
    if (rp->ai_family == prefer_family) {
      chosen = rp;
      break;
    }
  }

  memcpy(out, chosen->ai_addr, chosen->ai_addrlen);
  *out_len = chosen->ai_addrlen;
  freeaddrinfo(result);
  return 0;
}

/* Creates and binds a socket for host:port, trying every candidate
   getaddrinfo returns and failing only when all of them do. Returns the
   bound fd and fills out/out_len with its address, or returns -1. */
__attribute__((unused))
static int bind_address(const char* host, int port, int socktype,
                        struct sockaddr_storage* out, socklen_t* out_len) {
  struct addrinfo hints, *result, *rp;
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%d", port);

  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = socktype;
  hints.ai_flags = AI_ADDRCONFIG | AI_PASSIVE;

  if (getaddrinfo(host, port_str, &hints, &result) != 0) return -1;
  if (!result) return -1;

  for (rp = result; rp != NULL; rp = rp->ai_next) {
    int fd = socket(rp->ai_family, rp->ai_socktype, rp->ai_protocol);
    if (fd < 0) continue;

    if (socktype == SOCK_STREAM) {
      int opt = 1;
      setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
      setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif
    }

    if (bind(fd, rp->ai_addr, rp->ai_addrlen) == 0) {
      memcpy(out, rp->ai_addr, rp->ai_addrlen);
      *out_len = rp->ai_addrlen;
      freeaddrinfo(result);
      return fd;
    }

    /* close() may overwrite the bind() errno the caller reports */
    int err = errno;
    close(fd);
    errno = err;
  }

  freeaddrinfo(result);
  return -1;
}

/* Ensure buf has at least SOCK_BUF_SIZE bytes free for appending.
   Returns 0 on success, -1 on allocation failure. */
__attribute__((unused))
static int buf_grow_for_read(Array* buf) {
  if (buf->capacity - buf->len >= (size_t)SOCK_BUF_SIZE) return 0;
  size_t new_cap = (buf->len + (size_t)SOCK_BUF_SIZE) * 2;
  void *grown = CARP_REALLOC(buf->data, new_cap);
  if (!grown) return -1;
  buf->data = grown;
  buf->capacity = new_cap;
  return 0;
}

/* Ensure buf has at least min_cap total capacity.
   Returns 0 on success, -1 on allocation failure. */
__attribute__((unused))
static int buf_ensure(Array* buf, size_t min_cap) {
  if (buf->capacity >= min_cap) return 0;
  void *grown = CARP_REALLOC(buf->data, min_cap);
  if (!grown) return -1;
  buf->data = grown;
  buf->capacity = min_cap;
  return 0;
}

static long long sock_now_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* poll on one fd until `end`, whatever signals arrive. */
__attribute__((unused))
static int sock_poll_until(int fd, short events, long long end) {
  struct pollfd p = { .fd = fd, .events = events };
  int n;
  do {
    long long left = end - sock_now_ms();
    n = poll(&p, 1, left < 0 ? 0 : left > INT_MAX ? INT_MAX : (int)left);
  } while (n < 0 && errno == EINTR);
  return n;
}

/* Returns 1 when fd is ready, 0 if it has no limit, -1 with errno set. */
static int sock_wait_rest(int fd, short events, int limit, long long start) {
  struct timeval tv = { 0, 0 };
  socklen_t len = sizeof(tv);
  if (getsockopt(fd, SOL_SOCKET, limit, &tv, &len) != 0) return -1;
  if (tv.tv_sec == 0 && tv.tv_usec == 0) return 0;
  int n = sock_poll_until(fd, events,
                          start + tv.tv_sec * 1000LL + tv.tv_usec / 1000);
  if (n == 0) errno = EAGAIN;
  return n > 0 ? 1 : -1;
}

/* Other systems restart a read after a signal, and its time limit with it. */
#ifdef __linux__
#define SOCK_READ_FLAGS 0
#else
#define SOCK_READ_FLAGS MSG_DONTWAIT
#endif

/* recvfrom, but a signal neither ends nor extends a read with a time limit. */
__attribute__((unused))
static ssize_t sock_read(int fd, void* buf, size_t len, struct sockaddr* from,
                         socklen_t* from_len) {
  long long start = sock_now_ms();
  int flags = SOCK_READ_FLAGS;
  for (;;) {
    ssize_t n = recvfrom(fd, buf, len, flags, from, from_len);
    int blocked = n < 0 && errno == EAGAIN && flags &&
                  !(fcntl(fd, F_GETFL) & O_NONBLOCK);
    if (n >= 0 || (errno != EINTR && !blocked)) return n;
    int ready = sock_wait_rest(fd, POLLIN, SO_RCVTIMEO, start);
    if (ready < 0 || (ready == 0 && !blocked)) return -1;
    if (ready == 0) flags = 0;
  }
}

/* One send, which goes on after a signal. Returns the count sent or -1. */
__attribute__((unused))
static ssize_t send_once(int fd, const char* data, size_t len) {
  long long start = sock_now_ms();
  ssize_t n;
  do {
    n = send(fd, data, len, 0);
  } while (n < 0 && errno == EINTR &&
           sock_wait_rest(fd, POLLOUT, SO_SNDTIMEO, start) >= 0);
#ifdef __linux__
  /* On Linux poll and a blocked send wait for more room than a new send */
  if (n < 0 && errno == EAGAIN) n = send(fd, data, len, MSG_DONTWAIT);
#endif
  return n;
}

/* Send all bytes, looping on partial writes. Returns total sent or -1. */
__attribute__((unused))
static ssize_t send_all(int fd, const char* data, size_t len) {
  size_t sent = 0;
  while (sent < len) {
    ssize_t n = send_once(fd, data + sent, len - sent);
    if (n <= 0) return -1;
    sent += n;
  }
  return (ssize_t)sent;
}

#endif
