#include "common.h"

#include <string.h>
#include <errno.h>

#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>

#include "../utils.h"
#include "kernelsu.h"

static struct root_impl impl;

void root_impls_setup(bool configure_umount) {
  struct root_impl_state state_ksu = { .state = Inexistent, .variant = KOfficial };
  ksu_get_existence(&state_ksu, configure_umount);

  if (state_ksu.state == Supported) {
    impl.impl = KernelSU;
    impl.variant = state_ksu.variant;
    LOGI("KernelSU root implementation found.");
  } else {
    impl.impl = None;
    impl.variant = 0;
    LOGI("KernelSU not found or unsupported.");
  }
}

void get_impl(struct root_impl *uimpl) {
  *uimpl = impl;
}

void root_impl_configure_umount(void) {
  if (impl.impl == KernelSU) ksu_configure_umount();
}

bool uid_granted_root(uid_t uid) {
  return impl.impl == KernelSU ? ksu_uid_granted_root(uid) : false;
}

bool uid_should_umount(uid_t uid) {
  return impl.impl == KernelSU ? ksu_uid_should_umount(uid) : false;
}

uid_t uid_from_pkg(const char *restrict pkg) {
  DIR *dir = opendir("/data/user_de");
  if (!dir) {
    LOGE("Failed to opendir /data/user_de: %s", strerror(errno));
    return 0;
  }

  uid_t uid = 0;
  struct dirent *entry;
  struct stat st;
  while ((entry = readdir(dir)) != NULL) {
    if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
      continue;

    char stat_path[PATH_MAX];
    int n = snprintf(stat_path, sizeof(stat_path), "/data/user_de/%s/%s", entry->d_name, pkg);
    if (n < 0 || (size_t)n >= sizeof(stat_path))
      continue;

    if (stat(stat_path, &st) != 0) {
      if (errno != ENOENT) {
        LOGE("Failed to stat manager path %s with %s", stat_path, strerror(errno));
      }
      continue;
    }

    if (APP_ID(st.st_uid) < 10000u) continue;
    uid = APP_ID(st.st_uid);
    break;
  }

  closedir(dir);

  if (!uid) {
    char data_path[PATH_MAX];
    int n = snprintf(data_path, sizeof(data_path), "/data/data/%s", pkg);
    if (n > 0 && (size_t)n < sizeof(data_path) && stat(data_path, &st) == 0 &&
        APP_ID(st.st_uid) >= 10000u) {
      uid = APP_ID(st.st_uid);
    }
  }

  return uid;
}

bool uid_is_manager(uid_t uid) {
  return impl.impl == KernelSU ? ksu_uid_is_manager(uid) : false;
}

void root_impl_cleanup(void) {
  if (impl.impl == KernelSU) ksu_cleanup();
}
