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

"""Quick checks of a connected Diptyx's console: answers, numbered presses, settings."""

import re

import pytest

pytestmark = [pytest.mark.device, pytest.mark.smoke]


def test_screen_names_its_mode(booted):
    screen = booted.screen()
    assert screen["mode"] in ("menu", "reading", "book menu", "transfer", "manual", "question")


def test_menu_screen_gives_its_path(booted):
    screen = booted.screen()
    if screen["mode"] != "menu":
        pytest.skip("not at a menu")
    assert screen["path"] and screen["path"][-1] == screen["title"]


def test_a_press_is_numbered_and_its_ready_reports_it(booted):
    since = booted.mark()
    number = booted._press("down")
    assert number is not None, "firmware before numbered presses"
    line = booted.wait_ready(number, since=since)
    assert int(re.search(r"ready (\d+)$", line).group(1)) >= number
    booted.press("up")


def test_a_setting_is_set_by_name_and_put_back(settings):
    before = settings.device.get("Font size")
    other = "10 pt" if before != "10 pt" else "11 pt"
    assert settings.set("Font size", other) == other
    assert settings.device.get("Font size") == other
    settings.restore()
    assert settings.device.get("Font size") == before


def test_an_unknown_setting_is_refused(booted):
    with pytest.raises(ValueError):
        booted.get("No such setting")
