/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */

/*
 * mount(8)'s helper for file systems of type "duodecimo": the Diptyx e-reader's card, served
 * as 9P2000.L on the firmware's second USB serial port. Linux's 9P client reads and writes
 * the port through a descriptor it is handed (trans=fd), so this opens the port, puts it in
 * raw mode, marks it exclusive, and runs mount(8) with it; the kernel keeps the port open
 * until the card is unmounted. duodecimo-automount runs it when the Diptyx is plugged in;
 * an fstab line such as
 *   /dev/duodecimo-files  /media/diptyx  duodecimo  noauto,nofail,uid=keithp  0 0
 * also makes "mount /media/diptyx" work. mount(8) calls it as
 *   mount.duodecimo PORT DIR [-fnsvw] [-N NAMESPACE] [-o OPTIONS] [-t TYPE]
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

// The largest 9P message the firmware takes (its ninep.cpp offers this in Rversion), and the
// X3's, which has no PSRAM
#define MSIZE 16384
#define CONSOLE_MSIZE 8192

static const char *program;

static _Noreturn void fail(const char *what, const char *why)
{
    fprintf(stderr, "%s: %s: %s\n", program, what, why);
    exit(EXIT_FAILURE);
}

// The X3's console lends its port to 9P when asked ("9p"), once its main loop has closed the
// book's view, which a chapter compiling can delay: wait for its answer, skipping the log's
// lines before it. The session it then serves ends when the mount lets its last file go
// (the kernel clunks every fid as it unmounts) and 30 s pass.
static void begin_console_session(int fd, const char *port)
{
    static const char ask[] = "\n9p\n";
    if (write(fd, ask, sizeof ask - 1) != (ssize_t)(sizeof ask - 1))
        fail(port, strerror(errno));
    char line[160];
    size_t at = 0;
    time_t until = time(NULL) + 120;
    while (time(NULL) < until) {
        struct pollfd p = {fd, POLLIN, 0};
        if (poll(&p, 1, 1000) <= 0)
            continue;
        char c;
        if (read(fd, &c, 1) != 1)
            fail(port, strerror(errno));
        if (c != '\n') {
            if (at < sizeof line - 1)
                line[at++] = c;
            continue;
        }
        line[at] = 0;
        at = 0;
        if (!strncmp(line, "9p: serving", 11))
            return;
    }
    fail(port, "the X3 did not answer its console's 9p command");
}

// A number, or NULL when the text is not one
static bool number(const char *text, unsigned long *value)
{
    char *end;
    errno = 0;
    *value = strtoul(text, &end, 10);
    return *text >= '0' && *text <= '9' && !*end && !errno && *value < (unsigned long)(uid_t)-1;
}

// uid= as a name or a number, with the user's primary group when the system knows them
static uid_t user_of(const char *text, gid_t *primary, bool *known)
{
    unsigned long value;
    struct passwd *user = number(text, &value) ? getpwuid(value) : getpwnam(text);
    if (!user && !number(text, &value))
        fail(text, "no such user");
    *known = user != NULL;
    if (user)
        *primary = user->pw_gid;
    return user ? user->pw_uid : (uid_t)value;
}

// gid= as a name or a number
static gid_t group_of(const char *text)
{
    unsigned long value;
    if (number(text, &value))
        return value;
    struct group *group = getgrnam(text);
    if (!group)
        fail(text, "no such group");
    return group->gr_gid;
}

// umask=, dmask=, and fmask= as octal permission bits
static unsigned mask_of(const char *option, const char *text)
{
    char *end;
    errno = 0;
    unsigned long value = strtoul(text, &end, 8);
    if (!*text || *end || errno || value > 0777)
        fail(option, "give the bits to take away in octal, such as 002");
    return value;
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

// The local time zone as a POSIX TZ rule: the footer a TZif file (version 2 and later) ends
// with, between its last two newlines, else $TZ when it is a rule rather than a file's name.
static bool zone_rule(char *rule, size_t size)
{
    FILE *zone = fopen("/etc/localtime", "rb");
    if (zone) {
        char tail[128];
        bool read = fseek(zone, -(long)sizeof tail, SEEK_END) == 0 || fseek(zone, 0, SEEK_SET) == 0;
        size_t n = read ? fread(tail, 1, sizeof tail, zone) : 0;
        fclose(zone);
        if (n >= 2 && tail[n - 1] == '\n') {
            size_t start = n - 1;
            while (start > 0 && tail[start - 1] != '\n')
                start--;
            size_t length = n - 1 - start;
            if (start > 0 && length > 0 && length < size) {
                memcpy(rule, tail + start, length);
                rule[length] = 0;
                return true;
            }
        }
    }
    const char *tz = getenv("TZ");
    if (tz && *tz && *tz != ':' && *tz != '/' && strlen(tz) < size) {
        strcpy(rule, tz);
        return true;
    }
    return false;
}

// Percent-encode a value for the aname, whose pairs are separated by ";" and which goes
// inside comma-separated mount options: everything but letters, digits, and - . _ ~ + : /.
static void encode(char *out, size_t size, const char *value)
{
    size_t at = 0;
    for (const unsigned char *c = (const unsigned char *)value; *c && at + 4 < size; c++) {
        if ((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || strchr("-._~+:/", *c))
            out[at++] = *c;
        else
            at += snprintf(out + at, size - at, "%%%02X", *c);
    }
    out[at] = 0;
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

    // The card's files are shown owned by one user, as vfat's are: uid= and gid= (names or
    // numbers; gid= defaults to the user's primary group), else the user mounting it when
    // that is not root (an fstab "user" mount). 9P2000.L takes owners from the server, not
    // from mount options, so the user is attached alone (access=UID) and named to the
    // firmware in uname as "UID:GID". Otherwise, as for root, each user attaches as
    // themselves (access=user), unless an access mode is given.
    //
    // umask=, dmask=, and fmask= (octal, as vfat's: umask= sets both, dmask= and fmask=
    // folders' and files' alone) give the files modes besides, so others may be let in, such
    // as a group that shares the card: the firmware is told the owner, group, and modes in
    // the aname, which every attach of the mount carries, and shows every file so to every
    // user, and the kernel checks each user's access by them (access=client, each user
    // attaching as themselves). Without them the user is attached alone, as above.
    const char *uid_text = NULL, *gid_text = NULL, *umask_text = NULL, *dmask_text = NULL, *fmask_text = NULL;
    bool access = false, aname_given = false;
    // private=ro or private=rw: the firmware's own data (book_data) shown, read-only or not,
    // for a developer to read what it keeps; hidden otherwise.
    const char *private_text = NULL;
    // console: the port is an Xteink X3's only one, its console, which serves 9P once asked.
    bool console = false;
    size_t count = 0;
    char **kept = calloc(argc + strlen(given ? given : "") + 3, sizeof *kept);
    if (!kept)
        fail(port, strerror(ENOMEM));
    for (char *rest = given, *option; rest && (option = strsep(&rest, ","));) {
        if (!strncmp(option, "uid=", 4))
            uid_text = option + 4;
        else if (!strncmp(option, "gid=", 4))
            gid_text = option + 4;
        else if (!strncmp(option, "umask=", 6))
            umask_text = option + 6;
        else if (!strncmp(option, "dmask=", 6))
            dmask_text = option + 6;
        else if (!strncmp(option, "fmask=", 6))
            fmask_text = option + 6;
        else if (!strcmp(option, "console"))
            console = true;
        else if (!strncmp(option, "private=", 8))
            private_text = option + 8;
        else {
            aname_given |= !strncmp(option, "aname=", 6);
            if (!strncmp(option, "access=", 7) || !strncmp(option, "uname=", 6))
                access = true;
            if (for_9p(option))
                kept[count++] = option;
        }
    }
    bool masked = umask_text || dmask_text || fmask_text;
    if ((uid_text || gid_text || masked) && access)
        fail("-o", "uid=, gid=, and the masks set access= and uname= themselves");
    if (masked && aname_given)
        fail("-o", "the masks are sent in the aname, so they cannot be given with aname=");
    if (private_text && strcmp(private_text, "ro") && strcmp(private_text, "rw"))
        fail("-o", "private= takes ro or rw");
    if (private_text && aname_given)
        fail("-o", "private= is sent in the aname, so it cannot be given with aname=");
    unsigned umask_bits = umask_text ? mask_of("umask=", umask_text) : 022;
    unsigned dmode = 0777 & ~(dmask_text ? mask_of("dmask=", dmask_text) : umask_bits);
    unsigned fmode = 0666 & ~(fmask_text ? mask_of("fmask=", fmask_text) : umask_bits);
    char presented[96] = "";
    if (!access && !uid_text && getuid() != 0) {
        static char caller[24];
        snprintf(caller, sizeof caller, "%u", (unsigned)getuid());
        uid_text = caller;
    }
    if (masked && !uid_text) {
        static char caller[24];
        snprintf(caller, sizeof caller, "%u", (unsigned)getuid());
        uid_text = caller;
    }
    if (uid_text || gid_text) {
        gid_t gid = 0;
        bool has_group = false;
        uid_t uid = uid_text ? user_of(uid_text, &gid, &has_group) : getuid();
        if (gid_text)
            gid = group_of(gid_text), has_group = true;
        char *owner, access_mode[16];
        snprintf(access_mode, sizeof access_mode, masked ? "client" : "%u", (unsigned)uid);
        if ((has_group ? asprintf(&owner, "access=%s,uname=%u:%u", access_mode, (unsigned)uid, (unsigned)gid)
                       : asprintf(&owner, "access=%s,uname=%u", access_mode, (unsigned)uid)) < 0)
            fail(port, strerror(ENOMEM));
        kept[count++] = owner;
        if (masked) {
            int n = snprintf(presented, sizeof presented, ";uid=%u;dmode=%o;fmode=%o", (unsigned)uid, dmode, fmode);
            if (has_group)
                snprintf(presented + n, sizeof presented - n, ";gid=%u", (unsigned)gid);
        }
    } else if (!access)
        kept[count++] = "access=user";

    // The device takes the computer's time and time zone from the attach's aname, a list of
    // key=value pairs separated by ";" (values percent-encoded), as no clock comes with a
    // mount otherwise: its own runs only since NTP last set it. Unless an aname is given.
    bool named = false;
    for (size_t i = 0; i < count; i++)
        named |= !strncmp(kept[i], "aname=", 6);
    if (!named) {
        char rule[96] = "", encoded[300], *aname;
        bool zoned = zone_rule(rule, sizeof rule);
        encode(encoded, sizeof encoded, rule);
        if (asprintf(&aname, "aname=time=%lld%s%s%s%s%s", (long long)time(NULL), zoned ? ";tz=" : "", zoned ? encoded : "",
                     presented, private_text ? ";private=" : "", private_text ? private_text : "") < 0)
            fail(port, strerror(ENOMEM));
        kept[count++] = aname;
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
    // A reply the device was sending when the last session's port closed is still queued in
    // it, and comes as soon as the port is open again: drop it, or the kernel takes it for
    // the answer to its first request.
    struct timespec settle = {0, 100 * 1000 * 1000};
    nanosleep(&settle, NULL);
    tcflush(fd, TCIFLUSH);
    if (console)
        begin_console_session(fd, port);
    // Any later open of the port fails (EBUSY), so no other program can take the kernel's
    // replies; duodecimo cp, ls, and rm use the mount instead.
    if (ioctl(fd, TIOCEXCL) < 0)
        fail(port, strerror(errno));

    char *options;
    // The files' types and modes are the device's word, and anything with a Diptyx's USB
    // IDs is mounted when it is plugged in, so no file on the card may be set-user-ID, a
    // device node, or run: the card holds books and fonts, nothing to execute.
    if (asprintf(&options, "trans=fd,rfdno=%d,wfdno=%d,version=9p2000.L,msize=%d,nosuid,nodev,noexec%s",
                 fd, fd, console ? CONSOLE_MSIZE : MSIZE, read_write ? ",rw" : "") < 0)
        fail(port, strerror(errno));
    for (char **option = kept; *option; option++) {
        char *longer;
        if (asprintf(&longer, "%s,%s", options, *option) < 0)
            fail(port, strerror(errno));
        free(options);
        options = longer;
    }
    if (verbose)
        fprintf(stderr, "%s: mount -t 9p -o %s duodecimo %s\n", program, options, dir);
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
    args[n++] = "duodecimo";
    args[n++] = dir;
    args[n] = NULL;
    execvp(args[0], (char *const *)args);
    fail("mount", strerror(errno));
}
