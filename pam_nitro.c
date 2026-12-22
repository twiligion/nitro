#define PAM_SM_SESSION
#include <security/pam_appl.h>
#include <security/pam_modules.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <syslog.h>
#include <unistd.h>

#define NITRO_BIN "/usr/local/sbin/nitro"
#define STATE_BASE_DIR "/var/run/nitro"
#define STATE_DIR_MODE 0700
#define STATE_FILE_MODE 0600

#define LOCK_NAME "nitro.lock"
#define COUNT_NAME "nitro.count"
#define PID_NAME "nitro.pid"
#define PAM_DATA_USER "pam_nitro_user"
#define STOP_WAIT_MS 3000

static void cleanup_str(pam_handle_t *pamh __unused, void *data,
                        int error_status __unused) {
  free(data);
}

static int is_valid_username(const char *name) {
  if (!name || name[0] == '\0')
    return 0;
  if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
    return 0;
  if (strchr(name, '/') != NULL)
    return 0;
  return 1;
}

static int read_exact(int fd, void *buf, size_t len) {
  char *p = buf;
  while (len > 0) {
    ssize_t r = read(fd, p, len);
    if (r < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    if (r == 0)
      return -1;
    p += (size_t)r;
    len -= (size_t)r;
  }
  return 0;
}

static int write_all(int fd, const void *buf, size_t len) {
  const char *p = buf;
  while (len > 0) {
    ssize_t w = write(fd, p, len);
    if (w < 0) {
      if (errno == EINTR)
        continue;
      return -1;
    }
    p += (size_t)w;
    len -= (size_t)w;
  }
  return 0;
}

static int open_owned_dir(int parentfd, const char *name, int create,
                          int is_base) {
  int created = 0;
  int fd =
      openat(parentfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0 && errno == ENOENT && create) {
    if (mkdirat(parentfd, name, STATE_DIR_MODE) == 0) {
      created = 1;
    } else if (errno != EEXIST) {
      syslog(LOG_ERR, "pam_nitro: mkdirat(%s) failed: %s", name,
             strerror(errno));
      return -1;
    }
    fd =
        openat(parentfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
  }
  if (fd < 0) {
    if (create || errno != ENOENT)
      syslog(LOG_ERR, "pam_nitro: openat(%s) failed: %s", name,
             strerror(errno));
    return -1;
  }

  if (created) {
    if (fchown(fd, 0, 0) < 0 || fchmod(fd, STATE_DIR_MODE) < 0) {
      syslog(LOG_ERR, "pam_nitro: fchown/fchmod(%s) failed: %s", name,
             strerror(errno));
      close(fd);
      return -1;
    }
  }

  struct stat sb;
  if (fstat(fd, &sb) < 0) {
    syslog(LOG_ERR, "pam_nitro: fstat(%s) failed: %s", name, strerror(errno));
    close(fd);
    return -1;
  }

  mode_t perm = sb.st_mode & 07777;
  int bad_mode = is_base ? ((perm & 07022) != 0) : (perm != STATE_DIR_MODE);

  if (!S_ISDIR(sb.st_mode) || sb.st_uid != 0 || sb.st_gid != 0 || bad_mode) {
    syslog(LOG_ERR,
           "pam_nitro: %s has unsafe owner/mode (uid=%u gid=%u mode=%04o)",
           name, (unsigned)sb.st_uid, (unsigned)sb.st_gid, (unsigned)perm);
    close(fd);
    return -1;
  }

  return fd;
}

static int open_state_dir(const char *user, int create) {
  if (!is_valid_username(user))
    return -1;

  int basefd = open_owned_dir(AT_FDCWD, STATE_BASE_DIR, create, 1);
  if (basefd < 0)
    return -1;

  int statefd = open_owned_dir(basefd, user, create, 0);
  close(basefd);
  return statefd;
}

static long read_long_at(int dirfd, const char *name, long defval) {
  int fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0)
    return defval;

  char buf[64];
  ssize_t n;
  do {
    n = read(fd, buf, sizeof(buf) - 1);
  } while (n < 0 && errno == EINTR);
  close(fd);

  if (n <= 0)
    return defval;

  buf[n] = '\0';
  errno = 0;
  char *end = NULL;
  long val = strtol(buf, &end, 10);
  if (errno != 0 || end == buf || (*end != '\0' && *end != '\n'))
    return defval;

  return val;
}

static int write_long_at(int dirfd, const char *name, long val) {
  int fd =
      openat(dirfd, name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
             STATE_FILE_MODE);
  if (fd < 0)
    return -1;

  char buf[64];
  int n = snprintf(buf, sizeof(buf), "%ld\n", val);
  int rc =
      (n > 0 && (size_t)n < sizeof(buf)) ? write_all(fd, buf, (size_t)n) : -1;
  close(fd);
  return rc;
}

static int open_lock_at(int dirfd) {
  int fd = openat(dirfd, LOCK_NAME, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC,
                  STATE_FILE_MODE);
  if (fd < 0)
    return -1;

  while (flock(fd, LOCK_EX) < 0) {
    if (errno == EINTR)
      continue;
    close(fd);
    return -1;
  }
  return fd;
}

static int pid_is_alive(pid_t pid) {
  if (pid <= 1)
    return 0;
  return (kill(pid, 0) == 0 || errno == EPERM);
}

static int env_has_key(char **envp, const char *key) {
  size_t klen = strlen(key);
  for (size_t i = 0; envp[i] != NULL; i++) {
    if (strncmp(envp[i], key, klen) == 0 && envp[i][klen] == '=')
      return 1;
  }
  return 0;
}

static char **build_nitro_env(pam_handle_t *pamh, const struct passwd *pw) {
  char **pam_env = pam_getenvlist(pamh);
  size_t count = 0;
  if (pam_env) {
    while (pam_env[count] != NULL)
      count++;
  }

  const char *shell =
      (pw->pw_shell && pw->pw_shell[0] != '\0') ? pw->pw_shell : "/bin/sh";
  const struct {
    const char *key;
    const char *val;
  } defaults[] = {
      {"HOME", pw->pw_dir},
      {"USER", pw->pw_name},
      {"LOGNAME", pw->pw_name},
      {"SHELL", shell},
      {"PATH", "/sbin:/bin:/usr/sbin:/usr/bin:/usr/local/sbin:/usr/local/bin"},
  };
  size_t ndef = sizeof(defaults) / sizeof(defaults[0]);

  char **envp = calloc(count + ndef + 1, sizeof(*envp));
  if (!envp)
    return NULL;

  for (size_t i = 0; i < count; i++)
    envp[i] = pam_env[i];

  size_t idx = count;
  for (size_t i = 0; i < ndef; i++) {
    if (env_has_key(envp, defaults[i].key))
      continue;
    char *entry = NULL;
    if (asprintf(&entry, "%s=%s", defaults[i].key, defaults[i].val) < 0)
      return NULL;
    envp[idx++] = entry;
  }
  envp[idx] = NULL;
  return envp;
}

static pid_t spawn_nitro(pam_handle_t *pamh, struct passwd *pw) {
  char service_dir[PATH_MAX];
  int n = snprintf(service_dir, sizeof(service_dir), "%s/.config/nitro",
                   pw->pw_dir);
  if (n <= 0 || (size_t)n >= sizeof(service_dir)) {
    syslog(LOG_ERR, "pam_nitro: service dir path too long for %s", pw->pw_name);
    return -1;
  }

  struct stat sb;
  if (stat(service_dir, &sb) == 0) {
    if (!S_ISDIR(sb.st_mode)) {
      syslog(LOG_WARNING, "pam_nitro: %s is not a directory", service_dir);
      return -1;
    }
  } else if (errno == ENOENT || errno == ENOTDIR) {
    syslog(LOG_WARNING, "pam_nitro: %s does not exist", service_dir);
    return -1;
  }

  int pfd[2];
  if (pipe2(pfd, O_CLOEXEC) < 0) {
    syslog(LOG_ERR, "pam_nitro: pipe2 failed: %s", strerror(errno));
    return -1;
  }

  pid_t pid = fork();
  if (pid < 0) {
    close(pfd[0]);
    close(pfd[1]);
    syslog(LOG_ERR, "pam_nitro: fork failed: %s", strerror(errno));
    return -1;
  }

  if (pid == 0) {
    close(pfd[0]);
    if (setsid() < 0) {
      pid_t err = -1;
      (void)write_all(pfd[1], &err, sizeof(err));
      _exit(127);
    }

    pid_t grandchild = fork();
    if (grandchild < 0) {
      pid_t err = -1;
      (void)write_all(pfd[1], &err, sizeof(err));
      _exit(127);
    }
    if (grandchild > 0) {
      (void)write_all(pfd[1], &grandchild, sizeof(grandchild));
      close(pfd[1]);
      _exit(0);
    }

    close(pfd[1]);
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
      dup2(devnull, STDIN_FILENO);
      dup2(devnull, STDOUT_FILENO);
      dup2(devnull, STDERR_FILENO);
      if (devnull > 2)
        close(devnull);
    }

    if (setgid(pw->pw_gid) != 0 || initgroups(pw->pw_name, pw->pw_gid) != 0 ||
        setuid(pw->pw_uid) != 0)
      _exit(127);

    (void)chdir(pw->pw_dir);

    char **envp = build_nitro_env(pamh, pw);
    if (!envp)
      _exit(127);

    closefrom(3);

    char *args[] = {(char *)NITRO_BIN, service_dir, NULL};
    execve(NITRO_BIN, args, envp);
    _exit(127);
  }

  close(pfd[1]);
  pid_t nitro_pid = -1;
  if (read_exact(pfd[0], &nitro_pid, sizeof(nitro_pid)) != 0)
    nitro_pid = -1;
  close(pfd[0]);

  while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
    ;

  return nitro_pid;
}

