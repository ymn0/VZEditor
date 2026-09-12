/*
 * sys_posix.c - the small POSIX-only odds and ends: file access checks,
 * sleeping, the bell and the shell name.
 */
#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

int vz_file_exists(const char *path) { return access(path, F_OK) == 0; }
int vz_file_writable(const char *path) { return access(path, W_OK) == 0; }

void vz_sleep_ms(int ms)
{
    if (ms <= 0) return;
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

void vz_beep(int ms)
{
    /* A terminal has one bell and no way to ask for a length or a
     * pitch, so the duration is ignored. */
    (void)ms;
    fputc('\a', stderr);
    fflush(stderr);
}

const char *vz_shell(void)
{
    const char *sh = getenv("SHELL");
    return (sh && *sh) ? sh : "/bin/sh";
}
