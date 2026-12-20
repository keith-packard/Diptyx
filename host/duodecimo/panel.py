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

"""Show or change the panel tuning: how the e-paper panels are driven to draw four levels of
gray. The defaults suit the panels this firmware was tuned on; another device's panels may
need other values, found with the test pages. duodecimo(1) describes each setting, and how to
tune them.

  duodecimo panel                 show the settings
  duodecimo panel NAME=VALUE...   change settings (VALUE "default" for the default)
  duodecimo panel --reset         put every setting back to its default
  duodecimo panel --test full|turn|stripes [--cells P...]
                                  draw a test page, until Enter is pressed
  duodecimo panel --calibrate [full|turn]
                                  tune the grays, asking which test cells match

Changes are saved with the device's settings and take effect at the next page drawn.
"""

import argparse
import sys

from . import console

# Each setting's meaning, as duodecimo(1) gives it at greater length.
SETTINGS = {
    "fullHz": "full updates' frame rate, Hz (50 to 100 by 10)",
    "flash": "full updates' flash, frames each of black, white, and black",
    "fullLight": "full update: light gray's frames toward black, from white",
    "fullDark": "full update: dark gray's frames toward white, from black",
    "fullLightBack": "full update: light gray's return frames toward white",
    "fullDarkBack": "full update: dark gray's return frames toward black",
    "turnHz": "page turns' frame rate, Hz (50 to 100 by 10)",
    "turnLight": "turn: light gray's frames toward black, from white",
    "turnDark": "turn: dark gray's frames toward black, from white",
    "turnLightBack": "turn: light gray's return frames toward white",
    "turnDarkBack": "turn: dark gray's return frames toward white",
    "turnBlack": "turn: black's frames toward black",
    "clearBlack": "turn: frames clearing black toward white",
    "clearGray": "turn: frames clearing either gray toward white",
    "ditherLight": "light gray's reflectance for pictures, thousandths",
    "ditherDark": "dark gray's reflectance for pictures, thousandths",
    "pictureExponent": "pictures' values to light: a power in tenths, or 0 for sRGB",
    "pictureDeadZone": "flat pictures' areas kept to one gray, thousandths of white",
}

# The test pages' cells of dither, in percent white: light gray's ten, then dark gray's.
CELLS = [58, 60, 62, 64, 66, 68, 70, 72, 74, 76, 24, 26, 28, 30, 32, 34, 36, 38, 40, 44]


def parse(answer):
    """The firmware's "panel:" line as [(name, value, default)]."""
    out = []
    for field in answer.split():
        name, _, rest = field.partition("=")
        value, _, default = rest.partition("/")
        out.append((name, int(value), int(default)))
    return out


def show(settings):
    width = max(len(name) for name, _, _ in settings)
    for name, value, default in settings:
        mark = "*" if value != default else " "
        print(f"{mark} {name:<{width}} {value:>4}  (default {default:>4})  {SETTINGS.get(name, '')}")
    if any(value != default for _, value, default in settings):
        print("* changed from the default")


def request(port, line):
    answer = console.ask(port, line, "panel: ")
    if answer is None:
        sys.exit("the Diptyx did not answer; its firmware may predate the panel command")
    if answer.startswith("error: "):
        sys.exit(f"duodecimo panel: {answer[7:]}")
    return parse(answer)


# The grays' targets, in percent of white's reflectance: even steps between white and black.
TARGETS = {"light": 67, "dark": 33}
CLOSE = 2   # a gray this near its target is done

# Each kind of update's frame counts for each gray, and which way more frames move the gray:
# -1 darker, +1 lighter.
KNOBS = {
    "full": {"light": ("fullLight", -1), "dark": ("fullDark", +1)},
    "turn": {"light": ("turnLight", -1), "dark": ("turnDark", -1)},
}


