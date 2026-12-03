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
