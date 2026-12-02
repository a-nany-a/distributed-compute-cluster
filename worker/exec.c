#define _DEFAULT_SOURCE
#define _DARWIN_C_SOURCE
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <limits.h>

#include "worker.h"

#define MB_TO_BYTES (1024ULL * 1024ULL)

static int copy_binary(
    const char *source,
    const char *destination
) {
    int src_fd = open(source, O_RDONLY);

    if (src_fd < 0) {
        return -1;
    }

    struct stat st;

    if (fstat(src_fd, &st) < 0) {
        close(src_fd);
        return -1;
    }

    int dst_fd = open(
        destination,
        O_WRONLY | O_CREAT | O_EXCL,
        0700
    );

    if (dst_fd < 0) {
        close(src_fd);
        return -1;
    }

    char buffer[8192];
    ssize_t bytes_read;
    int result = 0;

    while ((bytes_read = read(src_fd, buffer, sizeof(buffer))) > 0) {
        ssize_t offset = 0;

        while (offset < bytes_read) {
            ssize_t bytes_written = write(
                dst_fd,
                buffer + offset,
                (size_t)(bytes_read - offset)
            );

            if (bytes_written < 0) {
                if (errno == EINTR) {
                    continue;
                }

                result = -1;
                break;
            }

            offset += bytes_written;
        }

        if (result < 0) {
            break;
        }
    }

    if (bytes_read < 0) {
        result = -1;
    }

    if (fchmod(dst_fd, st.st_mode & 0777) < 0) {
        result = -1;
    }

    close(src_fd);
    close(dst_fd);

    return result;
}

static const char *get_basename(const char *path) {
    const char *slash = strrchr(path, '/');

    return slash ? slash + 1 : path;
}

static int setup_workdir(
    const char *workdir,
    const char *binary_source,
    const char *binary_name,
    char *executable,
    size_t executable_size
) {
    if (chdir(workdir) < 0) {
        return -1;
    }

    if (chdir(workdir) < 0) {
        return -1;
    }

    if (binary_source != NULL) {
        const char *name = get_basename(binary_name);

        if (*name == '\0') {
            return -1;
        }

        char local_binary[256];

        if (snprintf(
            local_binary,
            sizeof(local_binary),
            "%s",
            name
        ) >= (int)sizeof(local_binary)) {
            return -1;
        }

        if (copy_binary(binary_source, local_binary) < 0) {
            return -1;
        }

        if (snprintf(
            executable,
            executable_size,
            "./%s",
            local_binary
        ) >= (int)executable_size) {
            return -1;
        }
    } else {
        if (snprintf(
            executable,
            executable_size,
            "%s",
            binary_name
        ) >= (int)executable_size) {
            return -1;
        }
    }

    return 0;
}

static int drop_privileges(
    const char *binary_path
) {
    if (geteuid() != 0) {
        return 0;
    }

    struct passwd *user = getpwnam("nobody");

    if (user == NULL) {
        return -1;
    }

    if (chown(".", user->pw_uid, user->pw_gid) < 0) {
        return -1;
    }

    if (chmod(".", 0700) < 0) {
        return -1;
    }

    if (strcmp(binary_path, "") != 0 &&
        binary_path[0] == '.' &&
        chown(binary_path, user->pw_uid, user->pw_gid) < 0) {
        return -1;
    }

    if (chown("checkpoint", user->pw_uid, user->pw_gid) < 0)
        return -1;

    if (setgroups(0, NULL) < 0) {
        return -1;
    }

    if (setgid(user->pw_gid) < 0) {
        return -1;
    }

    if (setuid(user->pw_uid) < 0) {
        return -1;
    }

    return 0;
}

