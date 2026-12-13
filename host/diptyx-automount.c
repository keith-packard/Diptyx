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
 * Mount the Diptyx's card for the user at its seat, as desktops mount USB sticks:
 * diptyx-mount.service runs this when the firmware's 9P port appears.
 *
 *   diptyx-automount start PORT   mount the card for the active user of PORT's seat
 *   diptyx-automount stop         unmount it
 *
 * The seat is the port's udev ID_SEAT (seat0 unless a rule assigns another), and its user
 * the one logind says is active there. The card is mounted on /media/USER/diptyx, beside
 * udisks' mounts, or on DIPTYX_MOUNT when that is set (diptyx-mount.service reads
 * /etc/default/diptyx), attached as that user alone (mount.diptyx's uid=): the files are
 * theirs, and other users are refused. With nobody logged in at the seat, nothing is
 * mounted. DIPTYX_OWNER=USER[:GROUP] (names or numbers) gives the card to that user instead,
 * whoever is at the seat or none, for a machine whose card serves one account, such as a
 * container's user: the folder is then DIPTYX_MOUNT, or /media/USER/diptyx for a USER the
 * system knows by name. DIPTYX_UMASK (octal, as vfat's umask=) gives the files modes, so
 * others may be let in, such as 002 for the owner's group to write the card too.
 * The folder used is kept in /run/diptyx/mount for "stop".
 */

#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <systemd/sd-device.h>
#include <systemd/sd-login.h>
#include <unistd.h>

#define STATE_DIR "/run/diptyx"
#define STATE STATE_DIR "/mount"

static const char *program;

static _Noreturn void fail(const char *what, const char *why)
{
    fprintf(stderr, "%s: %s: %s\n", program, what, why);
    exit(EXIT_FAILURE);
}

// Make a folder unless it exists, as root's, readable by all: the mount on it is the user's.
static void make_folder(const char *path)
{
    if (mkdir(path, 0755) < 0 && errno != EEXIST)
        fail(path, strerror(errno));
}

// Whether the topmost mount on a folder is a Diptyx's card (9P from "diptyx")
static bool card_on_top(const char *folder)
{
    FILE *table = fopen("/proc/self/mountinfo", "r");
    if (!table)
        fail("/proc/self/mountinfo", strerror(errno));
    char *line = NULL;
    size_t size = 0;
    bool card = false;
    // Lines run oldest first, so the last for the folder is the one on top:
    // ID PARENT MAJOR:MINOR ROOT MOUNTPOINT OPTIONS... - TYPE SOURCE SUPEROPTIONS
    while (getline(&line, &size, table) > 0) {
        char *fields[5], *rest = line;
        int n = 0;
        while (n < 5 && (fields[n] = strsep(&rest, " ")))
            n++;
        if (n < 5 || !rest)
            continue;
        // The mount point escapes space, tab, newline, and backslash as \ooo.
        char *out = fields[4];
        for (char *in = fields[4]; *in; out++) {
            if (in[0] == '\\' && in[1] >= '0' && in[1] <= '3' && in[2] >= '0' && in[2] <= '7' &&
                in[3] >= '0' && in[3] <= '7') {
                *out = (char)((in[1] - '0') << 6 | (in[2] - '0') << 3 | (in[3] - '0'));
                in += 4;
            } else
                *out = *in++;
        }
        *out = '\0';
        if (strcmp(fields[4], folder))
            continue;
        char *dash = strstr(rest, " - ");
        card = dash && !strncmp(dash, " - 9p diptyx ", 13);
    }
    free(line);
    fclose(table);
    return card;
}

// The seat the port is attached to
static char *seat_of(const char *port)
{
    sd_device *device = NULL;
    const char *seat = NULL;
    char *result;
    if (sd_device_new_from_devname(&device, port) >= 0)
        sd_device_get_property_value(device, "ID_SEAT", &seat);
    result = strdup(seat && *seat ? seat : "seat0");
    sd_device_unref(device);
    if (!result)
        fail(port, strerror(ENOMEM));
    return result;
}

// Make the folder the card mounts on, clear a dead card from it, and note it for "stop"
static void prepare(const char *folder)
{
    make_folder(folder);
    // A card still mounted there is dead: the port is held while a mount lives, so a port
    // appearing means the last one is gone. Unmounting it keeps the new mount from stacking
    // on it, as happens when the old one was left by an earlier version of this program.
    char *real = realpath(folder, NULL);
    if (!real)
        fail(folder, strerror(errno));
    while (card_on_top(real))
        if (umount2(real, MNT_DETACH) < 0)
            fail(real, strerror(errno));
    free(real);

    make_folder(STATE_DIR);
    FILE *state = fopen(STATE, "w");
    if (!state || fprintf(state, "%s\n", folder) < 0 || fclose(state) != 0)
        fail(STATE, strerror(errno));
}

// mount.diptyx's options: the owner's, and DIPTYX_UMASK's modes when it is set (octal, as
// vfat's umask=), such as 002 to let the owner's group write the card too
static char *mount_options(const char *owner)
{
    const char *mask = getenv("DIPTYX_UMASK");
    char *options;
    if ((mask && *mask ? asprintf(&options, "%s,umask=%s", owner, mask) : asprintf(&options, "%s", owner)) < 0)
        fail(owner, strerror(ENOMEM));
    return options;
}

// Mount the card for the user DIPTYX_OWNER names: "USER" or "USER:GROUP"
static int start_for_owner(const char *port, const char *owner)
{
    char *user = strdup(owner);
    if (!user)
        fail(owner, strerror(ENOMEM));
    char *group = strchr(user, ':');
    if (group)
        *group++ = '\0';
    if (!*user || (group && !*group))
        fail("DIPTYX_OWNER", "give a user, or a user and a group, as USER[:GROUP]");

    char *folder;
    const char *chosen = getenv("DIPTYX_MOUNT");
    if (chosen && *chosen) {
        folder = strdup(chosen);
        if (!folder)
            fail(chosen, strerror(ENOMEM));
    } else {
        struct passwd *known = getpwnam(user);
        if (!known)
            fail("DIPTYX_OWNER", "names no user the system knows; set DIPTYX_MOUNT as well");
        char *media;
        if (asprintf(&media, "/media/%s", known->pw_name) < 0 ||
            asprintf(&folder, "%s/diptyx", media) < 0)
            fail(user, strerror(ENOMEM));
        make_folder("/media");
        make_folder(media);
    }
    prepare(folder);

    char *owner_options;
    if ((group ? asprintf(&owner_options, "uid=%s,gid=%s", user, group)
               : asprintf(&owner_options, "uid=%s", user)) < 0)
        fail(port, strerror(ENOMEM));
    char *options = mount_options(owner_options);
    fprintf(stderr, "%s: mounting the card on %s for %s\n", program, folder, owner);
    execl(MOUNT_HELPER, "mount.diptyx", port, folder, "-o", options, (char *)NULL);
    fail(MOUNT_HELPER, strerror(errno));
}

static int start(const char *port)
{
    const char *owner = getenv("DIPTYX_OWNER");
    if (owner && *owner)
        return start_for_owner(port, owner);

    char *seat = seat_of(port);
    uid_t uid;
    int r = sd_seat_get_active(seat, NULL, &uid);
    if (r < 0) {
        // Not an error: the card mounts when it is plugged in again after a login.
        fprintf(stderr, "%s: nobody is logged in at %s; not mounting the card\n", program, seat);
        return EXIT_SUCCESS;
    }
    struct passwd *user = getpwuid(uid);
    if (!user)
        fail(seat, "the active user has no name");

    char *folder;
    const char *chosen = getenv("DIPTYX_MOUNT");
    if (chosen && *chosen) {
        folder = strdup(chosen);
        if (!folder)
            fail(chosen, strerror(ENOMEM));
    } else {
        char *media;
        if (asprintf(&media, "/media/%s", user->pw_name) < 0 ||
            asprintf(&folder, "%s/diptyx", media) < 0)
            fail(user->pw_name, strerror(ENOMEM));
        make_folder("/media");
        make_folder(media);
    }
    prepare(folder);

    // mount.diptyx attaches them alone, with their primary group, unless DIPTYX_UMASK lets
    // others in
    char *owner_options;
    if (asprintf(&owner_options, "uid=%u", (unsigned)uid) < 0)
        fail(port, strerror(ENOMEM));
    char *options = mount_options(owner_options);
    fprintf(stderr, "%s: mounting the card on %s for %s\n", program, folder, user->pw_name);
    execl(MOUNT_HELPER, "mount.diptyx", port, folder, "-o", options, (char *)NULL);
    fail(MOUNT_HELPER, strerror(errno));
}

static int stop(void)
{
    FILE *state = fopen(STATE, "r");
    if (!state)
        return EXIT_SUCCESS;  // nothing was mounted
    char *folder = NULL;
    size_t size = 0;
    ssize_t length = getline(&folder, &size, state);
    fclose(state);
    unlink(STATE);
    if (length <= 1)
        return EXIT_SUCCESS;
    folder[length - 1] = '\0';
    // Lazily: the port is usually gone already, and a program may still have a file open.
    execlp("umount", "umount", "-l", folder, (char *)NULL);
    fail("umount", strerror(errno));
}

int main(int argc, char **argv)
{
    program = argv[0];
    if (argc == 3 && !strcmp(argv[1], "start"))
        return start(argv[2]);
    if (argc == 2 && !strcmp(argv[1], "stop"))
        return stop();
    fprintf(stderr, "usage: %s start PORT | stop\n", program);
    return EXIT_FAILURE;
}
