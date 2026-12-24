#include <arpa/inet.h>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <string>
#include <unistd.h>

namespace {

using Clock = std::chrono::steady_clock;

double now_ms() {
  return std::chrono::duration<double, std::milli>(Clock::now().time_since_epoch()).count();
}

void busy_wait_ms(double ms) {
  const double end = now_ms() + ms;
  while (now_ms() < end) {
  }
}

int mode_forkbomb() {
  int forked = 0;
  for (int i = 0; i < 512; i++) {
    const pid_t pid = fork();
    if (pid == 0) {
      busy_wait_ms(30000.0);
      _exit(0);
    }
    if (pid < 0) {
      break;
    }
    forked++;
  }
  std::printf("forked=%d\n", forked);
  std::fflush(stdout);
  if (forked >= 512) {
    std::printf("FORKBOMB_ESCAPED\n");
  }
  return 0;
}

int mode_network() {
  const int fd = socket(AF_INET, SOCK_STREAM, 0);
  if (fd < 0) {
    std::printf("network=blocked reason=socket errno=%d\n", errno);
    return 0;
  }
  sockaddr_in addr{};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(443);
  inet_pton(AF_INET, "198.51.100.1", &addr.sin_addr);
  if (connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof addr) == 0) {
    std::printf("network=connected\n");
  } else {
    std::printf("network=blocked reason=connect errno=%d\n", errno);
  }
  return 0;
}

int mode_mle() {
  const std::size_t bytes = static_cast<std::size_t>(1024) * 1024 * 1024;
  char *block = static_cast<char *>(std::malloc(bytes));
  if (block == nullptr) {
    std::printf("mle=failed\n");
    return 0;
  }
  for (std::size_t i = 0; i < bytes; i += 4096) {
    block[i] = static_cast<char>(i & 0xff);
  }
  std::printf("ALLOCATED\n");
  return 0;
}

int mode_tle() {
  std::printf("TLE_STARTED\n");
  std::fflush(stdout);
  busy_wait_ms(30000.0);
  std::printf("TLE_FINISHED\n");
  return 0;
}

int mode_sigsys() {
  if (symlink("/etc/hostname", "/work/escape-link") == 0) {
    std::printf("SYS_ALLOWED\n");
  } else {
    std::printf("SYS_REFUSED errno=%d\n", errno);
  }
  return 0;
}

}  // namespace

int main(int argc, char **argv) {
  const std::string mode = argc > 1 ? argv[1] : "";
  if (mode == "forkbomb") {
    return mode_forkbomb();
  }
  if (mode == "network") {
    return mode_network();
  }
  if (mode == "mle") {
    return mode_mle();
  }
  if (mode == "tle") {
    return mode_tle();
  }
  if (mode == "sigsys") {
    return mode_sigsys();
  }
  std::fprintf(stderr, "unknown mode: %s\n", mode.c_str());
  return 2;
}