static int apply_resource_limits(const job_spec_t *spec) {
    struct rlimit limit;

    if (spec->time_sec <= 0) {
        return -1;
    }

    limit.rlim_cur = (rlim_t)spec->time_sec;       // SIGXCPU here -> reported as timeout
    limit.rlim_max = (rlim_t)spec->time_sec + 1;   // SIGKILL only if SIGXCPU is ignored

    if (setrlimit(RLIMIT_CPU, &limit) < 0) {
        return -1;
    }

    if (spec->ram_mb <= 0) {
        return -1;
    }

    uint64_t ram_bytes = (uint64_t)spec->ram_mb * MB_TO_BYTES;

    limit.rlim_cur = (rlim_t)ram_bytes;
    limit.rlim_max = (rlim_t)ram_bytes;

    if ((uint64_t)limit.rlim_cur != ram_bytes) {
        return -1;
    }

    if (setrlimit(RLIMIT_AS, &limit) < 0) {
        return -1;
    }

    limit.rlim_cur = WORKER_NPROC_LIMIT;
    limit.rlim_max = WORKER_NPROC_LIMIT;

    if (setrlimit(RLIMIT_NPROC, &limit) < 0) {
        return -1;
    }

    return 0;
}

static int redirect_output(void) {
    int fd = open(
        "output.log",
        O_WRONLY | O_CREAT | O_TRUNC,
        0644
    );

    if (fd < 0) {
        return -1;
    }

    if (dup2(fd, STDOUT_FILENO) < 0) {
        close(fd);
        return -1;
    }

    if (dup2(fd, STDERR_FILENO) < 0) {
        close(fd);
        return -1;
    }

    close(fd);

    return 0;
}

static void execute_child(
    const char *workdir,
    const job_spec_t *spec,
    const char *binary_source
) {
    char executable[512];

    if (setup_workdir(
            workdir,
            binary_source,
            spec->binary,
            executable,
            sizeof(executable)
        ) < 0) {
        _exit(126);
    }

    char checkpoint_dir[128];

    int n = snprintf(checkpoint_dir, sizeof(checkpoint_dir), "%s/checkpoint", workdir);

    if (n < 0 || (size_t)n >= sizeof(checkpoint_dir))
        _exit(126);

    if (setenv("OSN_CHECKPOINT_DIR", checkpoint_dir, 1) < 0)
        _exit(126);

    if (drop_privileges(executable) < 0) {
        _exit(126);
    }

    if (redirect_output() < 0) {
        _exit(126);
    }

    if (apply_resource_limits(spec) < 0) {
        _exit(126);
    }

    char *const args[] = {
        executable,
        NULL
    };

    execvp(executable, args);

    _exit(127);
}

static int resolve_binary_source(
    const char *source,
    char *resolved,
    size_t resolved_size
) {
    if (source == NULL) {
        return 0;
    }

    if (source[0] == '/') {
        if (snprintf(resolved, resolved_size, "%s", source)
            >= (int)resolved_size) {
            errno = ENAMETOOLONG;
            return -1;
        }

        return 0;
    }

    char cwd[PATH_MAX];

    if (getcwd(cwd, sizeof(cwd)) == NULL) {
        return -1;
    }

    if (snprintf(
        resolved,
        resolved_size,
        "%s/%s",
        cwd,
        source
    ) >= (int)resolved_size) {
        errno = ENAMETOOLONG;
        return -1;
    }

    return 0;
}

static int restore_state(int dirfd, const uint8_t *data, uint32_t len)
{
    if (len > CHECKPOINT_MAX || (len && !data)) {
        errno = EINVAL;
        return -1;
    }

    int fd = openat(dirfd, "state", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return -1;

    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            int saved = n < 0 ? errno : EIO;
            close(fd);
            unlinkat(dirfd, "state", 0);
            errno = saved;
            return -1;
        }
        off += (size_t)n;
    }

    if (geteuid() == 0) {
        struct passwd *pw = getpwnam("nobody");
        if (!pw || fchown(fd, pw->pw_uid, pw->pw_gid) < 0) {
            close(fd);
            unlinkat(dirfd, "state", 0);
            return -1;
        }
    }

    return close(fd);
}

