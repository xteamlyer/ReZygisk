#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>

#include <fcntl.h>
#include <poll.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/xattr.h>

#include <linux/limits.h>
#include <sched.h>
#include <unistd.h>

#include "root_impl/common.h"
#include "root_impl/kernelsu.h"

#include "utils.h"

bool switch_mount_namespace(pid_t pid) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "/proc/%d/ns/mnt", pid);

  int nsfd = open(path, O_RDONLY | O_CLOEXEC);
  if (nsfd == -1) {
    LOGE("Failed to open nsfd: %s", strerror(errno));

    return false;
  }

  if (setns(nsfd, CLONE_NEWNS) == -1) {
    LOGE("Failed to setns: %s", strerror(errno));

    close(nsfd);

    return false;
  }

  close(nsfd);

  return true;
}

int __system_property_get(const char *, char *);

void get_property(const char *restrict name, char *restrict output) {
  __system_property_get(name, output);
}

static bool write_attr_file(const char *path, const char *context) {
  int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd == -1) return false;

  const char *data = context ? context : "";
  size_t len = context ? strlen(context) : 0;
  ssize_t ret;
  do {
    ret = write(fd, data, len);
  } while (ret == -1 && errno == EINTR);
  int saved_errno = errno;
  close(fd);
  errno = saved_errno;

  return ret == (ssize_t)len;
}

void set_socket_create_context(const char *restrict context) {
  if (write_attr_file("/proc/thread-self/attr/sockcreate", context)) return;

  char path[PATH_MAX];
  snprintf(path, sizeof(path), "/proc/self/task/%d/attr/sockcreate", gettid());
  if (!write_attr_file(path, context)) {
    LOGE("Failed to write to sockcreate with %d: %s", errno, strerror(errno));
  }
}

void unix_datagram_sendto(const char *restrict path, const void *restrict buf, size_t len) {
  struct sockaddr_un addr = {
    .sun_family = AF_UNIX
  };
  int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (n < 0 || (size_t)n >= sizeof(addr.sun_path)) {
    LOGE("Datagram socket path too long");

    return;
  }

  int socket_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (socket_fd == -1) {
    LOGE("socket: %s", strerror(errno));

    return;
  }

  socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)n + 1);
  ssize_t sret;
  do {
    sret = sendto(socket_fd, buf, len, MSG_NOSIGNAL, (struct sockaddr *)&addr, addr_len);
  } while (sret == -1 && errno == EINTR);
  if (sret == -1) {
    LOGE("sendto: %s", strerror(errno));
  }

  close(socket_fd);
}

int chcon(const char *restrict path, const char *context) {
  return lsetxattr(path, "security.selinux", context, strlen(context) + 1, 0);
}

static mode_t set_private_umask(void) {
  return umask(0077);
}

int unix_listener_from_path(const char *restrict path) {
  if (remove(path) == -1 && errno != ENOENT) {
    LOGE("remove: %s", strerror(errno));

    return -1;
  }

  int socket_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (socket_fd == -1) {
    LOGE("socket: %s", strerror(errno));

    return -1;
  }

  struct sockaddr_un addr = {
    .sun_family = AF_UNIX
  };
  int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
  if (n < 0 || (size_t)n >= sizeof(addr.sun_path)) {
    LOGE("Listener socket path too long");
    close(socket_fd);

    return -1;
  }

  mode_t old_umask = set_private_umask();
  int bind_ret = bind(socket_fd, (struct sockaddr *)&addr, sizeof(struct sockaddr_un));
  int bind_errno = errno;
  umask(old_umask);
  if (bind_ret == -1) {
    LOGE("bind: %s", strerror(bind_errno));

    close(socket_fd);

    return -1;
  }

  if (chmod(path, 0600) == -1) {
    LOGW("chmod socket (non-fatal): %s", strerror(errno));
  }

  if (chcon(path, "u:object_r:sys_ipc_file:s0") == -1) {
    LOGE("chcon socket failed: %s", strerror(errno));
  }

  if (listen(socket_fd, SOMAXCONN) == -1) {
    LOGE("listen: %s", strerror(errno));

    close(socket_fd);
    remove(path);

    return -1;
  }

  return socket_fd;
}

