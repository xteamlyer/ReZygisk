#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#include <linux/un.h>
#include <sys/socket.h>

#include "logging.h"
#include "misc.h"
#include "socket_utils.h"

#include "daemon.h"

#define SOCKET_FILE_NAME LP_SELECT("cp32", "cp64") ".sock"

static int rezygiskd_connect(uint8_t retry) {
  struct sockaddr_un addr = {
    .sun_family = AF_UNIX,
    .sun_path = { 0 }
  };
  int res_fd = -1;
  int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", TMP_PATH, SOCKET_FILE_NAME);
  if (n < 0 || (size_t)n >= sizeof(addr.sun_path)) {
    LOGE("Socket path too long");

    goto out;
  }

  unsigned int attempts = retry ? (unsigned int)retry : 1u;
  for (unsigned int i = 0; i < attempts; i++) {
    int fd = socket(PF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd == -1) {
      PLOGE("socket");

      goto out;
    }

    int ret = TEMP_FAILURE_RETRY(connect(fd, (struct sockaddr *)&addr, sizeof(addr)));
    if (ret == -1) {
      PLOGE("connect (attempt: %u/%u)", i + 1, attempts);

      close(fd);

      if (i + 1 == attempts) goto out;

      sleep(1);
      continue;
    }

    res_fd = fd;
    goto out;
  }

out:
  memset(&addr, 0, sizeof(addr));
  __asm__ volatile("" : : "r"(&addr) : "memory");
  return res_fd;
}

#define safe_write(fn, expected, name, ret_type)    \
  if ((fn) != (ssize_t)(expected)) {                \
    LOGE("Failed to write " name " to ReZygiskd");  \
    close(fd);                                      \
    ret_type;                                       \
  }

#define safe_read(fn, expected, name, ret_type)     \
  if ((fn) != (ssize_t)(expected)) {                \
    LOGE("Failed to read " name " from ReZygiskd"); \
    close(fd);                                      \
    ret_type;                                       \
  }

bool rezygiskd_zygote_injected(void) {
  int fd = rezygiskd_connect(5);
  if (fd == -1) return false;

  safe_write(write_uint8_t(fd, (uint8_t)ZygoteInjected), sizeof(uint8_t), "ZygoteInjected action", return false);

  close(fd);

  return true;
}

uint32_t rezygiskd_get_process_flags(uid_t uid) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return 0;

  safe_write(write_uint8_t(fd, (uint8_t)GetProcessFlags), sizeof(uint8_t), "GetProcessFlags action", return 0);
  safe_write(write_uint32_t(fd, (uint32_t)uid), sizeof(uint32_t), "uid", return 0);

  uint32_t res = 0;
  safe_read(read_uint32_t(fd, &res), sizeof(res), "process flags", return 0);

  close(fd);

  return res;
}

void rezygiskd_get_info(struct rezygisk_info *info) {
  memset(info, 0, sizeof(*info));

  int fd = rezygiskd_connect(1);
  if (fd == -1) {
    info->running = false;

    return;
  }

  safe_write(write_uint8_t(fd, (uint8_t)GetInfo), sizeof(uint8_t), "GetInfo action", return);

  uint32_t flags = 0;
  safe_read(read_uint32_t(fd, &flags), sizeof(flags), "info flags", return);

  if (flags & (1u << 29)) info->root_impl = ROOT_IMPL_KERNELSU;
  else info->root_impl = ROOT_IMPL_NONE;

  safe_read(read_uint32_t(fd, (uint32_t *)&info->pid), sizeof(uint32_t), "pid", return);

  size_t modules_count = 0;
  safe_read(read_size_t(fd, &modules_count), sizeof(modules_count), "modules count", return);
  info->running = true;

  if (modules_count == 0) {
    info->modules.modules = NULL;
    info->modules.modules_count = 0;

    close(fd);

    return;
  }

  if (modules_count > SIZE_MAX / sizeof(char *)) {
    LOGE("Invalid modules count: %zu", modules_count);
    close(fd);

    return;
  }

  info->modules.modules = (char **)calloc(modules_count, sizeof(char *));
  if (!info->modules.modules) {
    PLOGE("allocating modules name memory");

    close(fd);

    return;
  }
  info->modules.modules_count = modules_count;

  for (size_t i = 0; i < modules_count; i++) {
    char *module_name = read_string(fd);
    if (module_name == NULL) {
      PLOGE("reading module name");

      goto info_cleanup;
    }

    char module_path[PATH_MAX];
    int pn = snprintf(module_path, sizeof(module_path), "/data/adb/modules/%s/module.prop", module_name);
    if (pn < 0 || (size_t)pn >= sizeof(module_path)) {
      LOGE("module.prop path too long for %s", module_name);
      info->modules.modules[i] = module_name;
      continue;
    }

    FILE *module_prop = fopen(module_path, "r");
    if (!module_prop) {
      PLOGE("failed to open module prop file %s", module_path);
      info->modules.modules[i] = module_name;
      continue;
    }

    char line[1024];
    while (fgets(line, sizeof(line), module_prop) != NULL) {
      if (strncmp(line, "name=", sizeof("name=") - 1) != 0) continue;

      const char *val = line + (sizeof("name=") - 1);
      size_t name_len = strcspn(val, "\r\n");
      if (name_len == 0) {
        LOGE("Invalid module name in %s", module_path);
        break;
      }

      info->modules.modules[i] = strndup(val, name_len);
      if (info->modules.modules[i] == NULL) {
        PLOGE("allocate memory for module name from %s", module_path);
      }

      break;
    }

    fclose(module_prop);

    if (info->modules.modules[i] == NULL) {
      info->modules.modules[i] = module_name;
    } else {
      free(module_name);
    }

    continue;

    info_cleanup:
      info->modules.modules_count = i;
      free_rezygisk_info(info);

      break;
  }

  close(fd);
}

