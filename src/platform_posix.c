#include "voxelterm.h"

#ifndef _WIN32

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <fcntl.h>

int posix_spawn_ex(char *const argv[], const char *work_dir,
                   const char *log_path, int wait_exit, int priority,
                   unsigned long *out_pid, int *exit_code) {
    if (!argv || !argv[0]) return -1;

    int nice_val = 0;
    switch (priority) {
        case 0: nice_val = 19; break;
        case 1: nice_val = 10; break;
        case 2: nice_val = 0; break;
        case 3: nice_val = -5; break;
        case 4: nice_val = -10; break;
    }

    if (wait_exit) {
        pid_t pid = fork();
        if (pid < 0) return -1;
        if (pid == 0) {
            if (work_dir && *work_dir) chdir(work_dir);
            if (log_path && *log_path) {
                int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (fd >= 0) {
                    dup2(fd, STDOUT_FILENO);
                    dup2(fd, STDERR_FILENO);
                    close(fd);
                }
            }
            if (priority != 2) setpriority(PRIO_PROCESS, 0, nice_val);
            execvp(argv[0], argv);
            fprintf(stderr, "exec failed: %s\n", argv[0]);
            fflush(stderr);
            _exit(127);
        }
        if (out_pid) *out_pid = (unsigned long)pid;
        int status = 0;
        if (waitpid(pid, &status, 0) < 0) return -1;
        if (exit_code) *exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        return 0;
    } else {
        pid_t pid = fork();
        if (pid < 0) return -1;
        if (pid == 0) {
            setsid();
            pid_t pid2 = fork();
            if (pid2 < 0) _exit(127);
            if (pid2 > 0) _exit(0);
            if (work_dir && *work_dir) chdir(work_dir);
            int in_fd = open("/dev/null", O_RDONLY);
            if (in_fd >= 0) {
                dup2(in_fd, STDIN_FILENO);
                close(in_fd);
            }
            if (log_path && *log_path) {
                int fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                if (fd >= 0) {
                    dup2(fd, STDOUT_FILENO);
                    dup2(fd, STDERR_FILENO);
                    close(fd);
                }
            }
            if (priority != 2) setpriority(PRIO_PROCESS, 0, nice_val);
            execvp(argv[0], argv);
            fprintf(stderr, "exec failed: %s\n", argv[0]);
            fflush(stderr);
            _exit(127);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        if (out_pid) *out_pid = (unsigned long)pid;
        if (exit_code) *exit_code = 0;
        return 0;
    }
}

#endif