static ssize_t write_full(int fd, const void *buf, size_t len) {
  const uint8_t *p = (const uint8_t *)buf;
  size_t total = 0;

  while (total < len) {
    ssize_t n;
    do {
      n = write(fd, p + total, len - total);
    } while (n == -1 && errno == EINTR);
    if (n <= 0) return -1;

    total += (size_t)n;
  }

  return (ssize_t)total;
}

static ssize_t read_full(int fd, void *buf, size_t len) {
  uint8_t *p = (uint8_t *)buf;
  size_t total = 0;

  while (total < len) {
    ssize_t n;
    do {
      n = read(fd, p + total, len - total);
    } while (n == -1 && errno == EINTR);
    if (n < 0) return -1;
    if (n == 0) break;

    total += (size_t)n;
  }

  return (ssize_t)total;
}

ssize_t write_fd(int fd, int sendfd) {
  union {
    struct cmsghdr align;
    char buf[CMSG_SPACE(sizeof(int))];
  } cmsgbuf;
  memset(&cmsgbuf, 0, sizeof(cmsgbuf));

  char buf[1] = { 0 };

  struct iovec iov = {
    .iov_base = buf,
    .iov_len = sizeof(buf)
  };

  struct msghdr msg = {
    .msg_iov = &iov,
    .msg_iovlen = 1,
    .msg_control = cmsgbuf.buf,
    .msg_controllen = sizeof(cmsgbuf.buf)
  };

  struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msg);
  cmsg->cmsg_len = CMSG_LEN(sizeof(int));
  cmsg->cmsg_level = SOL_SOCKET;
  cmsg->cmsg_type = SCM_RIGHTS;

  memcpy(CMSG_DATA(cmsg), &sendfd, sizeof(int));

  ssize_t ret;
  do {
    ret = sendmsg(fd, &msg, MSG_NOSIGNAL);
  } while (ret == -1 && errno == EINTR);
  if (ret == -1) {
    LOGE("sendmsg: %s", strerror(errno));

    return -1;
  }

  return ret;
}

int read_fd(int fd) {
  union {
    struct cmsghdr align;
    char buf[CMSG_SPACE(sizeof(int))];
  } cmsgbuf;
  memset(&cmsgbuf, 0, sizeof(cmsgbuf));

  char buf[1] = { 0 };
  struct iovec iov = {
    .iov_base = buf,
    .iov_len = sizeof(buf)
  };

  struct msghdr msg = {
    .msg_iov = &iov,
    .msg_iovlen = 1,
    .msg_control = cmsgbuf.buf,
    .msg_controllen = sizeof(cmsgbuf.buf)
  };

  ssize_t ret;
  do {
    ret = recvmsg(fd, &msg, MSG_WAITALL | MSG_CMSG_CLOEXEC);
  } while (ret == -1 && errno == EINTR);
  if (ret <= 0) {
    if (ret == -1) LOGE("recvmsg: %s", strerror(errno));

    return -1;
  }

  struct cmsghdr *cmsg;
  int sendfd = -1;

  for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != NULL; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
    if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS || cmsg->cmsg_len < CMSG_LEN(sizeof(int))) continue;

    size_t nfds = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    const unsigned char *data = CMSG_DATA(cmsg);
    for (size_t i = 0; i < nfds; i++) {
      int rfd = -1;
      memcpy(&rfd, data + i * sizeof(int), sizeof(int));
      if (sendfd == -1) {
        sendfd = rfd;
      } else if (rfd >= 0) {
        close(rfd);
      }
    }
  }

  if (sendfd == -1) {
    LOGE("Failed to receive fd: No valid fd found in ancillary data.");

    return -1;
  }

  return sendfd;
}

