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
 * duodecimo-mount.service runs this when the firmware's 9P port appears.
 *
 *   duodecimo-automount start PORT   mount the card for the active user of PORT's seat
 *   duodecimo-automount stop         unmount it
 *
 * The seat is the port's udev ID_SEAT (seat0 unless a rule assigns another), and its user
 * the one logind says is active there. The card is mounted on /media/USER/Diptyx, beside
 * udisks' mounts (named as a desktop shows it, as a USB stick's folder is its label), or on
 * DUODECIMO_MOUNT when that is set (duodecimo-mount.service reads /etc/default/duodecimo),
 * attached as that user alone (mount.duodecimo's uid=): the files are theirs, and other
 * users are refused. With nobody logged in at the seat, nothing is mounted.
 * DUODECIMO_OWNER=USER[:GROUP] (names or numbers) gives the card to that user instead,
 * whoever is at the seat or none, for a machine whose card serves one account, such as a
 * container's user: the folder is then DUODECIMO_MOUNT, or /media/USER/Diptyx for a USER the
 * system knows by name. DUODECIMO_UMASK (octal, as vfat's umask=) gives the files modes, so
 * others may be let in, such as 002 for the owner's group to write the card too.
 * DUODECIMO_BIND names more folders, separated by colons, where the same mount is shown too
 * (bound to it, and hidden from the desktop, which lists the card once): the desktop shows
 * mounts under /media, so the card is mounted there, and a container that sees only its own
 * folders is given one of them. Each setting's old name, DIPTYX_ in place of DUODECIMO_, is
 * read when the new one is unset, as the service still reads /etc/default/diptyx.
 * The folders used are kept in /run/duodecimo/mount for "stop".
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
#include <sys/wait.h>
#include <systemd/sd-device.h>
#include <systemd/sd-login.h>
#include <unistd.h>

#define STATE_DIR "/run/duodecimo"
#define STATE STATE_DIR "/mount"
// Where the tool's releases before the rename kept it
#define OLD_STATE "/run/diptyx/mount"

static const char *program;

static _Noreturn void fail(const char *what, const char *why)
{
    fprintf(stderr, "%s: %s: %s\n", program, what, why);
    exit(EXIT_FAILURE);
}

// A setting from the environment: DUODECIMO_NAME, else the old DIPTYX_NAME
static const char *setting(const char *name)
{
    char variable[64];
    snprintf(variable, sizeof variable, "DUODECIMO_%s", name);
    const char *value = getenv(variable);
    if (value)
        return value;
    snprintf(variable, sizeof variable, "DIPTYX_%s", name);
    return getenv(variable);
}

// Make a folder unless it exists, as root's, readable by all: the mount on it is the user's.
static void make_folder(const char *path)
{
    if (mkdir(path, 0755) < 0 && errno != EEXIST)
        fail(path, strerror(errno));
}

// Whether the topmost mount on a folder is a Diptyx's card (9P from "duodecimo", or
// "diptyx" as the tool's releases before the rename mounted it)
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
        card = dash && (!strncmp(dash, " - 9p duodecimo ", 16) || !strncmp(dash, " - 9p diptyx ", 13));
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

// A card still mounted on a folder is dead: the port is held while a mount lives, so a port
// appearing means the last one is gone. Unmounting it keeps the new mount from stacking on
// it, as happens when the old one was left by an earlier version of this program.
static void clear_dead(const char *folder)
{
    char *real = realpath(folder, NULL);
    if (!real)
        fail(folder, strerror(errno));
    while (card_on_top(real))
        if (umount2(real, MNT_DETACH) < 0)
            fail(real, strerror(errno));
    free(real);
}

// Make the folder the card mounts on, clear a dead card from it, and note it for "stop"
static void prepare(const char *folder)
{
    make_folder(folder);
    clear_dead(folder);

    make_folder(STATE_DIR);
    FILE *state = fopen(STATE, "w");
    if (!state || fprintf(state, "%s\n", folder) < 0 || fclose(state) != 0)
        fail(STATE, strerror(errno));
}

// mount.duodecimo's options: the owner's, and DUODECIMO_UMASK's modes when it is set (octal, as
// vfat's umask=), such as 002 to let the owner's group write the card too; and for the
// desktop (GLib's mount monitor, which reads them from libmount's utab), that the card is
// shown as "Diptyx" wherever it is mounted, as it otherwise shows only mounts under /media
// and /run/media
static char *mount_options(const char *owner)
{
    const char *mask = setting("UMASK");
    char *options;
    if ((mask && *mask ? asprintf(&options, "%s,umask=%s,x-gvfs-show,x-gvfs-name=Diptyx", owner, mask)
                       : asprintf(&options, "%s,x-gvfs-show,x-gvfs-name=Diptyx", owner)) < 0)
        fail(owner, strerror(ENOMEM));
    return options;
}

// Run a command (mount or umount) and wait for it: true when it succeeded.
static bool run(char *const argv[])
{
    pid_t child = fork();
    if (child < 0)
        fail(argv[0], strerror(errno));
    if (child == 0) {
        execvp(argv[0], argv);
        fprintf(stderr, "%s: %s: %s\n", program, argv[0], strerror(errno));
        _exit(127);
    }
    int status;
    while (waitpid(child, &status, 0) < 0)
        if (errno != EINTR)
            fail(argv[0], strerror(errno));
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

// Mount through mount(8), which runs mount.duodecimo and records the options that are not
// the kernel's (x-gvfs-*) in libmount's utab, where the desktop reads them; then show the
// mount in DUODECIMO_BIND's folders too, recording each for "stop".
static int mount_card(const char *port, const char *folder, const char *options)
{
    char *mount_argv[] = {"mount", "-t", "duodecimo", "-o", (char *)options, (char *)port, (char *)folder, NULL};
    if (!run(mount_argv))
        return EXIT_FAILURE;
    const char *binds = setting("BIND");
    if (!binds || !*binds)
        return EXIT_SUCCESS;
    char *list = strdup(binds);
    if (!list)
        fail(binds, strerror(ENOMEM));
    int result = EXIT_SUCCESS;
    for (char *save = NULL, *bind = strtok_r(list, ":", &save); bind; bind = strtok_r(NULL, ":", &save)) {
        make_folder(bind);
        clear_dead(bind);
        char *bind_argv[] = {"mount", "--bind", "-o", "x-gvfs-hide", (char *)folder, bind, NULL};
        if (!run(bind_argv)) {
            result = EXIT_FAILURE;
            continue;
        }
        FILE *state = fopen(STATE, "a");
        if (!state || fprintf(state, "%s\n", bind) < 0 || fclose(state) != 0)
            fail(STATE, strerror(errno));
        fprintf(stderr, "%s: the card is shown on %s too\n", program, bind);
    }
    free(list);
    return result;
}

// Mount the card for the user DUODECIMO_OWNER names: "USER" or "USER:GROUP"
static int start_for_owner(const char *port, const char *owner)
{
    char *user = strdup(owner);
    if (!user)
        fail(owner, strerror(ENOMEM));
    char *group = strchr(user, ':');
    if (group)
        *group++ = '\0';
    if (!*user || (group && !*group))
        fail("DUODECIMO_OWNER", "give a user, or a user and a group, as USER[:GROUP]");

    char *folder;
    const char *chosen = setting("MOUNT");
    if (chosen && *chosen) {
        folder = strdup(chosen);
        if (!folder)
            fail(chosen, strerror(ENOMEM));
    } else {
        struct passwd *known = getpwnam(user);
        if (!known)
            fail("DUODECIMO_OWNER", "names no user the system knows; set DUODECIMO_MOUNT as well");
        char *media;
        if (asprintf(&media, "/media/%s", known->pw_name) < 0 ||
            asprintf(&folder, "%s/Diptyx", media) < 0)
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
    return mount_card(port, folder, options);
}

static int start(const char *port)
{
    const char *owner = setting("OWNER");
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
    const char *chosen = setting("MOUNT");
    if (chosen && *chosen) {
        folder = strdup(chosen);
        if (!folder)
            fail(chosen, strerror(ENOMEM));
    } else {
        char *media;
        if (asprintf(&media, "/media/%s", user->pw_name) < 0 ||
            asprintf(&folder, "%s/Diptyx", media) < 0)
            fail(user->pw_name, strerror(ENOMEM));
        make_folder("/media");
        make_folder(media);
    }
    prepare(folder);

    // mount.duodecimo attaches them alone, with their primary group, unless DUODECIMO_UMASK lets
    // others in
    char *owner_options;
    if (asprintf(&owner_options, "uid=%u", (unsigned)uid) < 0)
        fail(port, strerror(ENOMEM));
    char *options = mount_options(owner_options);
    fprintf(stderr, "%s: mounting the card on %s for %s\n", program, folder, user->pw_name);
    return mount_card(port, folder, options);
}

static int stop(void)
{
    const char *path = STATE;
    FILE *state = fopen(path, "r");
    if (!state)
        state = fopen(path = OLD_STATE, "r");
    if (!state)
        return EXIT_SUCCESS;  // nothing was mounted
    // The card's folder, then each folder it is bound to; unmounted binds first.
    char *folders[32];
    int count = 0;
    char *line = NULL;
    size_t size = 0;
    ssize_t length;
    while (count < 32 && (length = getline(&line, &size, state)) > 1) {
        line[length - 1] = '\0';
        folders[count] = strdup(line);
        if (!folders[count])
            fail(path, strerror(ENOMEM));
        count++;
    }
    free(line);
    fclose(state);
    unlink(path);
    int result = EXIT_SUCCESS;
    // Lazily: the port is usually gone already, and a program may still have a file open.
    for (int i = count - 1; i >= 0; i--) {
        char *umount_argv[] = {"umount", "-l", folders[i], NULL};
        if (!run(umount_argv))
            result = EXIT_FAILURE;
    }
    return result;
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
