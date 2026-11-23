/*
 * Minimal POSIX shims for the PS5 title.
 *
 * libc++'s stream support references isatty() and the OpenGL runtime
 * references mkstemp().  The SDK resolves both through
 * libScePosixForWebKit.prx, an interface module that only exists for the
 * console's browser: it is not in /system/common/lib, so a title that
 * imports it cannot be loaded (CE-100008-9).  Defining the two symbols in
 * the executable keeps the import table within the modules a game may use.
 */
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int isatty(int fd)
{
    (void)fd;
    return 0;
}

int mkstemp(char *template_name)
{
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    const size_t length = strlen(template_name);
    if (length < 6 || strcmp(template_name + length - 6, "XXXXXX") != 0)
        return -1;

    uint32_t seed = (uint32_t)time(NULL) ^ (uint32_t)(uintptr_t)template_name;
    for (int attempt = 0; attempt < 128; ++attempt)
    {
        for (int i = 0; i < 6; ++i)
        {
            seed = seed * 1103515245u + 12345u;
            template_name[length - 6 + i] = alphabet[(seed >> 16) % (sizeof alphabet - 1)];
        }
        const int fd = open(template_name, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd >= 0)
            return fd;
    }
    return -1;
}