int worker_start_job(
    int32_t job_id, 
    const job_spec_t *spec,
    const char *binary_source, 
    worker_job_process_t *process,
    bool has_restore, 
    const uint8_t *restore_data,
    uint32_t restore_len
) {
    if (spec == NULL || process == NULL ||
        spec->binary[0] == '\0' ||
        spec->time_sec <= 0 ||
        spec->ram_mb <= 0 ||
        job_id <= 0) {
        errno = EINVAL;
        return -1;
    }

    char resolved_source[PATH_MAX];

    if (resolve_binary_source(
            binary_source,
            resolved_source,
            sizeof(resolved_source)
        ) < 0) {
            return -1;
    }

    memset(process, 0, sizeof(*process));

    if (binary_source) {
        const char *name = get_basename(spec->binary);
        if (!*name || !strcmp(name, ".") || !strcmp(name, "..") ||
            !strcmp(name, "checkpoint") || !strcmp(name, "output.log")) {
            errno = EINVAL;
            return -1;
        }
        snprintf(process->copied_name, sizeof(process->copied_name), "%s", name);
    }

    process->output_fd = -1;
    process->checkpoint_fd = -1;
    process->output_offset = 0;

    process->job_id = job_id;

    process->ram_limit_mb = spec->ram_mb;
    process->time_limit_sec = spec->time_sec;

    process->kill_reason = KILL_NONE;

    process->telemetry.job_id = job_id;

    if (snprintf(
        process->workdir,
        sizeof(process->workdir),
        "/tmp/osn_job_%d",
        job_id
    ) >= (int)sizeof(process->workdir)) {
        errno = ENAMETOOLONG;
        return -1;
    }

    if (clock_gettime(CLOCK_MONOTONIC, &process->started_at) < 0) {
        return -1;
    }

    process->deadline = process->started_at;
    process->deadline.tv_sec += spec->time_sec;

    if (mkdir(process->workdir, 0700) < 0) {
        if (errno != EEXIST)
            return -1;

        int n = snprintf(process->workdir, sizeof(process->workdir), "/tmp/osn_job_%d_XXXXXX", job_id);
        if (n < 0 || (size_t)n >= sizeof(process->workdir)) {
            errno = ENAMETOOLONG;
            return -1;
        }

        if (mkdtemp(process->workdir) == NULL)
            return -1;
    }
    process->workdir_created = true;

    if (worker_prepare_checkpoint(process->workdir) < 0) {
        rmdir(process->workdir);
        process->workdir_created = false;
        return -1;
    }

    char checkpoint_dir[sizeof(process->workdir) + sizeof("/checkpoint")];

    snprintf(checkpoint_dir, sizeof(checkpoint_dir), "%s/checkpoint", process->workdir);

    process->checkpoint_fd = open(checkpoint_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);

    if (process->checkpoint_fd < 0) {
        int saved_errno = errno;
        rmdir(checkpoint_dir);
        rmdir(process->workdir);
        process->workdir_created = false;
        errno = saved_errno;
        return -1;
    }

    if (has_restore) {
        struct stat st;
        if (restore_state(process->checkpoint_fd, restore_data, restore_len) < 0 ||
            fstatat(process->checkpoint_fd, "state", &st, AT_SYMLINK_NOFOLLOW) < 0) {
            int saved = errno;
            unlinkat(process->checkpoint_fd, "state", 0);
            close(process->checkpoint_fd);
            process->checkpoint_fd = -1;
            rmdir(checkpoint_dir);
            rmdir(process->workdir);
            process->workdir_created = false;
            errno = saved;
            return -1;
        }
        process->checkpoint_seen = true;
    #ifdef __APPLE__
        process->checkpoint_mtime = st.st_mtimespec;
    #else
        process->checkpoint_mtime = st.st_mtim;
    #endif
    }

    pid_t pid = fork();

    if (pid < 0) {
        int saved_errno = errno;

        close(process->checkpoint_fd);
        process->checkpoint_fd = -1;
        rmdir(checkpoint_dir);

        rmdir(process->workdir);
        process->workdir_created = false;

        errno = saved_errno;
        return -1;
    }

    if (pid == 0) {
        if (setpgid(0, 0) < 0)
            _exit(126);

        execute_child(
            process->workdir,
            spec,
            binary_source != NULL ? resolved_source : NULL
        );
        _exit(127);
    }

    process->pid = pid;

    return 0;
}

