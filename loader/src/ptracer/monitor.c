#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <unistd.h>
#include <sys/epoll.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <sys/wait.h>

#include "daemon.h"
#include "socket_utils.h"
#include "utils.h"

#include "monitor.h"

#define SOCKET_NAME "init_monitor"
#define MODULE_PROP_PATH "/data/adb/modules/rezygisk/module.prop"
#define MODULE_PROP_TMP "/data/adb/modules/rezygisk/module.prop.tmp"
#define STATE_JSON_PATH TMP_PATH "/state.json"
#define STATE_JSON_TMP TMP_PATH "/state.json.tmp"

#define STOPPED_WITH(sig, event) (WIFSTOPPED(sigchld_status) && (sigchld_status >> 8 == ((sig) | ((event) << 8))))

static bool update_status(const char *message);

static const char *monitor_stop_reason = NULL;
static bool expect_zygote64 = false;
static bool expect_zygote32 = false;

struct environment_information {
  char *root_impl;
  char **modules;
  uint32_t modules_len;
};

static struct environment_information environment_information64;
static struct environment_information environment_information32;

enum ptracer_tracing_state {
  TRACING,
  STOPPING,
  STOPPED,
  EXITING
};

static enum ptracer_tracing_state tracing_state = TRACING;

struct rezygiskd_status {
  bool supported;
  bool zygote_injected;
  bool daemon_running;
  pid_t daemon_pid;
  char *daemon_error_info;
};

static struct rezygiskd_status status64 = {
  .supported = false,
  .zygote_injected = false,
  .daemon_running = false,
  .daemon_pid = -1,
  .daemon_error_info = NULL
};

static struct rezygiskd_status status32 = {
  .supported = false,
  .zygote_injected = false,
  .daemon_running = false,
  .daemon_pid = -1,
  .daemon_error_info = NULL
};

static int monitor_epoll_fd = -1;
static bool monitor_events_running = true;
typedef void (*monitor_event_callback_t)(void);

static bool monitor_events_init(void) {
  monitor_epoll_fd = epoll_create1(EPOLL_CLOEXEC);
  if (monitor_epoll_fd == -1) {
    PLOGE("epoll_create1");

    return false;
  }

  return true;
}

static bool monitor_events_register_event(monitor_event_callback_t event_cb, int fd, uint32_t events) {
  struct epoll_event ev = {
    .data.ptr = (void *)event_cb,
    .events = events
  };

  if (epoll_ctl(monitor_epoll_fd, EPOLL_CTL_ADD, fd, &ev) == -1) {
    PLOGE("epoll_ctl");

    return false;
  }

  return true;
}

static void monitor_events_stop(void) {
  monitor_events_running = false;
}

static void monitor_events_loop(void) {
  struct epoll_event events[2];
  while (monitor_events_running) {
    int nfds = epoll_wait(monitor_epoll_fd, events, 2, -1);
    if (nfds == -1) {
      if (errno == EINTR) continue;

      PLOGE("epoll_wait");
      monitor_events_running = false;
      break;
    }

    for (int i = 0; i < nfds; i++) {
      if (events[i].events & (EPOLLERR | EPOLLHUP)) {
        LOGE("Failed event on epoll slot %d (events=0x%x)", i, events[i].events);

        monitor_events_running = false;
        break;
      }

      ((monitor_event_callback_t)events[i].data.ptr)();

      if (!monitor_events_running) break;
    }
  }

  if (monitor_epoll_fd >= 0) close(monitor_epoll_fd);
  monitor_epoll_fd = -1;
}

static int monitor_sock_fd = -1;
static char monitor_sock_path[sizeof(((struct sockaddr_un *)0)->sun_path)];

static bool rezygiskd_listener_init(void) {
  int n = snprintf(monitor_sock_path, sizeof(monitor_sock_path), "%s/%s", rezygiskd_get_path(), SOCKET_NAME);
  if (n < 0 || (size_t)n >= sizeof(monitor_sock_path)) {
    LOGE("Monitor socket path too long");

    return false;
  }

  unlink(monitor_sock_path);

  monitor_sock_fd = socket(PF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
  if (monitor_sock_fd == -1) {
    PLOGE("socket create");

    return false;
  }

  struct sockaddr_un addr = {
    .sun_family = AF_UNIX,
    .sun_path = { 0 }
  };
  memcpy(addr.sun_path, monitor_sock_path, (size_t)n + 1);

  socklen_t socklen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)n + 1);
  if (bind(monitor_sock_fd, (struct sockaddr *)&addr, socklen) == -1) {
    PLOGE("bind socket");

    close(monitor_sock_fd);
    monitor_sock_fd = -1;

    return false;
  }

  return true;
}

struct rzd_msg_header {
  uint8_t cmd;
  uint32_t len;
  char data[0];
} __attribute__((packed));

#define LONGEST_ROOT_IMPL_NAME sizeof("KernelSU Next")

struct rzd_info_payload {
  char impl[LONGEST_ROOT_IMPL_NAME];
  uint32_t modules_count;
  char data[0];
} __attribute__((packed));

