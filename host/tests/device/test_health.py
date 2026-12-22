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

"""Checks of the device's health that would have caught the bugs found on 2026-12-09: Wi-Fi
failing to start for want of internal RAM, menu text cut short, a stale clock shown as
real, and slow or stuck startups.

The memory floors are set well below what a healthy build has (about 138 KB of internal RAM
free when the main loop starts, with Bluetooth on) and well above what broke Wi-Fi (about
60 KB): Wi-Fi's driver needs about 50 KB of internal RAM to start.
"""

import time

import pytest

pytestmark = [pytest.mark.device]

INTERNAL_AT_MAIN_LOOP = 96 * 1024   # internal RAM free as the main loop starts
DMA_BLOCK = 32 * 1024               # the largest DMA-capable block, as Wi-Fi's buffers need
STACK_HEADROOM = 512                # bytes each named task has kept free since boot
STARTUP_BUDGET_MS = 30000           # boot to the main loop's first ready, with the index current
SETTINGS_MENUS = ("Book settings", "Device settings", "E-ink settings", "Wi-Fi", "Bluetooth")


@pytest.mark.smoke
def test_status_says_whether_the_clock_is_known(booted):
    assert booted.status()["status"].get("clock") in ("known", "unknown")


@pytest.mark.smoke
def test_no_crash_since_the_last_start(booted):
    """The device last started for an ordinary reason, not a panic or a watchdog, and is not
    in a run of crash boots (status' reset= and crashes=)."""
    status = booted.status()["status"]
    assert "reset" in status, "firmware before status' reset reason"
    assert status["reset"] not in ("panic", "int_wdt", "task_wdt", "wdt", "brownout", "cpu_lockup"), status
    assert status.get("crashes") == "0", status


@pytest.mark.smoke
@pytest.mark.hardware
def test_wifi_reports_no_failure_to_start(booted):
    """Wi-Fi's last failure, if any, is not the radio failing to start (out of memory)."""
    wifi = booted.wifi_status()
    for failure in ("Out of memory", "Radio failed"):
        assert not wifi["failure"].startswith(failure), wifi


@pytest.mark.smoke
@pytest.mark.hardware
def test_internal_ram_is_left_for_wifi(booted):
    steps = dict((step, free) for step, free, _ in booted.status()["startup"])
    assert "main loop" in steps, "firmware before startup memory checkpoints"
    assert steps["main loop"] >= INTERNAL_AT_MAIN_LOOP, \
        f"{steps['main loop']} bytes of internal RAM free at the main loop; the steps: {steps}"


@pytest.mark.smoke
@pytest.mark.hardware
def test_a_dma_block_is_left_for_wifi(booted):
    memory = booted.status()["memory"]
    assert memory["dma_largest"] >= DMA_BLOCK, memory


@pytest.mark.smoke
@pytest.mark.hardware
def test_every_task_keeps_stack_headroom(booted):
    stacks = booted.status()["stacks"]
    assert stacks, "firmware before stack reports"
    short = {task: free for task, free in stacks.items() if free < STACK_HEADROOM}
    assert not short, f"tasks near their stacks' ends: {short}"


@pytest.mark.functional
def test_menu_text_fits_at_the_default_size(booted):
    """Every settings menu's names, descriptions, and values fit without an ellipsis (book
    titles in the library may be long; they are not walked here)."""
    shown = set()
    for menu in SETTINGS_MENUS:
        screen = booted.open_menu("Settings", menu)
        if menu == "Wi-Fi":
            time.sleep(8)                    # the scan's networks join the list
            screen = booted.screen()
        for _ in screen["items"]:            # every item drawn selected
            booted.press("down")
        for item in booted.screen()["items"]:
            shown |= {item.get(k) for k in ("name", "description", "extra", "value") if item.get(k)}
    booted.main_menu()
    cut = [text for text in booted.shortened() if text in shown]
    assert not cut, f"menu text shortened to fit: {cut}"


@pytest.mark.functional
@pytest.mark.hardware
def test_wifi_starts_and_scans(booted):
    """Opening the Wi-Fi menu starts the radio and scans: networks are listed, or, where
    none is in range, no failure to start or scan is reported."""
    screen = booted.open_menu("Settings", "Wi-Fi")
    for _ in range(10):
        if not any(item["name"].startswith("Looking") for item in screen["items"]):
            break
        time.sleep(2)
        screen = booted.screen()
    booted.main_menu()
    wifi = booted.wifi_status()
    for failure in ("Out of memory", "Radio failed", "Scan failed"):
        assert not wifi["failure"].startswith(failure), wifi