def read_match(gray, cells):
    """Ask which cell a gray matches: one percentage, two it falls between ("64-68"), or
    "<" or ">" for darker or lighter than every cell. Returns (percentage, exact), exact
    false when beyond every cell, or None to stop."""
    low, high = min(cells), max(cells)
    while True:
        answer = input(f"  {gray} gray matches which cell? ").strip().lower()
        if answer in ("q", "quit"):
            return None
        if answer.startswith("<"):
            return low - 4, False
        if answer.startswith(">"):
            return high + 4, False
        try:
            parts = [float(p) for p in answer.replace(" ", "").split("-") if p]
            if 1 <= len(parts) <= 2:
                return sum(parts) / len(parts), True
        except ValueError:
            pass
        print(f"  a cell's percentage (such as {cells[len(cells) // 2]}), two it falls between "
              f"(such as 64-68), < or > for beyond every cell, or q to stop")


def next_frames(seen, target, direction, slope):
    """The frames to try next for a gray, from seen ({frames: (percentage, exact)}), or None
    when no frame count is worth trying: the last was close enough, or the target lies between
    two adjacent counts already tried. The step comes from the percent a frame (slope),
    kept inside the counts known to land on either side of the target."""
    best = min(seen, key=lambda n: abs(seen[n][0] - target))
    if abs(seen[best][0] - target) <= CLOSE:
        return None
    # Counts whose gray came out lighter or darker than the target, as frame bounds.
    lighter = [n for n, (m, _) in seen.items() if m > target]
    darker = [n for n, (m, _) in seen.items() if m < target]
    # More frames move the gray by direction (+1 lighter): darker counts lie below the target
    # count when more frames lighten, above when they darken.
    low, high = 0, 256
    for n in (darker if direction > 0 else lighter):
        low = max(low, n)
    for n in (lighter if direction > 0 else darker):
        high = min(high, n)
    frames = best + round((target - seen[best][0]) / slope * direction)
    frames = max(low + 1, min(high - 1, frames))
    if not 1 <= frames <= 255 or frames in seen or low + 1 > high - 1:
        return None
    return frames


def calibrate_kind(port, kind, values):
    """Tune one kind of update's two grays, a frame count each. Returns {gray: percentage
    measured at the frames chosen}, or None if stopped."""
    knobs = KNOBS[kind]
    slope = {gray: 3.5 for gray in knobs}       # percent a frame, refined as it goes
    seen = {gray: {} for gray in knobs}         # gray: {frames: (percentage, exact)}
    done = set()
    print(f"\n{'Full updates' if kind == 'full' else 'Page turns'}: the grays' targets are "
          f"{TARGETS['light']}% and {TARGETS['dark']}%.")
    for attempt in range(10):
        print(f"Drawing the calibration page by {'a full update' if kind == 'full' else 'a page turn'} "
              f"(light {values[knobs['light'][0]]}, dark {values[knobs['dark'][0]]} frames)...")
        console.ask(port, f"graytest {'turn ' if kind == 'turn' else ''}" + " ".join(map(str, CELLS)),
                    "graytest: shown", timeout=20, tries=1)
        changes = {}
        for gray, (name, direction) in knobs.items():
            if gray in done:
                continue
            cells = CELLS[:10] if gray == "light" else CELLS[10:]
            answer = read_match(gray, cells)
            if answer is None:
                return None
            n = values[name]
            exact = [(f, m) for f, (m, e) in seen[gray].items() if e]
            seen[gray][n] = answer
            if answer[1] and exact:
                f, m = min(exact, key=lambda fm: abs(fm[0] - n))
                if abs(answer[0] - m) >= 1:
                    slope[gray] = min(10.0, max(1.0, abs(answer[0] - m) / abs(n - f)))
            target = next_frames(seen[gray], TARGETS[gray], direction, slope[gray])
            if target is None:
                done.add(gray)
                target = min(seen[gray], key=lambda f: abs(seen[gray][f][0] - TARGETS[gray]))
            if target != n:
                changes[name] = target
        if changes:
            settings = request(port, "panel " + " ".join(f"{k}={v}" for k, v in changes.items()))
            values.update({name: value for name, value, _ in settings})
        if len(done) == len(knobs):
            break
    result = {}
    for gray, (name, _) in knobs.items():
        n = values[name]
        if n not in seen[gray]:   # out of rounds: the best seen
            n = min(seen[gray], key=lambda f: abs(seen[gray][f][0] - TARGETS[gray]))
            values.update({k: v for k, v, _ in request(port, f"panel {name}={n}")})
        result[gray] = seen[gray][n][0]
        print(f"  {gray} gray: {name}={n}, about {result[gray]:g}%")
    return result