static void request_stop_init(const char *reason) {
  if (tracing_state != TRACING) return;

  tracing_state = STOPPING;
  monitor_stop_reason = reason;
  if (ptrace(PTRACE_INTERRUPT, 1, 0, 0) == -1) {
    if (errno == ESRCH) {
      tracing_state = STOPPED;
    } else {
      PLOGE("PTRACE_INTERRUPT init");
      tracing_state = TRACING;
      monitor_stop_reason = NULL;
    }
  }
}

static void rezygiskd_listener_callback(void) {
  while (1) {
    ssize_t dlen = recv(monitor_sock_fd, NULL, 0, MSG_PEEK | MSG_TRUNC);
    if (dlen == -1) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;

      PLOGE("recv socket size");

      break;
    }

    if ((size_t)dlen < sizeof(struct rzd_msg_header)) {
      LOGE("Failed to receive header of message, datagram size: %zd", dlen);

      char tmp;
      recv(monitor_sock_fd, &tmp, sizeof(tmp), 0);

      continue;
    }

    struct rzd_msg_header *msg = malloc((size_t)dlen);
    if (msg == NULL) {
      PLOGE("malloc datagram");

      char tmp;
      recv(monitor_sock_fd, &tmp, sizeof(tmp), 0);

      continue;
    }

    ssize_t nread = recv(monitor_sock_fd, msg, (size_t)dlen, 0);
    if (nread == -1) {
      free(msg);

      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;

      PLOGE("recv socket");

      break;
    }

    if (nread != dlen) {
      LOGE("Failed to receive full datagram, expected %zd, got %zd", dlen, nread);

      free(msg);

      continue;
    }

    switch (msg->cmd) {
      case START: {
        if (tracing_state == STOPPING) {
          LOGI("Continue tracing init");

          tracing_state = TRACING;
          monitor_stop_reason = NULL;
        } else if (tracing_state == STOPPED) {
          LOGI("Start tracing init");

          if (ptrace(PTRACE_SEIZE, 1, 0, PTRACE_O_TRACEFORK) == -1) {
            PLOGE("failed to re-seize init");
          } else {
            tracing_state = TRACING;
            monitor_stop_reason = NULL;
          }
        }

        update_status(NULL);

        break;
      }
      case STOP: {
        if (tracing_state == TRACING) {
          LOGI("Stop tracing requested");

          request_stop_init("user requested");
          update_status(NULL);
        }

        break;
      }
      case EXIT: {
        LOGI("Prepare for exit ...");

        bool was_attached = (tracing_state == TRACING || tracing_state == STOPPING);
        tracing_state = EXITING;
        monitor_stop_reason = "user requested";

        update_status(NULL);

        if (was_attached) {
          if (ptrace(PTRACE_INTERRUPT, 1, 0, 0) == -1) {
            PLOGE("PTRACE_INTERRUPT init on exit");
            monitor_events_stop();
          }
        } else {
          monitor_events_stop();
        }

        break;
      }
      case ZYGOTE64_INJECTED:
      case ZYGOTE32_INJECTED: {
        LOGI("Received Zygote%s injected command", msg->cmd == ZYGOTE64_INJECTED ? "64" : "32");

        struct rezygiskd_status *status = msg->cmd == ZYGOTE64_INJECTED ? &status64 : &status32;
        status->zygote_injected = true;

        /* INFO: Detach ptrace from init once all expected boot zygotes are injected. */
        if (tracing_state == TRACING &&
            (!expect_zygote64 || status64.zygote_injected) &&
            (!expect_zygote32 || status32.zygote_injected)) {
          LOGI("All expected zygotes injected, auto-detaching init");

          request_stop_init("auto-detached after injection");
        }

        update_status(NULL);

        break;
      }
      case DAEMON64_SET_INFO:
      case DAEMON32_SET_INFO: {
        const char *daemon_name = (msg->cmd == DAEMON64_SET_INFO ? "ReZygiskd64" : "ReZygiskd32");

        LOGD("Received %s info", daemon_name);

        if (msg->len != (size_t)nread - sizeof(struct rzd_msg_header) || msg->len < sizeof(struct rzd_info_payload)) {
          LOGE("truncated %s info", daemon_name);

          break;
        }

        struct environment_information *env_info = msg->cmd == DAEMON64_SET_INFO ? &environment_information64 : &environment_information32;
        if (env_info->root_impl) {
          free((void *)env_info->root_impl);
          env_info->root_impl = NULL;
        }

        struct rzd_info_payload *info = (void *)msg->data;
        env_info->root_impl = strndup(info->impl, sizeof(info->impl));
        if (env_info->root_impl == NULL) {
          PLOGE("malloc %s root impl", daemon_name);

          break;
        }

        if (env_info->modules) {
          for (size_t i = 0; i < env_info->modules_len; i++) {
            free((void *)env_info->modules[i]);
          }
          free((void *)env_info->modules);
          env_info->modules = NULL;
          env_info->modules_len = 0;
        }

        if (info->modules_count > 4096u) {
          LOGE("Invalid %s modules_count: %u", daemon_name, info->modules_count);
          free((void *)env_info->root_impl);
          env_info->root_impl = NULL;
          break;
        }

        env_info->modules_len = info->modules_count;
        env_info->modules = info->modules_count > 0 ? calloc(info->modules_count, sizeof(char *)) : NULL;
        if (info->modules_count > 0 && env_info->modules == NULL) {
          PLOGE("calloc %s modules", daemon_name);

          free((void *)env_info->root_impl);
          env_info->root_impl = NULL;
          env_info->modules_len = 0;

          break;
        }

        char *raw_modules = info->data;
        char *end = (char *)msg + nread;

        size_t i;
        for (i = 0; i < env_info->modules_len; i++) {
          if (raw_modules >= end) {
            LOGE("Found truncated %s modules, expected %u, got %zu", daemon_name, env_info->modules_len, i);

            goto set_info_modules_cleanup;
          }

          size_t rem = (size_t)(end - raw_modules);
          env_info->modules[i] = strndup(raw_modules, rem);
          if (env_info->modules[i] == NULL) {
            PLOGE("malloc %s module name", daemon_name);

            goto set_info_modules_cleanup;
          }

          size_t mod_len = strlen(env_info->modules[i]);
          raw_modules += (mod_len < rem) ? (mod_len + 1) : rem;
        }

        update_status(NULL);

        break;

        set_info_modules_cleanup:
          free((void *)env_info->root_impl);
          env_info->root_impl = NULL;

          for (size_t j = 0; j < i; j++) {
            free((void *)env_info->modules[j]);
          }

          free((void *)env_info->modules);
          env_info->modules = NULL;
          env_info->modules_len = 0;

          break;
      }
      case DAEMON64_SET_ERROR_INFO:
      case DAEMON32_SET_ERROR_INFO: {
        const char *daemon_name = (msg->cmd == DAEMON64_SET_ERROR_INFO ? "ReZygiskd64" : "ReZygiskd32");

        LOGD("Received %s error info", daemon_name);

        if (msg->len != (size_t)nread - sizeof(struct rzd_msg_header) || msg->len == 0) {
          LOGE("truncated %s error info", daemon_name);

          break;
        }

        struct rezygiskd_status *status = msg->cmd == DAEMON64_SET_ERROR_INFO ? &status64 : &status32;
        if (status->daemon_error_info) {
          free(status->daemon_error_info);
          status->daemon_error_info = NULL;
        }

        status->daemon_error_info = strndup(msg->data, msg->len);
        if (status->daemon_error_info == NULL) {
          PLOGE("malloc %s error info", daemon_name);

          break;
        }

        update_status(NULL);

        break;
      }
    }

    free(msg);
  }
}

