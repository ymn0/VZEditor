/*
 * sys_win32.c - the small Windows-only odds and ends: file access
 * checks, sleeping, the beep and the shell name.
 *
 * The case-insensitive compares are pure C and live in strutil.c; only
 * what actually needs the OS is here.
 */
#include "platform.h"

#include <windows.h>
#include <stdlib.h>
#include <io.h>

#ifndef F_OK
#define F_OK 0
#endif
#ifndef W_OK
#define W_OK 2
#endif

int vz_file_exists(const char *path) { return _access(path, F_OK) == 0; }
int vz_file_writable(const char *path) { return _access(path, W_OK) == 0; }

void vz_sleep_ms(int ms)
{
    if (ms > 0) Sleep((DWORD)ms);
}

void vz_beep(int ms)
{
    Beep(880, (DWORD)(ms > 0 ? ms : 100));
}

const char *vz_shell(void)
{
    const char *sh = getenv("COMSPEC");
    return (sh && *sh) ? sh : "cmd.exe";
}