#define write_func(type)                             \
  ssize_t write_## type(int fd, type val) {          \
    return write_full(fd, &val, sizeof(type));       \
  }

#define read_func(type)                              \
  ssize_t read_## type(int fd, type *val) {          \
    return read_full(fd, val, sizeof(type));         \
  }

write_func(size_t)
read_func(size_t)

write_func(uint32_t)
read_func(uint32_t)

write_func(uint8_t)
read_func(uint8_t)

ssize_t write_string(int fd, const char *restrict str) {
  size_t str_len = strlen(str);
  ssize_t written_bytes = write_full(fd, &str_len, sizeof(size_t));
  if (written_bytes != (ssize_t)sizeof(size_t)) {
    LOGE("Failed to write string length: Not all bytes were written (%zd != %zu).", written_bytes, sizeof(size_t));

    return -1;
  }

  if (str_len == 0) return 0;

  written_bytes = write_full(fd, str, str_len);
  if (written_bytes != (ssize_t)str_len) {
    LOGE("Failed to write string: Not all bytes were written.");

    return -1;
  }

  return written_bytes;
}

ssize_t read_string(int fd, char *restrict buf, size_t buf_size) {
  if (buf_size == 0) return -1;

  size_t str_len = 0;
  ssize_t read_bytes = read_full(fd, &str_len, sizeof(size_t));
  if (read_bytes != (ssize_t)sizeof(size_t)) {
    LOGE("Failed to read string length: Not all bytes were read (%zd != %zu).", read_bytes, sizeof(size_t));

    return -1;
  }

  if (str_len > buf_size - 1) {
    LOGE("Failed to read string: Buffer is too small (%zu > %zu - 1).", str_len, buf_size);

    return -1;
  }

  if (str_len > 0) {
    read_bytes = read_full(fd, buf, str_len);
    if (read_bytes != (ssize_t)str_len) {
      LOGE("Failed to read string: Promised bytes doesn't exist (%zd != %zu).", read_bytes, str_len);

      return -1;
    }
  } else {
    read_bytes = 0;
  }

  buf[str_len] = '\0';

  return read_bytes;
}

bool check_unix_socket(int fd, bool block) {
  struct pollfd pfd = {
    .fd = fd,
    .events = POLLIN,
    .revents = 0
  };

  int timeout = block ? -1 : 0;
  int rc;
  do {
    rc = poll(&pfd, 1, timeout);
  } while (rc == -1 && errno == EINTR);

  if (rc == -1) {
    LOGE("poll: %s", strerror(errno));

    return false;
  }

  return (pfd.revents & ~POLLIN) ? false : true;
}

void stringify_root_impl_name(struct root_impl impl, char *restrict output) {
  switch (impl.impl) {
    case KernelSU: {
      if (impl.variant == KOfficial) strcpy(output, "KernelSU");
      else strcpy(output, "KernelSU Next");

      break;
    }
    case None:
    default: {
      strcpy(output, "None");

      break;
    }
  }
}

struct mountinfo {
  unsigned int maj;
  unsigned int min;
  char *root;
  char *target;
  char *fs_type;
  char *source;
  char *super_options;
};

struct mountinfos {
  struct mountinfo *mounts;
  size_t length;
};

static void free_mounts(struct mountinfos *restrict mounts) {
  for (size_t i = 0; i < mounts->length; i++) {
    free(mounts->mounts[i].root);
    free(mounts->mounts[i].target);
    free(mounts->mounts[i].fs_type);
    free(mounts->mounts[i].source);
    free(mounts->mounts[i].super_options);
  }

  free(mounts->mounts);
  mounts->mounts = NULL;
  mounts->length = 0;
}

