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

# CMakeLists.txt names the firmware version from git describe when CMake configures the
# build, which PlatformIO does only when the CMake files or sdkconfig change. Remove the
# build's ninja file whenever the description changes, so the next build configures
# again and the version stays current.
import os
import subprocess

Import("env")

build_dir = env.subst("$BUILD_DIR")
try:
    version = subprocess.run(["git", "describe", "--tags", "--dirty", "--match", "v[0-9]*"],
                             cwd=env.subst("$PROJECT_DIR"), capture_output=True, text=True).stdout.strip()
except OSError:
    version = ""
stamp = os.path.join(build_dir, "version.stamp")
try:
    with open(stamp) as f:
        built = f.read()
except OSError:
    built = None
if version != built:
    try:
        os.remove(os.path.join(build_dir, "build.ninja"))
    except OSError:
        pass
    os.makedirs(build_dir, exist_ok=True)
    with open(stamp, "w") as f:
        f.write(version)