void free_rezygisk_info(struct rezygisk_info *info) {
  for (size_t i = 0; i < info->modules.modules_count; i++) {
    free(info->modules.modules[i]);
  }

  free(info->modules.modules);
  info->modules.modules = NULL;
  info->modules.modules_count = 0;
}

bool rezygiskd_read_modules(struct zygisk_modules *modules) {
  modules->modules = NULL;
  modules->modules_count = 0;

  int fd = rezygiskd_connect(1);
  if (fd == -1) return false;

  safe_write(write_uint8_t(fd, (uint8_t)ReadModules), sizeof(uint8_t), "ReadModules action", return false);

  size_t len = 0;
  safe_read(read_size_t(fd, &len), sizeof(len), "modules count", return false);

  if (len == 0) {
    close(fd);

    return true;
  }

  if (len > SIZE_MAX / sizeof(char *)) {
    LOGE("Invalid modules count: %zu", len);
    close(fd);

    return false;
  }

  modules->modules = calloc(len, sizeof(char *));
  if (!modules->modules) {
    PLOGE("allocating modules name memory");

    close(fd);

    return false;
  }
  modules->modules_count = len;

  for (size_t i = 0; i < len; i++) {
    char *lib_path = read_string(fd);
    if (!lib_path) {
      PLOGE("reading module lib_path");

      modules->modules_count = i;
      free_modules(modules);

      close(fd);

      return false;
    }

    modules->modules[i] = lib_path;
  }

  close(fd);

  return true;
}

void free_modules(struct zygisk_modules *modules) {
  for (size_t i = 0; i < modules->modules_count; i++) {
    free(modules->modules[i]);
  }

  free(modules->modules);
  modules->modules = NULL;
  modules->modules_count = 0;
}

int rezygiskd_connect_companion(size_t index) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return -1;

  safe_write(write_uint8_t(fd, (uint8_t)RequestCompanionSocket), sizeof(uint8_t), "RequestCompanionSocket action", return -1);
  safe_write(write_size_t(fd, index), sizeof(index), "companion index", return -1);

  uint8_t res = 0;
  safe_read(read_uint8_t(fd, &res), sizeof(res), "companion socket result", return -1);

  if (res == 1) return fd;

  close(fd);

  return -1;
}

int rezygiskd_get_module_dir(size_t index) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return -1;

  safe_write(write_uint8_t(fd, (uint8_t)GetModuleDir), sizeof(uint8_t), "GetModuleDir action", return -1);
  safe_write(write_size_t(fd, index), sizeof(index), "module index", return -1);

  int dirfd = read_fd(fd);

  close(fd);

  return dirfd;
}

void rezygiskd_zygote_restart(void) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return;

  safe_write(write_uint8_t(fd, (uint8_t)ZygoteRestart), sizeof(uint8_t), "ZygoteRestart action", return);

  close(fd);
}

bool rezygiskd_update_mns(enum mount_namespace_state nms_state, char *buf, size_t buf_size) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return false;

  safe_write(write_uint8_t(fd, (uint8_t)UpdateMountNamespace), sizeof(uint8_t), "UpdateMountNamespace action", return false);
  safe_write(write_uint32_t(fd, (uint32_t)getpid()), sizeof(uint32_t), "pid", return false);
  safe_write(write_uint8_t(fd, (uint8_t)nms_state), sizeof(uint8_t), "mount namespace state", return false);

  uint32_t target_pid = 0;
  safe_read(read_uint32_t(fd, &target_pid), sizeof(target_pid), "target pid", return false);

  uint32_t target_fd = 0;
  safe_read(read_uint32_t(fd, &target_fd), sizeof(target_fd), "target fd", return false);

  close(fd);

  if (target_fd == 0) {
    LOGE("Failed to get target fd");

    return false;
  }

  int n = snprintf(buf, buf_size, "/proc/%u/fd/%u", target_pid, target_fd);
  if (n < 0 || (size_t)n >= buf_size) {
    LOGE("Mount namespace path buffer too small");

    return false;
  }

  return true;
}

bool rezygiskd_remove_module(size_t index) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return false;

  safe_write(write_uint8_t(fd, (uint8_t)RemoveModule), sizeof(uint8_t), "RemoveModule action", return false);
  safe_write(write_size_t(fd, index), sizeof(index), "module index", return false);

  uint8_t res = 0;
  safe_read(read_uint8_t(fd, &res), sizeof(res), "remove module result", return false);

  close(fd);

  return res == 1;
}

bool rezygiskd_is_root_or_manager(uid_t uid) {
  int fd = rezygiskd_connect(1);
  if (fd == -1) return false;

  safe_write(write_uint8_t(fd, (uint8_t)IsRootOrManager), sizeof(uint8_t), "IsRootOrManager action", return false);
  safe_write(write_uint32_t(fd, (uint32_t)uid), sizeof(uint32_t), "uid", return false);

  uint8_t res = 0;
  safe_read(read_uint8_t(fd, &res), sizeof(res), "is root or manager result", return false);

  close(fd);

  return res == 1;
}

#undef safe_read
#undef safe_write