static char *unescape_mountinfo(const char *src, size_t len) {
  char *out = calloc(1, len + 1);
  if (!out) return NULL;

  size_t w = 0;
  for (size_t r = 0; r < len; r++) {
    if (src[r] == '\\' && r + 3 < len &&
        src[r + 1] >= '0' && src[r + 1] <= '3' &&
        src[r + 2] >= '0' && src[r + 2] <= '7' &&
        src[r + 3] >= '0' && src[r + 3] <= '7') {
      unsigned int val = (unsigned int)((src[r + 1] - '0') * 64 + (src[r + 2] - '0') * 8 + (src[r + 3] - '0'));
      out[w++] = (char)val;
      r += 3;
    } else {
      out[w++] = src[r];
    }
  }
  out[w] = '\0';
  return out;
}

static bool parse_mountinfo(const char *restrict pid, struct mountinfos *restrict mounts) {
  char path[PATH_MAX];
  snprintf(path, sizeof(path), "/proc/%s/mountinfo", pid);

  FILE *mountinfo = fopen(path, "r");
  if (mountinfo == NULL) {
    LOGE("fopen: %s", strerror(errno));

    return false;
  }

  char *line = NULL;
  size_t line_cap = 0;
  size_t i = 0;
  size_t cap = 0;

  mounts->mounts = NULL;
  mounts->length = 0;

  while (getline(&line, &line_cap, mountinfo) != -1) {
    int root_start = 0, root_end = 0;
    int target_start = 0, target_end = 0;
    unsigned int id = 0, parent = 0, maj = 0, min = 0;

    int matched = sscanf(line,
      "%u %u %u:%u "
      "%n%*s%n "
      "%n%*s%n",
      &id, &parent, &maj, &min,
      &root_start, &root_end,
      &target_start, &target_end);

    if (matched != 4 || root_end <= root_start || target_end <= target_start) {
      continue;
    }

    const char *sep = strstr(line + target_end, " - ");
    if (!sep) continue;

    const char *post = sep + 3;
    int fs_start = 0, fs_end = 0;
    int source_start = 0, source_end = 0;
    int opts_start = 0, opts_end = 0;

    sscanf(post, "%n%*s%n %n%*s%n %n%*s%n",
      &fs_start, &fs_end,
      &source_start, &source_end,
      &opts_start, &opts_end);

    if (fs_end <= fs_start || source_end <= source_start || opts_end < opts_start) {
      continue;
    }

    if (i == cap) {
      size_t new_cap = cap ? cap * 2 : 64;
      struct mountinfo *tmp = realloc(mounts->mounts, new_cap * sizeof(struct mountinfo));
      if (!tmp) {
        LOGE("Failed to allocate memory for mounts->mounts");

        goto cleanup_mount_allocs;
      }
      mounts->mounts = tmp;
      cap = new_cap;
    }

    mounts->mounts[i].maj = maj;
    mounts->mounts[i].min = min;

    mounts->mounts[i].root = unescape_mountinfo(line + root_start, (size_t)(root_end - root_start));
    if (mounts->mounts[i].root == NULL) goto cleanup_mount_allocs;

    mounts->mounts[i].target = unescape_mountinfo(line + target_start, (size_t)(target_end - target_start));
    if (mounts->mounts[i].target == NULL) goto cleanup_root;

    mounts->mounts[i].fs_type = unescape_mountinfo(post + fs_start, (size_t)(fs_end - fs_start));
    if (mounts->mounts[i].fs_type == NULL) goto cleanup_target;

    mounts->mounts[i].source = unescape_mountinfo(post + source_start, (size_t)(source_end - source_start));
    if (mounts->mounts[i].source == NULL) goto cleanup_fs_type;

    mounts->mounts[i].super_options = unescape_mountinfo(post + opts_start, (size_t)(opts_end - opts_start));
    if (mounts->mounts[i].super_options == NULL) goto cleanup_source;

    i++;
    continue;

    cleanup_source:
      free(mounts->mounts[i].source);
    cleanup_fs_type:
      free(mounts->mounts[i].fs_type);
    cleanup_target:
      free(mounts->mounts[i].target);
    cleanup_root:
      free(mounts->mounts[i].root);
    cleanup_mount_allocs:
      free(line);
      fclose(mountinfo);

      mounts->length = i;
      free_mounts(mounts);

      return false;
  }

  free(line);
  fclose(mountinfo);

  mounts->length = i;

  return true;
}

