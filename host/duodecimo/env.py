# SPDX-License-Identifier: MIT
#
# Copyright © 2026 Keith Packard
#
# Permission is hereby granted, free of charge, to any person obtaining a copy of this
# software and associated documentation files (the "Software"), to deal in the Software
# without restriction, including without limitation the rights to use, copy, modify, merge,
# publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
# to whom the Software is furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all copies or
# substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
# PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
# FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
# OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
# DEALINGS IN THE SOFTWARE.

"""The tool's settings from the environment and its folders, under the names it had before
it was renamed from diptyx to duodecimo as well as the new ones."""

import os

NAME = "duodecimo"
OLD_NAME = "diptyx"


def get(name, default=None):
    """$DUODECIMO_NAME, else the old $DIPTYX_NAME, else the default."""
    value = os.environ.get(f"{NAME.upper()}_{name}")
    if value is None:
        value = os.environ.get(f"{OLD_NAME.upper()}_{name}")
    return default if value is None else value


def cache_dir():
    """The tool's cache folder: ~/.cache/duodecimo, or the old ~/.cache/diptyx when only that
    one exists."""
    base = os.path.expanduser("~/.cache")
    folder = os.path.join(base, NAME)
    old = os.path.join(base, OLD_NAME)
    if not os.path.isdir(folder) and os.path.isdir(old):
        return old
    return folder


def defaults():
    """The settings in /etc/default/duodecimo, over those in the old /etc/default/diptyx, as
    duodecimo-mount.service reads them, with each old DIPTYX_ name given its new one."""
    settings = {}
    for path, prefix in ((f"/etc/default/{OLD_NAME}", OLD_NAME.upper() + "_"),
                         (f"/etc/default/{NAME}", NAME.upper() + "_")):
        try:
            lines = open(path).read().splitlines()
        except OSError:
            continue
        for line in lines:
            name, _, value = line.strip().partition("=")
            name = name.strip()
            if name.startswith(prefix):
                settings[NAME.upper() + "_" + name[len(prefix):]] = value.strip().strip("\"'")
    return settings
