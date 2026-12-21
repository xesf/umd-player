#ifndef DVD2UMD_PROC_H
#define DVD2UMD_PROC_H

/* Runs the external programs (FFmpeg, x264, atracdenc) as child processes. They are never
   linked, so their licences do not reach this program (see docs/licensing.md). */

/* Runs argv (NULL-terminated; argv[0] is looked up in PATH) and waits. Returns its exit code,
   or -1 if it could not start or was killed. */
int proc_run(char *const argv[]);

/* Runs a | b: a's standard output goes to b's standard input. Returns 0 only if both exit
   with 0. */
int proc_pipe(char *const a[], char *const b[]);

/* Runs argv and reads its standard output (fd 1) or standard error (fd 2) into buf
   (zero-terminated, cut at size - 1). Returns the exit code, or -1. */
int proc_capture(char *const argv[], int fd, char *buf, int size);

#endif
