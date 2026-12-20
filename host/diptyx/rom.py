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

"""The ESP32-S3's ROM bootloader: entering it from the running firmware, running esptool
there, and restarting into the firmware.

The firmware reboots into the ROM bootloader when its serial port is opened at 1200 bps.
Leaving it, the chip must not be reset as esptool resets it: chip resets (esptool's RTS
reset, the RTC watchdog) latch the strapping pins again, and on this board GPIO0 then
reads low, so the chip lands back in the bootloader. Instead, FORCE_DOWNLOAD_BOOT is
cleared and a software system reset issued, which keeps the pins latched at power on.
"""

import contextlib
import glob
import io
import os
import subprocess
import sys
import time

import serial

from . import console

ROM_PRODUCT = "1001"  # 303a:1001, the ROM bootloader's USB-Serial/JTAG port


def usb_products():
    """The USB product IDs of attached Espressif devices."""
    products = []
    for dev in glob.glob("/sys/bus/usb/devices/*"):
        try:
            with open(f"{dev}/idVendor") as f:
                if f.read().strip() != "303a":
                    continue
            with open(f"{dev}/idProduct") as f:
                products.append(f.read().strip())
        except OSError:
            pass
    return products


# The Diptyx's USB device (its sysfs folder), once its port has been found: it keeps its
# place on the bus as it restarts between the firmware and the ROM bootloader, so it is
# followed there, rather than taking any 303a:1001 for it: another Espressif board, such
# as an ESP32-C3's USB-Serial/JTAG, is always one.
_device = None


def _usb_device(port):
    """The sysfs folder of the USB device behind a serial port, or None (not Linux)."""
    try:
        tty = os.path.basename(os.path.realpath(port))
        return os.path.dirname(os.path.realpath(f"/sys/class/tty/{tty}/device"))
    except OSError:
        return None


def _product(device):
    try:
        with open(f"{device}/idProduct") as f:
            return f.read().strip()
    except OSError:
        return None


def diptyx_product():
    """The Diptyx's USB product ID ("4003" running, "1001" in the ROM bootloader), or None
    when it is not on the bus; "" when it cannot be told apart from other Espressif
    devices (no sysfs), when callers go by usb_products alone."""
    global _device
    port = console.find_port()
    device = _usb_device(port) if port and os.path.exists(port) else None
    if device and _product(device):
        _device = device
    elif _device is None:
        return "" if port else None
    return _product(_device)


def in_bootloader():
    product = diptyx_product()
    return ROM_PRODUCT in usb_products() if product == "" else product == ROM_PRODUCT


def wait_for(predicate, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.2)
    return False


def firmware_running():
    product = diptyx_product()
    if product == "":
        products = usb_products()
        return bool(products) and ROM_PRODUCT not in products
    return product is not None and product != ROM_PRODUCT


def enter_bootloader(notice=None):
    """Reboot the running firmware into the ROM bootloader, first naming the notice it shows
    while the flash is worked on ("install", "backup", or "restore"; firmware without
    notices ignores it). Does nothing when the bootloader is already running."""
    if in_bootloader():
        return
    if not usb_products() or diptyx_product() is None:
        sys.exit("no Diptyx found on USB: connect it and turn it on")
    port = console.require_port()
    if notice:
        try:
            console.send_line(port, f"notice {notice}")
        except (OSError, serial.SerialException):
            pass
    print("restarting the Diptyx into its ROM bootloader", flush=True)
    for attempt in range(3):  # the firmware occasionally misses the touch
        try:
            serial.Serial(port, 1200).close()
        except serial.SerialException as e:
            print(e, file=sys.stderr)
        if wait_for(in_bootloader, 10):
            break
    else:
        sys.exit("the Diptyx did not enter its ROM bootloader. Start it there by hand: with the "
                 "power off, hold the joystick pressed in while plugging in USB, then try again")
    if not wait_for(lambda: os.path.exists(console.find_port() or ""), 10):
        sys.exit("the ROM bootloader's serial port did not appear")
    time.sleep(0.5)


def open_rom_port():
    """Open the USB-Serial/JTAG port without pulsing reset. The kernel raises DTR and RTS on
    open, and pyserial then sets DTR before RTS; starting from DTR=1, RTS=0 never passes
    through the RTS=1, DTR=0 state that resets the chip."""
    s = serial.Serial()
    s.port, s.baudrate, s.timeout = console.require_port(), 115200, 0.5
    s.dtr, s.rts = True, False
    s.open()
    s.dtr = False
    return s


def restart_into_flash():
    """From the ROM bootloader, start the firmware in flash."""
    import esptool.util
    from esptool.targets import ESP32S3ROM
    s = open_rom_port()
    esp = ESP32S3ROM(s, 115200)
    with contextlib.redirect_stdout(io.StringIO()):  # esptool's warnings about connecting this way
        esp.connect("no_reset")
    esp.write_reg(0x6000812C, 0)                # RTC_CNTL_OPTION1: clear FORCE_DOWNLOAD_BOOT
    options0 = esp.read_reg(0x60008000)         # RTC_CNTL_OPTIONS0
    try:
        # RTC_CNTL_SW_SYS_RST: the chip resets before acknowledging
        esp.write_reg(0x60008000, options0 | (1 << 31))
    except esptool.util.FatalError:
        pass
    s.close()


def run_esptool(*arguments, verbose=False):
    """Run esptool on the device, which must be in its ROM bootloader, leaving it there;
    returns esptool's exit status."""
    command = [sys.executable, "-m", "esptool", "--chip", "esp32s3", "--port", console.require_port(),
               "--before", "no_reset", "--after", "no_reset", *arguments]
    if verbose:
        print(" ".join(command), flush=True)
    return subprocess.call(command)


def restart():
    """Restart from the ROM bootloader into the firmware, and wait for it."""
    print("restarting the Diptyx", flush=True)
    restart_into_flash()
    if not wait_for(firmware_running, 30):
        sys.exit("the Diptyx is still in its ROM bootloader: hold both page buttons down for about ten seconds, without the center, to start it")