static void rezygiskd_listener_stop(void) {
  if (monitor_sock_fd >= 0) close(monitor_sock_fd);
  monitor_sock_fd = -1;
  if (monitor_sock_path[0] != '\0') {
    unlink(monitor_sock_path);
    monitor_sock_path[0] = '\0';
  }
}

#define MAX_RETRY_COUNT 5

#define CREATE_ZYGOTE_START_COUNTER(abi)               \
  static struct timespec last_zygote##abi = { 0, 0 };  \
  static bool started_once##abi = false;               \
  static int count_zygote##abi = 0;                    \
  static bool should_stop_inject##abi(void) {          \
    struct timespec now = { 0, 0 };                    \
    clock_gettime(CLOCK_MONOTONIC, &now);              \
    if (started_once##abi &&                           \
        now.tv_sec - last_zygote##abi.tv_sec < 30)     \
      count_zygote##abi++;                             \
    else                                               \
      count_zygote##abi = 0;                           \
    last_zygote##abi = now;                            \
    return count_zygote##abi >= MAX_RETRY_COUNT;       \
  }

CREATE_ZYGOTE_START_COUNTER(64)
CREATE_ZYGOTE_START_COUNTER(32)

static void unblock_sigchld(void) {
  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGCHLD);
  sigprocmask(SIG_UNBLOCK, &mask, NULL);
}

static bool ensure_daemon_created(bool is_64bit) {
  struct rezygiskd_status *status = is_64bit ? &status64 : &status32;
  if (status->daemon_pid != -1) {
    LOGI("ReZygiskd%s already running", is_64bit ? "64" : "32");

    return status->daemon_running;
  }

  pid_t pid = fork();
  if (pid < 0) {
    PLOGE("create ReZygiskd%s", is_64bit ? "64" : "32");

    return false;
  }

  if (pid == 0) {
    unblock_sigchld();

    const char *daemon_name = is_64bit ? "./bin/zygiskd64" : "./bin/zygiskd32";
    execl(daemon_name, daemon_name, NULL);

    PLOGE("exec ReZygiskd%s failed", is_64bit ? "64" : "32");

    _exit(1);
  }

  status->supported = true;
  status->daemon_pid = pid;
  status->daemon_running = true;

  return true;
}