static bool path_matches_prefix(const char *path, const char *prefix) {
  size_t len = strlen(prefix);
  size_t plen = strlen(path);
  return plen >= len && memcmp(path, prefix, len) == 0 && (plen == len || path[len] == '/');
}

static bool umount_root(void) {
  struct mountinfos mounts;
  if (!parse_mountinfo("self", &mounts)) {
    LOGE("Failed to parse mountinfo");

    return false;
  }

  LOGI("[KSU] Unmounting root");

  bool has_root_dev = false, has_data_dev = false, has_modules_dev = false;
  unsigned int root_maj = 0, root_min = 0;
  unsigned int data_maj = 0, data_min = 0;
  unsigned int modules_maj = 0, modules_min = 0;

  for (size_t i = 0; i < mounts.length; i++) {
    const struct mountinfo *m = &mounts.mounts[i];
    if (strcmp(m->target, "/") == 0) {
      has_root_dev = true;
      root_maj = m->maj;
      root_min = m->min;
    } else if (strcmp(m->target, "/data") == 0) {
      has_data_dev = true;
      data_maj = m->maj;
      data_min = m->min;
    } else if (strcmp(m->target, "/data/adb/modules") == 0) {
      has_modules_dev = true;
      modules_maj = m->maj;
      modules_min = m->min;
    }
  }

  if (has_modules_dev &&
      ((has_root_dev && modules_maj == root_maj && modules_min == root_min) ||
       (has_data_dev && modules_maj == data_maj && modules_min == data_min))) {
    has_modules_dev = false;
  }

  char **targets_to_unmount = NULL;
  size_t num_targets = 0;

  for (size_t i = 0; i < mounts.length; i++) {
    const struct mountinfo *mount = &mounts.mounts[i];

    bool should_unmount = false;
    if (strcmp(mount->source, "KSU") == 0) {
      should_unmount = true;
    } else if (path_matches_prefix(mount->target, "/data/adb/modules") ||
               path_matches_prefix(mount->target, "/data/adb/modules_update") ||
               path_matches_prefix(mount->target, "/data/adb/metamodule") ||
               path_matches_prefix(mount->target, "/data/adb/ksu") ||
               path_matches_prefix(mount->target, "/debug_ramdisk")) {
      should_unmount = true;
    } else if (strncmp(mount->root, "/adb/modules/", sizeof("/adb/modules/") - 1) == 0 ||
               strncmp(mount->root, "/data/adb/modules/", sizeof("/data/adb/modules/") - 1) == 0) {
      should_unmount = true;
    } else if (has_modules_dev && mount->maj == modules_maj && mount->min == modules_min) {
      should_unmount = true;
    } else if ((strcmp(mount->fs_type, "overlay") == 0 || strcmp(mount->fs_type, "tmpfs") == 0) &&
               (strstr(mount->super_options, "/data/adb/modules") != NULL ||
                strstr(mount->super_options, "/data/adb/metamodule") != NULL ||
                strstr(mount->super_options, "/adb/modules") != NULL)) {
      should_unmount = true;
    }

    if (!should_unmount) continue;

    char **tmp_targets = realloc(targets_to_unmount, (num_targets + 1) * sizeof(char *));
    if (tmp_targets == NULL) {
      LOGE("[KSU] Failed to allocate memory for targets_to_unmount");

      free(targets_to_unmount);
      free_mounts(&mounts);

      return false;
    }
    targets_to_unmount = tmp_targets;
    targets_to_unmount[num_targets++] = mount->target;
  }

  for (size_t i = num_targets; i > 0; i--) {
    const char *target = targets_to_unmount[i - 1];
    if (umount2(target, MNT_DETACH) == -1) {
      LOGE("[KSU] Failed to unmount %s: %s", target, strerror(errno));

      continue;
    }

    LOGI("[KSU] Unmounted %s", target);
  }

  free(targets_to_unmount);
  free_mounts(&mounts);

  return true;
}