@pytest.mark.functional
@pytest.mark.hardware
def test_startup_is_quick_and_leaves_internal_ram(device):
    """A restart reaches the main loop within its budget, with the library index current,
    and leaves internal RAM for Wi-Fi."""
    device.restart()                         # writes the index if it was stale
    elapsed = device.restart()
    assert device.status()["status"].get("reset") in ("sw", None), "not the restart asked for"
    assert elapsed is not None and elapsed <= STARTUP_BUDGET_MS, f"{elapsed} ms to the first ready"
    steps = dict((step, free) for step, free, _ in device.status()["startup"])
    assert steps.get("main loop", 0) >= INTERNAL_AT_MAIN_LOOP, steps


@pytest.mark.functional
@pytest.mark.hardware
def test_standby_resumes_in_place(booted):
    """Standby keeps the page in memory: a press brings back the same screen at once, with
    no restart and no library reload, and is then acted on as on a running device (on USB
    power, the stand-in standby; on battery, light sleep, which needs someone at the device)."""
    before = booted.screen()
    since = booted.mark()
    booted._send("standby")
    booted.wait_for(r"Standby on USB power: waiting", since=since, timeout=30)
    booted._send("press down")
    booted.wait_for(r"Standby: resumed", since=since, timeout=30)
    booted.wait_for(r"Button press \d+: ", since=since, timeout=30)   # the waking press, acted on
    booted.wait_for(r"(^|: )ready \d+", since=since, timeout=60)
    after = booted.screen()
    with booted.cond:
        lines = booted.lines[since:]
    assert not any("Library index" in line or "memory: app_main" in line for line in lines), "started again"
    # Down may move a menu's selection, as it would awake; the screen is otherwise the same.
    for key in ("mode", "title", "book", "page"):
        assert after.get(key) == before.get(key), (key, before.get(key), after.get(key))



@pytest.mark.hardware
def test_a_console_line_wakes_standby(booted):
    """On USB power, any line on the console wakes the device from standby, as a press does,
    so a computer reaching it need not press first; the line's request is then answered."""
    before = booted.screen()
    since = booted.mark()
    booted._send("standby")
    booted.wait_for(r"Standby on USB power: waiting", since=since, timeout=30)
    after = booted.screen(timeout=30)   # answered only once it has woken
    booted.wait_for(r"Standby: woken by the console", since=since, timeout=5)
    for key in ("mode", "title", "book", "page", "selected"):
        assert after.get(key) == before.get(key), (key, before.get(key), after.get(key))


BOOKS_WALKED = 24                  # different books opened between the two measurements
PSRAM_LOST = 150 * 1024             # what the walk may lose (keithp4 lost about 15 KB a book)
BACKGROUND_COUNTING_S = 20          # how long each book is left to count its pages


def _psram(device):
    """Free PSRAM and its largest block, from the console's "heap map"."""
    import re
    since = device.mark()
    device._send("heap map")
    line = device.wait_for(r"heap map: end", since=since, timeout=20)
    m = re.search(r"end, (\d+) free, largest (\d+)", line)
    return int(m.group(1)), int(m.group(2))


def _open_and_count(device, path):
    since = device.mark()
    device.open_book(path)
    try:
        device.wait_for(r"done: paginating|paginated: ", since=since, timeout=BACKGROUND_COUNTING_S)
    except TimeoutError:
        pass  # the next open abandons the count, as a reader turning to another book does


@pytest.mark.functional
def test_opening_books_holds_memory(booted):
    """Opening one book after another leaves PSRAM as it was: keithp4 first kept every opened
    book's page starts, page counts, and picture sizes, and its overnight walk went from
    5.4 MB free to 2.6 MB, the largest block from 5.1 MB to 944 KB, until books failed to
    load. What is held depends on the open book, so memory is measured with the same book
    open before and after a walk through different books; reopening the same books would
    not show it, as each book's data was kept only once."""
    books = sorted(b["path"] for b in booted.library() if b["path"].lower().endswith(".epub"))
    assert len(books) >= BOOKS_WALKED + 4, "too few books on the card"
    step = len(books) // (BOOKS_WALKED + 4)
    spread = books[::step]
    measure, warm, walk = spread[0], spread[1:4], spread[4:4 + BOOKS_WALKED]
    for path in warm + [measure]:  # caches meant to stay, filled first
        _open_and_count(booted, path)
    free0, block0 = _psram(booted)
    for path in walk + [measure]:
        _open_and_count(booted, path)
    free1, block1 = _psram(booted)
    assert free0 - free1 <= PSRAM_LOST, f"PSRAM free fell from {free0} to {free1} over {len(walk)} books"
    assert block1 >= block0 * 3 // 4, f"the largest PSRAM block fell from {block0} to {block1} over {len(walk)} books"
