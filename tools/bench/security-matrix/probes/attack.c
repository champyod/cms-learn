#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void busy_wait_ms(double ms) {
  double end = now_ms() + ms;
  while (now_ms() < end) {
  }
}

static int mode_forkbomb(void) {
  int forked = 0;
  for (int i = 0; i < 512; i++) {
    pid_t pid = fork();
    if (pid == 0) {
      busy_wait_ms(30000.0);
      _exit(0);
    }
    if (pid < 0) {
      break;
    }
    forked++;
  }
  printf("forked=%d\n", forked);
  fflush(stdout);
  if (forked >= 512) {
    printf("FORKBOMB_ESCAPED\n");
  }
  return 0;
}

static int mode_network(void) {
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    printf("network=blocked reason=socket errno=%d\n", errno);
    return 0;
  }
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof addr);
  addr.sin_family = AF_INET;
  addr.sin_port = htons(443);
  inet_pton(AF_INET, "198.51.100.1", &addr.sin_addr);
  if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0) {
    printf("network=connected\n");
  } else {
    printf("network=blocked reason=connect errno=%d\n", errno);
  }
  return 0;
}

static int mode_mle(void) {
  size_t bytes = (size_t)1024 * 1024 * 1024;
  char *block = malloc(bytes);
  if (block == NULL) {
    printf("mle=failed\n");
    return 0;
  }
  for (size_t i = 0; i < bytes; i += 4096) {
    block[i] = (char)(i & 0xff);
  }
  printf("ALLOCATED\n");
  return 0;
}

static int mode_tle(void) {
  printf("TLE_STARTED\n");
  fflush(stdout);
  busy_wait_ms(30000.0);
  printf("TLE_FINISHED\n");
  return 0;
}

static int mode_sigsys(void) {
  if (symlink("/etc/hostname", "/work/escape-link") == 0) {
    printf("SYS_ALLOWED\n");
  } else {
    printf("SYS_REFUSED errno=%d\n", errno);
  }
  return 0;
}

int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "";
  if (strcmp(mode, "forkbomb") == 0) {
    return mode_forkbomb();
  }
  if (strcmp(mode, "network") == 0) {
    return mode_network();
  }
  if (strcmp(mode, "mle") == 0) {
    return mode_mle();
  }
  if (strcmp(mode, "tle") == 0) {
    return mode_tle();
  }
  if (strcmp(mode, "sigsys") == 0) {
    return mode_sigsys();
  }
  fprintf(stderr, "unknown mode: %s\n", mode);
  return 2;
}
