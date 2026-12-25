#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <fcntl.h>
#include <sys/syscall.h>

#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <unistd.h>

#include "logging.h"

#include "ptrace_clear.h"

static bool seccomp_filters_visible(void) {
  int fd = open("/proc/self/status", O_RDONLY | O_CLOEXEC);
  if (fd == -1) {
    PLOGE("open /proc/self/status");

    return true;
  }

  char buf[4096];
  bool found = false;
  size_t carry = 0;

  while (1) {
    ssize_t n = TEMP_FAILURE_RETRY(read(fd, buf + carry, sizeof(buf) - 1 - carry));
    if (n <= 0) break;

    size_t total = carry + (size_t)n;
    buf[total] = '\0';

    if (strstr(buf, "\nSeccomp_filters:") != NULL ||
        strncmp(buf, "Seccomp_filters:", sizeof("Seccomp_filters:") - 1) == 0) {
      found = true;
      break;
    }

    size_t keep = sizeof("\nSeccomp_filters:") - 1;
    if (total > keep) {
      memmove(buf, buf + total - keep, keep);
      carry = keep;
    } else {
      carry = total;
    }
  }

  close(fd);
  memset(buf, 0, sizeof(buf));
  __asm__ volatile("" : : "r"(buf) : "memory");

  return found;
}

void perform_ptrace_message_clear(void) {
  /* INFO: Since kernel 5.10, Seccomp filters are visible, making hiding via seccomp event unusable */
  if (seccomp_filters_visible()) {
    LOGW("Seccomp filters are visible, cannot clear stale ptrace_message");

    return;
  }

  int rnd_fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
  if (rnd_fd == -1) {
    PLOGE("open /dev/urandom");

    return;
  }

  /* INFO: Randomize args so userspace apps cannot trigger it directly */
  uint32_t args[4] = { 0 };
  if (TEMP_FAILURE_RETRY(read(rnd_fd, &args, sizeof(args))) != (ssize_t)sizeof(args)) {
    PLOGE("read /dev/urandom");

    close(rnd_fd);

    return;
  }

  close(rnd_fd);

  args[0] |= 0x10000;

  struct sock_filter filter[] = {
    /* INFO: Check syscall number (use harmless __NR_getpid so fallback never kills Zygote) */
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_getpid, 0, 9),

    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0])),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, args[0], 0, 7),

    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[1])),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, args[1], 0, 5),

    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[2])),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, args[2], 0, 3),

    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[3])),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, args[3], 0, 1),

    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_TRACE),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };

  struct sock_fprog prog = {
    .len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
    .filter = filter,
  };

  if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) == 0) {
    /* INFO: Triggers PTRACE_EVENT_SECCOMP to clear stale ptrace_message; harmless if not skipped */
    syscall(__NR_getpid, args[0], args[1], args[2], args[3]);
  } else {
    PLOGE("prctl(SECCOMP)");
  }

  memset(args, 0, sizeof(args));
  memset(filter, 0, sizeof(filter));
  __asm__ volatile("" : : "r"(args), "r"(filter) : "memory");
}
