// SPDX-License-Identifier: MIT
/*
 * mount(8)'s helper for file systems of type "diptyx": the Diptyx e-reader's card, served
 * as 9P2000.L on the firmware's second USB serial port. Linux's 9P client reads and writes
 * the port through a descriptor it is handed (trans=fd), so this opens the port, puts it in
 * raw mode, marks it exclusive, and runs mount(8) with it; the kernel keeps the port open
 * until the card is unmounted. diptyx-automount runs it when the Diptyx is plugged in;
 * an fstab line such as
 *   /dev/diptyx-files  /media/diptyx  diptyx  noauto,nofail  0 0
 * also makes "mount /media/diptyx" work. mount(8) calls it as
 *   mount.diptyx PORT DIR [-fnsvw] [-N NAMESPACE] [-o OPTIONS] [-t TYPE]
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

// The largest 9P message the firmware takes (its ninep.cpp offers this in Rversion)
#define MSIZE 16384

static const char *program;

static _Noreturn void fail(const char *what, const char *why)
{
    fprintf(stderr, "%s: %s: %s\n", program, what, why);
    exit(EXIT_FAILURE);
}

// Options meant for mount(8) and systemd rather than for 9P
static bool for_9p(const char *option)
{
    static const char *const dropped[] = {
        "defaults", "auto", "noauto", "nofail", "user", "users", "owner", "_netdev",
    };
    if (!*option || !strncmp(option, "x-", 2) || !strncmp(option, "comment=", 8))
        return false;
    for (size_t i = 0; i < sizeof dropped / sizeof dropped[0]; i++)
        if (!strcmp(option, dropped[i]))
            return false;
    return true;
}

int main(int argc, char **argv)
{
    program = argv[0];
    if (argc < 3) {
        fprintf(stderr, "usage: %s PORT DIR [-fnsvw] [-o OPTIONS]\n", program);
        return EXIT_FAILURE;
    }
    const char *port = argv[1], *dir = argv[2];
    char *given = NULL;
    bool fake = false, no_mtab = false, verbose = false, read_write = false;
    optind = 3;
    for (int c; (c = getopt(argc, argv, "fnsvwN:o:t:")) != -1;) {
        switch (c) {
        case 'f': fake = true; break;
        case 'n': no_mtab = true; break;
        case 'v': verbose = true; break;
        case 'w': read_write = true; break;
        case 'o': given = optarg; break;
        case 's': case 'N': case 't': break;
        default: return EXIT_FAILURE;
        }
    }

    // O_NOCTTY: run without a controlling terminal (as under systemd), opening a tty would
    // make it this session's, and the kernel would hang it up when this process exits,
    // leaving the mount dead. Not O_CLOEXEC: mount(8) and the kernel need it.
    int fd = open(port, O_RDWR | O_NOCTTY);
    if (fd < 0)
        fail(port, strerror(errno));
    // A port already marked exclusive is already mounted: root may open it regardless, and
    // two 9P clients on one port take each other's replies.
    int held = 0;
    if (ioctl(fd, TIOCGEXCL, &held) == 0 && held)
        fail(port, "the Diptyx's card is already mounted");
    struct termios mode;
    if (tcgetattr(fd, &mode) < 0)
        fail(port, strerror(errno));
    cfmakeraw(&mode);
    mode.c_cflag |= CREAD | CLOCAL;
    mode.c_cc[VMIN] = 1;
    mode.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &mode) < 0)
        fail(port, strerror(errno));
    // Any later open of the port fails (EBUSY), so no other program can take the kernel's
    // replies; diptyx cp, ls, and rm use the mount instead.
    if (ioctl(fd, TIOCEXCL) < 0)
        fail(port, strerror(errno));

    char *options;
    if (asprintf(&options, "trans=fd,rfdno=%d,wfdno=%d,version=9p2000.L,msize=%d%s",
                 fd, fd, MSIZE, read_write ? ",rw" : "") < 0)
        fail(port, strerror(errno));
    // Each user attaches as themselves (access=user) unless an access mode is given, such as
    // diptyx-automount's access=UID for the user at the seat.
    bool access = false;
    for (char *rest = given, *option; rest && (option = strsep(&rest, ","));) {
        if (!strncmp(option, "access=", 7))
            access = true;
        if (for_9p(option)) {
            char *longer;
            if (asprintf(&longer, "%s,%s", options, option) < 0)
                fail(port, strerror(errno));
            free(options);
            options = longer;
        }
    }
    if (!access) {
        char *longer;
        if (asprintf(&longer, "%s,access=user", options) < 0)
            fail(port, strerror(errno));
        free(options);
        options = longer;
    }
    if (fake)
        return EXIT_SUCCESS;

    const char *args[12];
    int n = 0;
    args[n++] = "mount";
    args[n++] = "-i";  // not this helper again
    if (no_mtab)
        args[n++] = "-n";
    if (verbose)
        args[n++] = "-v";
    args[n++] = "-t";
    args[n++] = "9p";
    args[n++] = "-o";
    args[n++] = options;
    args[n++] = "diptyx";
    args[n++] = dir;
    args[n] = NULL;
    execvp(args[0], (char *const *)args);
    fail("mount", strerror(errno));
}
