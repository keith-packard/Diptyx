# This PlatformIO pre-build script fails the build when the interface draws a character
# that none of the embedded interface fonts contain. See make_ui_fonts.py.
import os
import subprocess
import sys

Import("env")

script = os.path.join(env.subst("$PROJECT_DIR"), "make_ui_fonts.py")
if subprocess.call([sys.executable, script, "--check"]) != 0:
    sys.stderr.write("Interface fonts are missing glyphs; see above\n")
    env.Exit(1)
