/* Child processes on macOS and Linux, with posix_spawnp. */
#include "proc.h"

#include <spawn.h>
#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static void show(char *const argv[])
{
    fputs("  $", stderr);
    for (int i = 0; argv[i]; i++)
        fprintf(stderr, " %s", argv[i]);
    fputc('\n', stderr);
}

static int wait_code(pid_t pid)
{
    int st;
    if (waitpid(pid, &st, 0) < 0)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static pid_t spawn(char *const argv[], int in_fd, int out_fd, int close_fd, int out_to)
{
    posix_spawn_file_actions_t fa;
    pid_t pid;
    int rc;
    posix_spawn_file_actions_init(&fa);
    if (in_fd >= 0)
        posix_spawn_file_actions_adddup2(&fa, in_fd, 0);
    if (out_fd >= 0)
        posix_spawn_file_actions_adddup2(&fa, out_fd, out_to);
    if (in_fd >= 0)
        posix_spawn_file_actions_addclose(&fa, in_fd);
    if (out_fd >= 0)
        posix_spawn_file_actions_addclose(&fa, out_fd);
    if (close_fd >= 0)
        posix_spawn_file_actions_addclose(&fa, close_fd);
    rc = posix_spawnp(&pid, argv[0], &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        fprintf(stderr, "cannot run %s\n", argv[0]);
        return -1;
    }
    return pid;
}

int proc_run(char *const argv[])
{
    pid_t pid;
    show(argv);
    if ((pid = spawn(argv, -1, -1, -1, 1)) < 0)
        return -1;
    return wait_code(pid);
}

int proc_pipe(char *const a[], char *const b[])
{
    int fd[2], ra, rb;
    pid_t pa, pb;
    show(a);
    fputs("  |", stderr);
    show(b);
    if (pipe(fd) < 0)
        return -1;
    pa = spawn(a, -1, fd[1], fd[0], 1);
    pb = pa < 0 ? -1 : spawn(b, fd[0], -1, fd[1], 1);
    close(fd[0]);
    close(fd[1]);
    ra = pa < 0 ? -1 : wait_code(pa);
    rb = pb < 0 ? -1 : wait_code(pb);
    return ra == 0 && rb == 0 ? 0 : -1;
}

int proc_capture(char *const argv[], int which, char *buf, int size)
{
    int fd[2], n = 0, r;
    char drain[4096];
    pid_t pid;
    if (pipe(fd) < 0)
        return -1;
    pid = spawn(argv, -1, fd[1], fd[0], which);
    close(fd[1]);
    while (pid >= 0 && n < size - 1 && (r = (int)read(fd[0], buf + n, (size_t)(size - 1 - n))) > 0)
        n += r;
    buf[n] = 0;
    while (pid >= 0 && read(fd[0], drain, sizeof(drain)) > 0)    /* so the child never blocks */
        ;
    close(fd[0]);
    return pid < 0 ? -1 : wait_code(pid);
}
