#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "root_impl/common.h"
#include "companion.h"
#include "zygiskd.h"

#include "utils.h"

int main(int argc, char *argv[]) {
  LOGI("Welcome to ReZygiskd%s", LP_SELECT("32", "64"));

  if (argc > 1) {
    if (strcmp(argv[1], "companion") == 0) {
      if (argc < 3) {
        fprintf(stderr, "Usage: zygiskd companion <fd>\n");

        return 1;
      }

      errno = 0;
      char *end = NULL;
      long parsed_fd = strtol(argv[2], &end, 10);
      if (errno != 0 || end == argv[2] || *end != '\0' || parsed_fd < 0 || parsed_fd > INT_MAX) {
        LOGE("Invalid companion fd: %s", argv[2]);

        return 1;
      }

      companion_entry((int)parsed_fd);

      return 0;
    }

    else if (strcmp(argv[1], "version") == 0) {
      printf("ReZygisk Daemon %s\n", ZKSU_VERSION);

      return 0;
    }

    else if (strcmp(argv[1], "root") == 0) {
      root_impls_setup(false);

      struct root_impl impl;
      get_impl(&impl);

      char impl_name[LONGEST_ROOT_IMPL_NAME];
      stringify_root_impl_name(impl, impl_name);

      printf("Root implementation: %s\n", impl_name);
      root_impl_cleanup();

      return 0;
    }

    else {
      printf("Usage: zygiskd [companion|version|root]\n");

      return 0;
    }
  }

  if (switch_mount_namespace(1) == false) {
    LOGE("Failed to switch mount namespace");

    return 1;
  }
  root_impls_setup(true);
  zygiskd_start(argv);

  return 0;
}
