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

"""Fixtures for the tests that drive a connected Diptyx.

They run only with --device, so the host tests (and Debian's autopkgtest, and CI) pass
without one:

    pytest tests                         # host tests only
    pytest tests --device -m smoke       # and the device's quick checks

The device's console is found as the other commands find it ($DIPTYX_PORT overrides), and
$DIPTYX_LOG names a file for everything it prints during the session.
Markers say what a test costs: smoke (minutes), functional (tens of minutes), corpus
(hours), and destructive (full installs, settings reset).
"""

import pytest


def pytest_addoption(parser):
    parser.addoption("--device", action="store_true", help="run the tests that need a connected Diptyx")


def pytest_collection_modifyitems(config, items):
    if config.getoption("--device"):
        return
    skip = pytest.mark.skip(reason="needs a connected Diptyx (--device)")
    for item in items:
        if "device" in item.keywords:
            item.add_marker(skip)


@pytest.fixture(scope="session")
def device():
    """The device's console, held open for the session; with DIPTYX_LOG set, every line it
    prints goes to that file too, for a failure's context."""
    import os
    from diptyx.harness import Device
    path = os.environ.get("DIPTYX_LOG")
    d = Device(log=open(path, "a") if path else None)
    d.open()
    yield d
    d.close()


@pytest.fixture
def booted(device):
    """The device past the boot question, its main loop running."""
    device.answer_usb("charge", timeout=2)
    device.wait_running()
    return device


class Settings:
    """Settings changed through the console, each put back as it was after the test."""

    def __init__(self, device):
        self.device = device
        self.saved = {}

    def set(self, name, value):
        if name not in self.saved:
            self.saved[name] = self.device.get(name)
        return self.device.set(name, value)

    def restore(self):
        for name, value in reversed(list(self.saved.items())):
            self.device.set(name, value)


@pytest.fixture
def settings(booted):
    s = Settings(booted)
    yield s
    s.restore()
