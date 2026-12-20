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

"""Recovery from a firmware that crashes at every start, as found on 2026-12-09: after three
crashes during startup on USB power, the crash guard waits with only the console's port up,
whose 1200 bps touch "duodecimo dev core" sends to read the dump from the ROM bootloader and
restart the firmware, with no one at the device.

The console's "crash" stands in for the bug; its dump replaces the one saved at the last
real crash, so the test is marked destructive.
"""

import os
import subprocess
import sys
import termios
import time

import pytest
import serial

from duodecimo import console, rom

pytestmark = [pytest.mark.device, pytest.mark.functional, pytest.mark.destructive, pytest.mark.hardware]

CRASHES = 3          # the guard's CRASH_BOOTS_MAX


def crash_once():
    """Send "crash" as soon as the console appears, again every 0.2 s for 3 s, as the first
    line written as the port opens can be lost; True if the firmware went down, False if it
    stayed (the guard, which takes no commands). Startup takes several seconds to reach the
    main loop, so the crash still comes during it."""
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        port = console.find_port()
        if port and os.path.exists(port):
            try:
                s = serial.Serial()
                s.port, s.dtr, s.rts = port, True, False
                s.open()
                began = time.monotonic()
                for tries in range(1, 16):
                    s.write(b"crash\n")
                    s.flush()
                    if rom.wait_for(lambda: not os.path.exists(port), 0.2):
                        break
                print(f"crash: {tries} sent over {time.monotonic() - began:.1f} s")
                s.close()
            except (OSError, serial.SerialException, termios.error):   # the port gone under it
                if not os.path.exists(port):
                    return True
                time.sleep(0.05)
                continue
            return rom.wait_for(lambda: not os.path.exists(port), 2)
        time.sleep(0.05)
    raise TimeoutError("the firmware did not come back after a crash")


def test_crash_guard_waits_for_a_computer(device, tmp_path):
    device.close()
    recovered = False
    try:
        for crashes in range(CRASHES + 2):
            if not crash_once():
                break
        else:
            pytest.fail("the crash guard did not give up")
        assert crashes >= CRASHES - 1, f"the guard gave up after {crashes} crashes"

        core = tmp_path / "core.bin"
        result = subprocess.run([sys.executable, "-m", "duodecimo", "dev", "core", "--elf", "/nonexistent", str(core)],
                                capture_output=True, text=True, timeout=180)
        assert core.exists() and core.stat().st_size > 1024, result.stdout + result.stderr
        assert "running its firmware" in result.stdout, result.stdout + result.stderr
        recovered = True
    finally:
        # The tests after this one share the connection: it is made again however this ends,
        # after a 1200 bps touch and a restart (as "dev core" does) when the test did not get
        # that far, as the guard may hold the firmware.
        if not recovered:
            subprocess.run([sys.executable, "-m", "duodecimo", "dev", "bootloader"], capture_output=True, text=True, timeout=60)
            subprocess.run([sys.executable, "-m", "duodecimo", "dev", "flash", "--restart-only"],
                           capture_output=True, text=True, timeout=120)
        device.reconnect(before=set())
        device.wait_running()
    status = device.status()["status"]
    assert status.get("crashes") == "0", status