static int clean_namespace_fd = -1;
static int mounted_namespace_fd = -1;
static uint64_t clean_namespace_mount_hash = 0;
static bool clean_namespace_hash_valid = false;

static bool hash_init_mountinfo(uint64_t *out_hash) {
  int fd = open("/proc/1/mountinfo", O_RDONLY | O_CLOEXEC);
  if (fd == -1) return false;

  uint64_t h = 14695981039346656037ULL;
  unsigned char buf[4096];
  while (1) {
    ssize_t n = read(fd, buf, sizeof(buf));
    if (n < 0) {
      if (errno == EINTR) continue;
      close(fd);
      return false;
    }
    if (n == 0) break;
    for (ssize_t i = 0; i < n; i++) {
      h ^= (uint64_t)buf[i];
      h *= 1099511628211ULL;
    }
  }

  close(fd);
  *out_hash = h;
  return true;
}

void reset_mns_fds(void) {
  if (clean_namespace_fd != -1) {
    close(clean_namespace_fd);
    clean_namespace_fd = -1;
  }
  clean_namespace_hash_valid = false;
  clean_namespace_mount_hash = 0;
  if (mounted_namespace_fd != -1) {
    close(mounted_namespace_fd);
    mounted_namespace_fd = -1;
  }
}

int save_mns_fd(int pid, enum MountNamespaceState mns_state) {
  if (mns_state != Clean && mns_state != Mounted) {
    LOGE("Invalid mount namespace state: %d", (int)mns_state);
    return -1;
  }

  uint64_t cur_mount_hash = 0;
  bool have_mount_hash = false;
  if (mns_state == Clean) {
    have_mount_hash = hash_init_mountinfo(&cur_mount_hash);
    if (clean_namespace_fd != -1) {
      if (!have_mount_hash || (clean_namespace_hash_valid && cur_mount_hash == clean_namespace_mount_hash)) {
        return clean_namespace_fd;
      }
      /* INFO: Rebuild cached clean namespace when init's mounts change (e.g. late service.sh mounts). */
      close(clean_namespace_fd);
      clean_namespace_fd = -1;
      clean_namespace_hash_valid = false;
    }
  }
  if (mns_state == Mounted && mounted_namespace_fd != -1) return mounted_namespace_fd;

  if (mns_state == Mounted) {
    char ns_path[PATH_MAX];
    snprintf(ns_path, sizeof(ns_path), "/proc/%d/ns/mnt", pid);

    int ns_fd = open(ns_path, O_RDONLY | O_CLOEXEC);
    if (ns_fd == -1) {
      LOGE("open %s: %s", ns_path, strerror(errno));
      return -1;
    }

    if (ns_fd == 0) {
      int moved = fcntl(ns_fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
      if (moved == -1) {
        LOGE("fcntl F_DUPFD_CLOEXEC: %s", strerror(errno));
        close(ns_fd);
        return -1;
      }
      close(ns_fd);
      ns_fd = moved;
    }

    mounted_namespace_fd = ns_fd;
    return ns_fd;
  }

  int sockets[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) == -1) {
    LOGE("socketpair: %s", strerror(errno));

    return -1;
  }

  int socket_parent = sockets[0];
  int socket_child = sockets[1];

  pid_t fork_pid = fork();
  if (fork_pid < 0) {
    LOGE("fork: %s", strerror(errno));

    close(socket_parent);
    close(socket_child);

    return -1;
  }

  if (fork_pid == 0) {
    close(socket_parent);

    if (!switch_mount_namespace(pid)) {
      LOGE("Failed to switch mount namespace");

      if (write_uint8_t(socket_child, 0) != (ssize_t)sizeof(uint8_t)) {
        LOGE("Failed to write to socket_child: %s", strerror(errno));
      }

      goto finalize_mns_fork;
    }

    if (mns_state == Clean) {
      if (unshare(CLONE_NEWNS) == -1) {
        LOGE("unshare(CLONE_NEWNS): %s", strerror(errno));

        if (write_uint8_t(socket_child, 0) != (ssize_t)sizeof(uint8_t)) {
          LOGE("Failed to write to socket_child: %s", strerror(errno));
        }

        goto finalize_mns_fork;
      }

      /* INFO: Prevent umount2 from propagating back into Zygote or init shared mounts */
      if (mount(NULL, "/", NULL, MS_REC | MS_SLAVE, NULL) == -1) {
        LOGE("mount MS_SLAVE: %s", strerror(errno));

        if (write_uint8_t(socket_child, 0) != (ssize_t)sizeof(uint8_t)) {
          LOGE("Failed to write to socket_child: %s", strerror(errno));
        }

        goto finalize_mns_fork;
      }

      if (!umount_root()) {
        LOGE("Failed to umount root");

        if (write_uint8_t(socket_child, 0) != (ssize_t)sizeof(uint8_t)) {
          LOGE("Failed to write to socket_child: %s", strerror(errno));
        }

        goto finalize_mns_fork;
      }
    }

    if (write_uint8_t(socket_child, 1) != (ssize_t)sizeof(uint8_t)) {
      LOGE("Failed to write to socket_child: %s", strerror(errno));

      close(socket_child);

      _exit(1);
    }

    uint8_t has_opened = 0;
    if (read_uint8_t(socket_child, &has_opened) != (ssize_t)sizeof(uint8_t)) {
      LOGE("Failed to read from socket_child: %s", strerror(errno));
    }

    finalize_mns_fork:
      close(socket_child);

      _exit(0);
  }

  close(socket_child);

  int ns_fd = -1;
  pid_t wret = -1;
  uint8_t has_succeeded = 0;
  if (read_uint8_t(socket_parent, &has_succeeded) != (ssize_t)sizeof(uint8_t)) {
    LOGE("Failed to read from socket_parent: %s", strerror(errno));

    goto fail_parent;
  }

  if (!has_succeeded) {
    LOGE("Failed to prepare mount namespace");

    goto fail_parent;
  }

  char ns_path[PATH_MAX];
  snprintf(ns_path, sizeof(ns_path), "/proc/%d/ns/mnt", fork_pid);

  ns_fd = open(ns_path, O_RDONLY | O_CLOEXEC);
  if (ns_fd == -1) {
    LOGE("open: %s", strerror(errno));

    goto fail_parent;
  }

  /* INFO: Avoid fd 0 since protocol uses 0 as error sentinel */
  if (ns_fd == 0) {
    int moved = fcntl(ns_fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (moved == -1) {
      LOGE("fcntl F_DUPFD_CLOEXEC: %s", strerror(errno));
      goto fail_parent;
    }
    close(ns_fd);
    ns_fd = moved;
  }

  uint8_t opened_signal = 1;
  if (write_uint8_t(socket_parent, opened_signal) != (ssize_t)sizeof(uint8_t)) {
    LOGE("Failed to write to socket_parent: %s", strerror(errno));

    goto fail_parent;
  }

  close(socket_parent);

  do {
    wret = waitpid(fork_pid, NULL, 0);
  } while (wret == -1 && errno == EINTR);
  if (wret == -1) {
    LOGE("waitpid: %s", strerror(errno));

    close(ns_fd);

    return -1;
  }

  clean_namespace_fd = ns_fd;
  clean_namespace_mount_hash = cur_mount_hash;
  clean_namespace_hash_valid = have_mount_hash;

  return ns_fd;

fail_parent:
  if (ns_fd != -1) close(ns_fd);
  if (socket_parent != -1) close(socket_parent);
  do {
    wret = waitpid(fork_pid, NULL, 0);
  } while (wret == -1 && errno == EINTR);

  return -1;
}