#define CHECK_DAEMON_EXIT(abi)                                                                    \
  if (status##abi.supported && status##abi.daemon_running && pid == status##abi.daemon_pid) {     \
    if (WIFSTOPPED(sigchld_status)) continue;                                                     \
    char status_str[64];                                                                          \
    parse_status(sigchld_status, status_str, sizeof(status_str));                                 \
                                                                                                  \
    LOGW("daemon" #abi " pid %d exited: %s", pid, status_str);                                    \
    status##abi.daemon_running = false;                                                           \
    status##abi.daemon_pid = -2;                                                                  \
                                                                                                  \
    if (!status##abi.daemon_error_info) {                                                         \
      status##abi.daemon_error_info = strdup(status_str);                                         \
      if (!status##abi.daemon_error_info) {                                                       \
        LOGE("malloc daemon" #abi " error info failed");                                          \
      }                                                                                           \
    }                                                                                             \
                                                                                                  \
    update_status(NULL);                                                                          \
    continue;                                                                                     \
  }

#define APP_PROCESS "/system/bin/app_process"
#define APP_PROCESS_64 APP_PROCESS "64"
#define APP_PROCESS_32 APP_PROCESS "32"

#define PRE_INJECT(abi, is_64)                                        \
  if (strcmp(program, APP_PROCESS_##abi) == 0) {                      \
    tracer = "./bin/zygisk-ptrace" #abi;                              \
    is_tango = false;                                                 \
    status##abi.zygote_injected = false;                              \
                                                                      \
    if (should_stop_inject##abi()) {                                  \
      LOGW("Zygote" #abi " restart too many times, stop injecting");  \
                                                                      \
      request_stop_init("Zygote crashed");                            \
      update_status(NULL);                                            \
                                                                      \
      break;                                                          \
    }                                                                 \
                                                                      \
    if (!ensure_daemon_created(is_64)) {                              \
      LOGW("ReZygiskd " #abi "-bit not running, stop injecting");     \
                                                                      \
      request_stop_init("ReZygiskd not running");                     \
      update_status(NULL);                                            \
                                                                      \
      break;                                                          \
    }                                                                 \
  }

#define PRE_INJECT_TANGO                                           \
  if (strcmp(program, "/system_ext/bin/tango_translator") == 0) {  \
    tracer = "./bin/zygisk-ptrace32";                              \
    is_tango = true;                                               \
    status32.zygote_injected = false;                              \
                                                                   \
    if (should_stop_inject32()) {                                  \
      LOGW("Tango restart too many times, stop injecting");        \
                                                                   \
      request_stop_init("Zygote crashed");                         \
      update_status(NULL);                                         \
                                                                   \
      break;                                                       \
    }                                                              \
                                                                   \
    if (!ensure_daemon_created(false)) {                           \
      LOGW("ReZygiskd 32-bit not running, stop injecting");        \
                                                                   \
      request_stop_init("ReZygiskd not running");                  \
      update_status(NULL);                                         \
                                                                   \
      break;                                                       \
    }                                                              \
  }

static int sigchld_signal_fd = -1;
static struct signalfd_siginfo sigchld_fdsi;
static int sigchld_status;

static pid_t *sigchld_process = NULL;
static size_t sigchld_process_count = 0;

static bool claim_init_tracer(void) {
  if (ptrace(PTRACE_SEIZE, 1, 0, PTRACE_O_TRACEFORK) == -1) {
    if (errno == EPERM) {
      LOGW("Another process is already tracing init");

      update_status("❌ Multiple Zygisks functioning");
    } else {
      PLOGE("failed to seize init");
    }

    return false;
  }

  return true;
}

static bool sigchld_listener_init(void) {
  sigchld_process = NULL;
  sigchld_process_count = 0;

  sigset_t mask;
  sigemptyset(&mask);
  sigaddset(&mask, SIGCHLD);

  if (sigprocmask(SIG_BLOCK, &mask, NULL) == -1) {
    PLOGE("set sigprocmask");

    return false;
  }

  sigchld_signal_fd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
  if (sigchld_signal_fd == -1) {
    PLOGE("create signalfd");

    return false;
  }

  return true;
}

static void clear_tracked_pid(pid_t pid) {
  for (size_t i = 0; i < sigchld_process_count; i++) {
    if (sigchld_process[i] == pid) {
      sigchld_process[i] = 0;
      break;
    }
  }
}

static void release_tracked_pids(bool force_detach) {
  for (size_t i = 0; i < sigchld_process_count; i++) {
    pid_t p = sigchld_process[i];
    if (p <= 0) continue;

    if (ptrace(PTRACE_INTERRUPT, p, 0, 0) == -1 && errno == ESRCH) {
      sigchld_process[i] = 0;
      continue;
    }

    if (force_detach) {
      int st = 0;
      pid_t w = TEMP_FAILURE_RETRY(waitpid(p, &st, __WALL));
      if (w == p && WIFSTOPPED(st)) {
        int sig = (WPTEVENT(st) == 0) ? WSTOPSIG(st) : 0;
        if (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) sig = 0;
        ptrace(PTRACE_DETACH, p, 0, sig);
      }
      sigchld_process[i] = 0;
    }
  }
}

static void sigchld_listener_callback(void) {
  while (1) {
    ssize_t s = read(sigchld_signal_fd, &sigchld_fdsi, sizeof(sigchld_fdsi));
    if (s == -1) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;

      PLOGE("read signalfd");

      break;
    }

    if (s != (ssize_t)sizeof(sigchld_fdsi)) {
      LOGE("read %zd != %zu", s, sizeof(sigchld_fdsi));

      continue;
    }

    if (sigchld_fdsi.ssi_signo != SIGCHLD) {
      LOGE("No sigchld received");

      continue;
    }

    int pid;
    while ((pid = waitpid(-1, &sigchld_status, __WALL | WNOHANG)) != 0) {
      if (pid == -1) {
        if (errno == EINTR) continue;
        if (errno != ECHILD) PLOGE("waitpid");
        break;
      }

      if (pid == 1) {
        if (STOPPED_WITH(SIGTRAP, PTRACE_EVENT_FORK)) {
          long child_pid = 0;
          ptrace(PTRACE_GETEVENTMSG, pid, 0, &child_pid);

          LOGV("Forked %ld", child_pid);
        } else if (STOPPED_WITH(SIGTRAP, PTRACE_EVENT_STOP) &&
                   (tracing_state == STOPPING || tracing_state == EXITING)) {
          if (ptrace(PTRACE_DETACH, 1, 0, 0) == -1 && errno != ESRCH) {
            PLOGE("failed to detach init");
            ptrace(PTRACE_CONT, 1, 0, 0);

            continue;
          }

          if (tracing_state == EXITING) {
            LOGI("Detached init for exit");
            release_tracked_pids(true);
            update_status(NULL);
            monitor_events_stop();
          } else {
            tracing_state = STOPPED;
            LOGI("Stopped tracing init");
            release_tracked_pids(false);
            update_status(NULL);
          }

          continue;
        }

        if (WIFSTOPPED(sigchld_status)) {
          if (WPTEVENT(sigchld_status) == 0) {
            int stop_sig = WSTOPSIG(sigchld_status);
            if (stop_sig != SIGSTOP && stop_sig != SIGTSTP && stop_sig != SIGTTIN && stop_sig != SIGTTOU) {
              LOGW("Injecting signal sent to init: %s %d", sigabbrev_np(stop_sig), stop_sig);

              ptrace(PTRACE_CONT, pid, 0, stop_sig);

              continue;
            } else {
              LOGW("Suppressing stop signal sent to init: %s %d", sigabbrev_np(stop_sig), stop_sig);
            }
          }

          ptrace(PTRACE_CONT, pid, 0, 0);
        }

        continue;
      }

      CHECK_DAEMON_EXIT(64)
      CHECK_DAEMON_EXIT(32)

      pid_t state = 0;
      for (size_t i = 0; i < sigchld_process_count; i++) {
        if (sigchld_process[i] != pid) continue;

        state = sigchld_process[i];
        break;
      }

      if (state == 0) {
        if (!WIFSTOPPED(sigchld_status)) continue;

        if (tracing_state != TRACING) {
          int sig = (WPTEVENT(sigchld_status) == 0) ? WSTOPSIG(sigchld_status) : 0;
          int stop_sig = (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) ? 0 : sig;
          ptrace(PTRACE_DETACH, pid, 0, stop_sig);
          continue;
        }

        LOGV("New process %d attached", pid);

        bool stored = false;
        for (size_t i = 0; i < sigchld_process_count; i++) {
          if (sigchld_process[i] != 0) continue;

          sigchld_process[i] = pid;
          stored = true;
          break;
        }

        if (!stored) {
          pid_t *new_sigchld_process = realloc(sigchld_process, sizeof(pid_t) * (sigchld_process_count + 1));
          if (new_sigchld_process == NULL) {
            PLOGE("realloc sigchld_process");

            if (WIFSTOPPED(sigchld_status)) {
              ptrace(PTRACE_DETACH, pid, 0, 0);
            }
            continue;
          }
          sigchld_process = new_sigchld_process;
          sigchld_process[sigchld_process_count++] = pid;
        }

        ptrace(PTRACE_SETOPTIONS, pid, 0, PTRACE_O_TRACEEXEC);
        ptrace(PTRACE_CONT, pid, 0, 0);

        continue;
      } else {
        if (STOPPED_WITH(SIGTRAP, PTRACE_EVENT_EXEC)) {
          char program[PATH_MAX];
          if (get_program(pid, program, sizeof(program)) == -1) {
            LOGW("failed to get program %d", pid);

            clear_tracked_pid(pid);
            ptrace(PTRACE_DETACH, pid, 0, 0);
            continue;
          }

          LOGV("%d program %s", pid, program);

          const char *tracer = NULL;
          bool is_tango = false;

          do {
            if (tracing_state != TRACING) {
              LOGD("Stopped injecting %d because status is not set to tracing", pid);

              break;
            }

            PRE_INJECT(64, true)
            PRE_INJECT(32, false)
            PRE_INJECT_TANGO

            if (tracer != NULL) {
              bool is_64 = (strcmp(program, APP_PROCESS_64) == 0);
              bool do_restart = is_64 ? started_once64 : started_once32;
              if (is_64) started_once64 = true;
              else started_once32 = true;

              LOGD("Stopping %d (program: %s, tracer: %s, tango: %s)", pid, program, tracer, is_tango ? "true" : "false");

              kill(pid, SIGSTOP);
              ptrace(PTRACE_CONT, pid, 0, 0);

              while (1) {
                if (TEMP_FAILURE_RETRY(waitpid(pid, &sigchld_status, __WALL)) == -1) {
                  PLOGE("waitpid before tracer handoff");
                  sigchld_status = 0;
                  break;
                }
                if (!WIFSTOPPED(sigchld_status) || STOPPED_WITH(SIGSTOP, 0)) break;

                int sig = (WPTEVENT(sigchld_status) == 0) ? WSTOPSIG(sigchld_status) : 0;
                int fwd = (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) ? 0 : sig;
                ptrace(PTRACE_CONT, pid, 0, fwd);
              }

              if (STOPPED_WITH(SIGSTOP, 0)) {
                LOGD("Detaching %d", pid);
                if (ptrace(PTRACE_DETACH, pid, 0, SIGSTOP) == -1) {
                  PLOGE("PTRACE_DETACH before tracer handoff");
                  break;
                }

                sigchld_status = 0;
                int p = fork_dont_care();
                if (p == 0) {
                  unblock_sigchld();

                  char pid_str[32];
                  snprintf(pid_str, sizeof(pid_str), "%d", pid);

                  LOGI("exec tracer command: %s trace %s%s%s", tracer, pid_str, do_restart ? " --restart" : "", is_tango ? " --tango" : "");

                  if (do_restart) {
                    if (is_tango) {
                      execl(tracer, basename(tracer), "trace", pid_str, "--restart", "--tango", NULL);
                    } else {
                      execl(tracer, basename(tracer), "trace", pid_str, "--restart", NULL);
                    }
                  } else {
                    if (is_tango) {
                      execl(tracer, basename(tracer), "trace", pid_str, "--tango", NULL);
                    } else {
                      execl(tracer, basename(tracer), "trace", pid_str, NULL);
                    }
                  }

                  PLOGE("exec");

                  kill(pid, SIGKILL);
                  _exit(1);
                } else if (p == -1) {
                  PLOGE("fork");

                  kill(pid, SIGKILL);
                }
              }
            }
          } while (false);

          clear_tracked_pid(pid);

          if (WIFSTOPPED(sigchld_status)) {
            LOGV("detach process %d", pid);
            ptrace(PTRACE_DETACH, pid, 0, 0);
          }
        } else if (WIFSTOPPED(sigchld_status)) {
          /* INFO: Forward non-exec stops without dropping pre-exec tracking */
          int sig = (WPTEVENT(sigchld_status) == 0) ? WSTOPSIG(sigchld_status) : 0;
          int stop_sig = (sig == SIGSTOP || sig == SIGTSTP || sig == SIGTTIN || sig == SIGTTOU) ? 0 : sig;
          if (tracing_state != TRACING) {
            clear_tracked_pid(pid);
            ptrace(PTRACE_DETACH, pid, 0, stop_sig);
          } else {
            ptrace(PTRACE_CONT, pid, 0, stop_sig);
          }
        } else {
          /* INFO: Process exited or was signaled before exec */
          clear_tracked_pid(pid);
        }
      }
    }
  }
}

static void sigchld_listener_stop(void) {
  release_tracked_pids(true);

  if (sigchld_signal_fd >= 0) close(sigchld_signal_fd);
  sigchld_signal_fd = -1;

  if (sigchld_process != NULL) free(sigchld_process);
  sigchld_process = NULL;
  sigchld_process_count = 0;
}

static char pre_section[2048];
static char post_section[2048];

static void append_fmt(char *buf, size_t cap, size_t *pos, const char *fmt, ...) {
  if (*pos >= cap) return;

  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
  va_end(ap);

  if (n > 0) {
    if ((size_t)n >= cap - *pos) *pos = cap - 1;
    else *pos += (size_t)n;
  }
}

static void write_json_escaped(FILE *fp, const char *s) {
  fputc('"', fp);
  if (s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      switch (*p) {
        case '"':  fputs("\\\"", fp); break;
        case '\\': fputs("\\\\", fp); break;
        case '\n': fputs("\\n", fp); break;
        case '\r': fputs("\\r", fp); break;
        case '\t': fputs("\\t", fp); break;
        default:
          if (*p < 0x20) fprintf(fp, "\\u%04x", *p);
          else fputc(*p, fp);
          break;
      }
    }
  }
  fputc('"', fp);
}

#define WRITE_STATUS_ABI(suffix)                                                            \
  if (status##suffix.supported) {                                                           \
    append_fmt(status_text, sizeof(status_text), &pos, ", ReZygisk " #suffix "-bit: ");     \
                                                                                            \
    if (tracing_state == EXITING)                                                           \
      append_fmt(status_text, sizeof(status_text), &pos, "❌");                              \
    else if (status##suffix.zygote_injected && status##suffix.daemon_running)               \
      append_fmt(status_text, sizeof(status_text), &pos, "✅");                              \
    else if (tracing_state != TRACING)                                                      \
      append_fmt(status_text, sizeof(status_text), &pos, "❌");                              \
    else                                                                                    \
      append_fmt(status_text, sizeof(status_text), &pos, "⚠️");                              \
                                                                                            \
    if (!status##suffix.daemon_running) {                                                   \
      if (status##suffix.daemon_error_info) {                                               \
        append_fmt(status_text, sizeof(status_text), &pos, "(ReZygiskd: %s)",               \
                   status##suffix.daemon_error_info);                                       \
      } else {                                                                              \
        append_fmt(status_text, sizeof(status_text), &pos, "(ReZygiskd: not running)");     \
      }                                                                                     \
    }                                                                                       \
  }

static bool commit_tmp_file(FILE *fp, const char *tmp_path, const char *dst_path, mode_t mode) {
  bool err = (ferror(fp) != 0);
  if (fclose(fp) != 0) err = true;
  if (err) {
    unlink(tmp_path);
    return false;
  }
  chmod(tmp_path, mode);
  if (rename(tmp_path, dst_path) == -1) {
    PLOGE("rename %s", dst_path);
    unlink(tmp_path);
    return false;
  }
  return true;
}

static bool update_status(const char *message) {
  FILE *prop = fopen(MODULE_PROP_TMP, "w");
  if (prop == NULL) {
    PLOGE("failed to open prop tmp");

    return false;
  }

  if (message) {
    fprintf(prop, "%s[%s] %s", pre_section, message, post_section);
    return commit_tmp_file(prop, MODULE_PROP_TMP, MODULE_PROP_PATH, 0644);
  }

  char status_text[512];
  size_t pos = 0;
  status_text[0] = '\0';
  append_fmt(status_text, sizeof(status_text), &pos, "Monitor: ");

  switch (tracing_state) {
    case TRACING: {
      append_fmt(status_text, sizeof(status_text), &pos, "✅");
      break;
    }
    case STOPPING:
    case STOPPED: {
      if (monitor_stop_reason && strcmp(monitor_stop_reason, "auto-detached after injection") == 0) {
        append_fmt(status_text, sizeof(status_text), &pos, "✅ (stealth)");
      } else {
        append_fmt(status_text, sizeof(status_text), &pos, "⛔");
      }
      break;
    }
    case EXITING: {
      append_fmt(status_text, sizeof(status_text), &pos, "❌");
      break;
    }
  }

  WRITE_STATUS_ABI(64)
  WRITE_STATUS_ABI(32)

  fprintf(prop, "%s[%s] %s", pre_section, status_text, post_section);
  if (!commit_tmp_file(prop, MODULE_PROP_TMP, MODULE_PROP_PATH, 0644)) {
    return false;
  }

  if (environment_information64.root_impl || environment_information32.root_impl) {
    FILE *json = fopen(STATE_JSON_TMP, "w");
    if (json == NULL) {
      PLOGE("failed to open state.json.tmp");

      return false;
    }

    const char *root_str = environment_information64.root_impl ? environment_information64.root_impl : environment_information32.root_impl;

    fprintf(json, "{\n  \"root\": ");
    write_json_escaped(json, root_str);
    fprintf(json, ",\n");

    fprintf(json, "  \"monitor\": {\n");
    fprintf(json, "    \"state\": \"%d\"", tracing_state);
    if (monitor_stop_reason) {
      fprintf(json, ",\n    \"reason\": ");
      write_json_escaped(json, monitor_stop_reason);
      fprintf(json, "\n");
    } else {
      fprintf(json, "\n");
    }

    if (status64.supported || status32.supported)
      fprintf(json, "  },\n");
    else
      fprintf(json, "  }\n");

    if (status64.supported || status32.supported) {
      fprintf(json, "  \"rezygiskd\": {\n");
      if (status64.supported) {
        fprintf(json, "    \"64\": {\n");
        fprintf(json, "      \"state\": %d,\n", status64.daemon_running ? 1 : 0);
        if (status64.daemon_error_info) {
          fprintf(json, "      \"reason\": ");
          write_json_escaped(json, status64.daemon_error_info);
          fprintf(json, ",\n");
        }
        fprintf(json, "      \"modules\": [");

        if (environment_information64.modules) {
          for (uint32_t i = 0; i < environment_information64.modules_len; i++) {
            if (i > 0) fprintf(json, ", ");
            write_json_escaped(json, environment_information64.modules[i]);
          }
        }

        fprintf(json, "]\n    }%s\n", status32.supported ? "," : "");
      }

      if (status32.supported) {
        fprintf(json, "    \"32\": {\n");
        fprintf(json, "      \"state\": %d,\n", status32.daemon_running ? 1 : 0);
        if (status32.daemon_error_info) {
          fprintf(json, "      \"reason\": ");
          write_json_escaped(json, status32.daemon_error_info);
          fprintf(json, ",\n");
        }
        fprintf(json, "      \"modules\": [");

        if (environment_information32.modules) {
          for (uint32_t i = 0; i < environment_information32.modules_len; i++) {
            if (i > 0) fprintf(json, ", ");
            write_json_escaped(json, environment_information32.modules[i]);
          }
        }

        fprintf(json, "]\n    }\n");
      }

      fprintf(json, "  },\n");

      fprintf(json, "  \"zygote\": {\n");
      if (status64.supported) {
        fprintf(json, "    \"64\": %d%s\n", status64.zygote_injected ? 1 : 0, status32.supported ? "," : "");
      }
      if (status32.supported) {
        fprintf(json, "    \"32\": %d\n", status32.zygote_injected ? 1 : 0);
      }
      fprintf(json, "  }\n");
    }

    fprintf(json, "}\n");
    commit_tmp_file(json, STATE_JSON_TMP, STATE_JSON_PATH, 0600);
  } else {
    if (remove(STATE_JSON_PATH) == -1 && errno != ENOENT) {
      PLOGE("failed to remove state.json");
    }
  }

  LOGI("status updated: %s", status_text);

  return true;
}

static bool prepare_environment(void) {
  FILE *orig_prop = fopen(MODULE_PROP_PATH, "r");
  if (orig_prop == NULL) {
    PLOGE("failed to open orig prop");

    return false;
  }

  pre_section[0] = '\0';
  post_section[0] = '\0';
  size_t pre_pos = 0;
  size_t post_pos = 0;
  bool after_description = false;

  char line[1024];
  while (fgets(line, sizeof(line), orig_prop) != NULL) {
    if (strncmp(line, "description=", sizeof("description=") - 1) == 0) {
      append_fmt(pre_section, sizeof(pre_section), &pre_pos, "description=");
      append_fmt(post_section, sizeof(post_section), &post_pos, "%s", line + (sizeof("description=") - 1));
      after_description = true;

      continue;
    }

    if (after_description) append_fmt(post_section, sizeof(post_section), &post_pos, "%s", line);
    else append_fmt(pre_section, sizeof(pre_section), &pre_pos, "%s", line);
  }

  fclose(orig_prop);

  bool has_64 = (access("./bin/zygiskd64", X_OK) == 0);
  bool has_32 = (access("./bin/zygiskd32", X_OK) == 0);
  char zygote_prop[PROP_VALUE_MAX] = { 0 };
  __system_property_get("ro.zygote", zygote_prop);

  char abi32_prop[PROP_VALUE_MAX] = { 0 };
  __system_property_get("ro.product.cpu.abilist32", abi32_prop);
  char sys_abi_prop[PROP_VALUE_MAX] = { 0 };
  __system_property_get("ro.system.product.cpu.abilist", sys_abi_prop);
  char sys_abi_wrapped[PROP_VALUE_MAX + 3];
  snprintf(sys_abi_wrapped, sizeof(sys_abi_wrapped), ",%s,", sys_abi_prop);
  bool has_32_abi = abi32_prop[0] != '\0' ||
                    strstr(sys_abi_prop, "armeabi") != NULL ||
                    strstr(sys_abi_wrapped, ",x86,") != NULL;
  bool has_active_tango = has_32 && has_32_abi && (access("/system_ext/bin/tango_translator", X_OK) == 0);

  if (zygote_prop[0] != '\0') {
    expect_zygote64 = has_64 && (strstr(zygote_prop, "64") != NULL);
    expect_zygote32 = has_32 && (strstr(zygote_prop, "32") != NULL || has_active_tango);
  } else {
    expect_zygote64 = has_64;
    expect_zygote32 = has_32;
  }

  LOGI("Expected boot zygotes: 64=%d, 32=%d (ro.zygote=%s)", expect_zygote64, expect_zygote32, zygote_prop);

  return true;
}

void init_monitor(void) {
  LOGI("ReZygisk %s", ZKSU_VERSION);

  if (!prepare_environment()) exit(1);

  if (!monitor_events_init()) exit(1);

  if (!rezygiskd_listener_init()) {
    LOGE("failed to create socket");

    close(monitor_epoll_fd);

    exit(1);
  }

  if (!monitor_events_register_event(rezygiskd_listener_callback, monitor_sock_fd, EPOLLIN | EPOLLET)) {
    rezygiskd_listener_stop();
    close(monitor_epoll_fd);
    exit(1);
  }

  if (!sigchld_listener_init()) {
    LOGE("failed to create signalfd");

    rezygiskd_listener_stop();
    close(monitor_epoll_fd);

    exit(1);
  }

  if (!monitor_events_register_event(sigchld_listener_callback, sigchld_signal_fd, EPOLLIN | EPOLLET)) {
    sigchld_listener_stop();
    rezygiskd_listener_stop();
    close(monitor_epoll_fd);
    exit(1);
  }

  if (!claim_init_tracer()) {
    sigchld_listener_stop();
    rezygiskd_listener_stop();
    close(monitor_epoll_fd);
    exit(1);
  }

  monitor_events_loop();

  rezygiskd_listener_stop();
  sigchld_listener_stop();

  free(status64.daemon_error_info);
  free(status32.daemon_error_info);

  free((void *)environment_information64.root_impl);
  if (environment_information64.modules) {
    for (uint32_t i = 0; i < environment_information64.modules_len; i++) {
      free((void *)environment_information64.modules[i]);
    }
    free((void *)environment_information64.modules);
  }

  free((void *)environment_information32.root_impl);
  if (environment_information32.modules) {
    for (uint32_t i = 0; i < environment_information32.modules_len; i++) {
      free((void *)environment_information32.modules[i]);
    }
    free((void *)environment_information32.modules);
  }

  LOGI("Terminating ReZygisk monitor");
}

int send_control_command(enum rezygiskd_command cmd) {
  int sockfd = socket(PF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (sockfd == -1) return -1;

  struct sockaddr_un addr = {
    .sun_family = AF_UNIX,
    .sun_path = { 0 }
  };

  int n = snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", rezygiskd_get_path(), SOCKET_NAME);
  if (n < 0 || (size_t)n >= sizeof(addr.sun_path)) {
    close(sockfd);
    return -1;
  }

  socklen_t socklen = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + (size_t)n + 1);

  struct rzd_msg_header msg = {
    .cmd = (uint8_t)cmd,
    .len = 0
  };
  ssize_t nsend = TEMP_FAILURE_RETRY(sendto(sockfd, (void *)&msg, sizeof(msg), MSG_NOSIGNAL, (struct sockaddr *)&addr, socklen));

  close(sockfd);

  return nsend != (ssize_t)sizeof(struct rzd_msg_header) ? -1 : 0;
}
