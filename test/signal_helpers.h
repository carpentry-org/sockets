/* Helpers for the tests in which signals arrive during a call */
#ifndef SIGNAL_TEST_HELPERS_H
#define SIGNAL_TEST_HELPERS_H

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t signal_test_seen = 0;

static void signal_test_set_timer(int ms) {
  struct itimerval t;
  memset(&t, 0, sizeof(t));
  t.it_value.tv_usec = t.it_interval.tv_usec = ms * 1000;
  setitimer(ITIMER_REAL, &t, NULL);
}

/* Goes quiet after 3 s, so a call that every signal restarts ends as well. */
static void signal_test_on_alarm(int sig) {
  if (++signal_test_seen >= 60) signal(sig, SIG_IGN);
}

void SignalTest_start_() {
  signal_test_seen = 0;
  signal(SIGALRM, signal_test_on_alarm);
  signal_test_set_timer(50);
}

/* One signal, after 50 ms. */
void SignalTest_once_() {
  SignalTest_start_();
  ualarm(50000, 0);
}

/* Returns how many signals arrived since the start. */
int SignalTest_stop_() {
  signal_test_set_timer(0);
  signal(SIGALRM, SIG_IGN);
  return signal_test_seen;
}

int SignalTest_now_() {
  struct timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return (int)((t.tv_sec % 100000) * 1000 + t.tv_nsec / 1000000);
}

/* A child that acts after ms milliseconds and is gone after 10 s at most. */
static int signal_test_fork(int ms) {
  int pid = (int)fork();
  if (pid == 0) {
    signal(SIGALRM, SIG_DFL);
    alarm(10);
    usleep(ms * 1000);
  }
  return pid;
}

int SignalTest_write_MINUS_later_(int fd, int ms) {
  int pid = signal_test_fork(ms);
  if (pid == 0) _exit(write(fd, "late\n", 5) == 5 ? 0 : 1);
  return pid;
}

int SignalTest_datagram_MINUS_later_(int port, int ms) {
  struct sockaddr_in to;
  memset(&to, 0, sizeof(to));
  to.sin_family = AF_INET;
  to.sin_port = htons((unsigned short)port);
  to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int pid = signal_test_fork(ms);
  if (pid == 0) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    _exit(sendto(fd, "late\n", 5, 0, (struct sockaddr*)&to, sizeof(to)) == 5
              ? 0 : 1);
  }
  return pid;
}

/* The child fails unless it reads exactly the expected bytes. */
int SignalTest_read_MINUS_later_(int fd, int ms, int pauses, Array* expected) {
  int pid = signal_test_fork(0);
  if (pid == 0) {
    char buf[4096];
    size_t got = 0, all = (size_t)expected->len;
    while (got < all) {
      if (pauses-- > 0) usleep(ms * 1000);
      ssize_t n = read(fd, buf, sizeof(buf));
      if (n <= 0 || got + (size_t)n > all ||
          memcmp(buf, (char*)expected->data + got, (size_t)n) != 0)
        _exit(1);
      got += (size_t)n;
    }
    _exit(0);
  }
  return pid;
}

/* Whether the child did its part and signals arrived until then. */
bool SignalTest_finish_(int pid) {
  int status = 1;
  if (pid > 0) {
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR);
  }
  return SignalTest_stop_() > 0 && pid > 0 && WIFEXITED(status) &&
         WEXITSTATUS(status) == 0;
}

/* Whether a signal starts a blocked send, and its time limit, again. */
bool SignalTest_send_MINUS_restarts_() {
#ifdef __linux__
  return false;
#else
  return true;
#endif
}

#endif