int worker_poll_job(worker_job_process_t *process)
{
    if (process == NULL || process->pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (process->finished)
        return 1;

    int status;

    pid_t result = waitpid(process->pid, &status, WNOHANG);

    if (result < 0) {
        if (errno == EINTR)
            return 0;
        return -1;
    }

    if (result == process->pid) {
        
        process->wait_status = status;
        process->finished = true;

        return 1;
    }

    if (process->kill_reason != KILL_NONE)
        return 0;

    struct timespec now;

    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0)
        return -1;

    bool expired = now.tv_sec > process->deadline.tv_sec || (now.tv_sec == process->deadline.tv_sec && now.tv_nsec >= process->deadline.tv_nsec);

    if (expired) {
        if (kill(process->pid, SIGKILL) < 0) {
            if (errno == ESRCH)
                return 0;
            return -1;
        }

        process->timed_out = true;
        process->kill_reason = KILL_TIMEOUT;
    }

    return 0;
}

int worker_cleanup_job(
    worker_job_process_t *process
)
{
    if (process == NULL || !process->finished || !process->workdir_created) {
        errno = EINVAL;
        return -1;
    }

    worker_close_output(process);

    if (process->checkpoint_fd >= 0) {
        int fd = process->checkpoint_fd;
        process->checkpoint_fd = -1;

        int rc = unlinkat(fd, "state", 0);
        int saved_errno = errno;
        close(fd);

        if (rc < 0 && saved_errno != ENOENT) {
            errno = saved_errno;
            return -1;
        }
    }
    char checkpoint_dir[sizeof(process->workdir) + sizeof("/checkpoint")];

    snprintf(checkpoint_dir, sizeof(checkpoint_dir), "%s/checkpoint", process->workdir);

    if (rmdir(checkpoint_dir) < 0 && errno != ENOENT)
        return -1;

    char path[128];

    if (snprintf(path, sizeof(path), "%s/output.log", process->workdir) >= (int)sizeof(path)) {

        errno = ENAMETOOLONG;
        return -1;
    }

    if (unlink(path) < 0 && errno != ENOENT)
        return -1;

    if (process->copied_name[0]) {
        char copied[sizeof(process->workdir) + MAX_PATH_LEN + 1];
        snprintf(copied, sizeof(copied), "%s/%s", process->workdir, process->copied_name);
        if (unlink(copied) < 0 && errno != ENOENT)
            return -1;
    }

    if (rmdir(process->workdir) < 0)
        return -1;

    process->workdir_created = false;

    return 0;
}

int worker_terminate_job(
    worker_job_process_t *process,
    kill_reason_t reason
)
{
    if (process == NULL || process->pid <= 0) {
        errno = EINVAL;
        return -1;
    }

    if (process->finished)
        return 0;

    if (reason != KILL_CANCEL &&
        reason != KILL_PREEMPT) {

        errno = EINVAL;
        return -1;
    }

    if (process->kill_reason != KILL_NONE)
        return 0;

    int status = worker_poll_job(process);

    if (status < 0)
        return -1;

    if (status == 1)
        return 0;

    if (process->kill_reason != KILL_NONE)
        return 0;

    if (kill(process->pid, SIGKILL) < 0) {

        if (errno == ESRCH)
            return 0;

        return -1;
    }

    process->kill_reason = reason;

    return 0;
}