static void stop_nitro(pid_t pid) {
  if (!pid_is_alive(pid))
    return;

  kill(pid, SIGTERM);

  int elapsed = 0;
  while (elapsed < STOP_WAIT_MS) {
    if (!pid_is_alive(pid))
      return;
    usleep(100000);
    elapsed += 100;
  }

  if (pid_is_alive(pid))
    kill(pid, SIGKILL);
}

PAM_EXTERN int pam_sm_open_session(pam_handle_t *pamh, int flags __unused,
                                   int argc __unused,
                                   const char **argv __unused) {
  const char *user = NULL;
  if (pam_get_user(pamh, &user, NULL) != PAM_SUCCESS || !user)
    return PAM_IGNORE;

  struct passwd *pw = getpwnam(user);
  if (!pw || pw->pw_uid == 0 || !is_valid_username(pw->pw_name))
    return PAM_IGNORE;

  const char *runtime_dir = pam_getenv(pamh, "XDG_RUNTIME_DIR");
  if (!runtime_dir || runtime_dir[0] == '\0') {
    syslog(LOG_WARNING, "pam_nitro: XDG_RUNTIME_DIR is not set for %s",
           pw->pw_name);
    return PAM_IGNORE;
  }

  char sock_path[512];
  char sock_env[540];
  int n = snprintf(sock_path, sizeof(sock_path), "%s/nitro.sock", runtime_dir);
  if (n <= 0 || (size_t)n >= sizeof(sock_path))
    return PAM_IGNORE;

  snprintf(sock_env, sizeof(sock_env), "NITRO_SOCK=%s", sock_path);
  if (pam_putenv(pamh, sock_env) != PAM_SUCCESS)
    return PAM_IGNORE;

  char *saved_user = strdup(pw->pw_name);
  if (!saved_user)
    return PAM_IGNORE;

  int statefd = open_state_dir(pw->pw_name, 1);
  if (statefd < 0) {
    free(saved_user);
    return PAM_IGNORE;
  }

  int lockfd = open_lock_at(statefd);
  if (lockfd < 0) {
    syslog(LOG_ERR, "pam_nitro: lock failed for %s: %s", pw->pw_name,
           strerror(errno));
    close(statefd);
    free(saved_user);
    return PAM_IGNORE;
  }

  long count = read_long_at(statefd, COUNT_NAME, 0);
  pid_t pid = (pid_t)read_long_at(statefd, PID_NAME, -1);
  if (count < 0)
    count = 0;

  pid_t spawned_pid = -1;
  if (count == 0 || !pid_is_alive(pid)) {
    spawned_pid = spawn_nitro(pamh, pw);
    if (spawned_pid > 1) {
      if (write_long_at(statefd, PID_NAME, (long)spawned_pid) != 0)
        syslog(LOG_ERR, "pam_nitro: failed to write %s for %s", PID_NAME,
               pw->pw_name);
    } else {
      syslog(LOG_ERR, "pam_nitro: failed to spawn %s for %s", NITRO_BIN,
             pw->pw_name);
    }
  }

  if (write_long_at(statefd, COUNT_NAME, count + 1) != 0) {
    syslog(LOG_ERR, "pam_nitro: failed to write %s for %s", COUNT_NAME,
           pw->pw_name);
    if (spawned_pid > 1) {
      stop_nitro(spawned_pid);
      unlinkat(statefd, PID_NAME, 0);
    }
    close(lockfd);
    close(statefd);
    free(saved_user);
    return PAM_IGNORE;
  }

  if (pam_set_data(pamh, PAM_DATA_USER, saved_user, cleanup_str) !=
      PAM_SUCCESS) {
    (void)write_long_at(statefd, COUNT_NAME, count);
    if (spawned_pid > 1) {
      stop_nitro(spawned_pid);
      unlinkat(statefd, PID_NAME, 0);
    }
    close(lockfd);
    close(statefd);
    free(saved_user);
    return PAM_IGNORE;
  }

  close(lockfd);
  close(statefd);
  return PAM_SUCCESS;
}

PAM_EXTERN int pam_sm_close_session(pam_handle_t *pamh, int flags __unused,
                                    int argc __unused,
                                    const char **argv __unused) {
  const char *user = NULL;
  if (pam_get_data(pamh, PAM_DATA_USER, (const void **)&user) != PAM_SUCCESS ||
      !is_valid_username(user))
    return PAM_IGNORE;

  int statefd = open_state_dir(user, 0);
  if (statefd < 0)
    return PAM_IGNORE;

  int lockfd = open_lock_at(statefd);
  if (lockfd < 0) {
    close(statefd);
    return PAM_IGNORE;
  }

  long count = read_long_at(statefd, COUNT_NAME, 0);
  if (count > 0)
    count--;

  if (count <= 0) {
    pid_t pid = (pid_t)read_long_at(statefd, PID_NAME, -1);
    stop_nitro(pid);
    unlinkat(statefd, PID_NAME, 0);
    unlinkat(statefd, COUNT_NAME, 0);
  } else if (write_long_at(statefd, COUNT_NAME, count) != 0) {
    syslog(LOG_ERR, "pam_nitro: failed to update %s for %s", COUNT_NAME, user);
  }

  close(lockfd);
  close(statefd);
  return PAM_SUCCESS;
}