def calibrate(port, kinds, settings):
    values = {name: value for name, value, _ in settings}
    before = dict(values)
    print("Each test cell's left half is a dither of black and white at the percentage shown; its")
    print("right half is the gray. Look from a little way off, and answer with the cell whose halves")
    print("match, or two it falls between (such as 64-68). q stops and puts the settings back.")
    measured = {}
    try:
        for kind in kinds:
            result = calibrate_kind(port, kind, values)
            if result is None:
                raise KeyboardInterrupt
            measured[kind] = result
    except (KeyboardInterrupt, EOFError):
        changed = {k: v for k, v in before.items() if values.get(k) != v}
        if changed:
            request(port, "panel " + " ".join(f"{k}={v}" for k, v in changed.items()))
        console.send_line(port, "reopen")
        print("\nstopped; the settings are as they were")
        return 1
    # Pictures are dithered to the grays as measured, over the kinds of update tuned, when
    # those differ from the dither's grays by more than a reading of the cells resolves.
    dither = {}
    for gray, name in (("light", "ditherLight"), ("dark", "ditherDark")):
        levels = [measured[kind][gray] for kind in measured]
        level = round(sum(levels) / len(levels) * 10)
        if abs(level - values[name]) > CLOSE * 10:
            dither[name] = level
    if dither:
        settings = request(port, "panel " + " ".join(f"{k}={v}" for k, v in dither.items()))
    else:
        settings = request(port, "panel")
    console.send_line(port, "reopen")
    print()
    changed = [(name, value) for name, value, _ in settings if before.get(name) != value]
    if changed:
        print("Changed: " + ", ".join(f"{name} {before[name]} to {value}" for name, value in changed))
    else:
        print("Nothing needed changing.")
    return 0


def main(argv=None):
    ap = argparse.ArgumentParser(prog="duodecimo panel", description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("changes", nargs="*", metavar="NAME=VALUE", help="settings to change")
    ap.add_argument("--reset", action="store_true", help="put every setting back to its default")
    ap.add_argument("--test", choices=("full", "turn", "stripes"),
                    help="draw a test page: the grays by a full update or by a page turn, or stripes")
    ap.add_argument("--cells", nargs=20, type=int, metavar="P",
                    help="the test page's dither cells, in percent white: ten for light gray, ten for dark")
    ap.add_argument("--calibrate", nargs="?", const="both", choices=("full", "turn", "both"),
                    help="tune the grays, asking which test cells match (full updates, page turns, or both)")
    ap.add_argument("--port", default=None, help="the device's serial port (default: found by its USB ID)")
    args = ap.parse_args(argv)
    port = console.require_port(args.port)

    settings = request(port, "panel")
    if args.reset:
        settings = request(port, "panel reset")
    if args.changes:
        defaults = {name: default for name, _, default in settings}
        pairs = []
        for change in args.changes:
            name, equals, value = change.partition("=")
            if not equals:
                sys.exit(f"duodecimo panel: {change!r} is not NAME=VALUE")
            if name not in defaults:
                sys.exit(f"duodecimo panel: no setting {name!r}; the settings are {', '.join(defaults)}")
            if value == "default":
                value = str(defaults[name])
            pairs.append(f"{name}={value}")
        settings = request(port, "panel " + " ".join(pairs))
        # Pictures are dithered as they are laid out, so the page shown is drawn again with
        # the new grays or conversion, to compare.
        if any(pair.startswith(("dither", "picture")) for pair in pairs):
            console.send_line(port, "reopen")
    if args.calibrate:
        return calibrate(port, ("full", "turn") if args.calibrate == "both" else (args.calibrate,), settings)
    if args.test:
        if args.test == "stripes":
            console.send_line(port, "stripetest")
        else:
            cells = " ".join(map(str, args.cells or CELLS))
            console.send_line(port, f"graytest {'turn ' if args.test == 'turn' else ''}{cells}")
            print("Each cell's left half is a dither of black and white at its percentage; its right")
            print("half is the gray. Find the cells whose halves match, from a little way off.")
        try:
            input("Press Enter to put the test page away. ")
        finally:
            console.send_line(port, "reopen")
        return 0
    show(settings)
    return 0
