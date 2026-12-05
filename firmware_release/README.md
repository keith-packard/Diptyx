Here, the compiled firmware of this fork of the Diptyx can be found. Upstream's own releases
are in [MartijndenHoed/Diptyx](https://github.com/MartijndenHoed/Diptyx/tree/main/firmware_release).

## Releases

### 1.2.0+keithp1

The first release, based on upstream's 1.2.0:

- `diptyx_firmware_1.2.0+keithp1.bin`: the full image, flashed at 0x0
- `diptyx_firmware_1.2.0+keithp1_patch.bin`: the app alone, flashed at 0x10000

It adds FreeType fonts (TrueType and OpenType, from the card's `fonts` folder), books laid
out by their style sheets and set in their own fonts, a new interface across both pages,
and Wi-Fi: transfer with a web browser, network libraries (OPDS), and Calibre's wireless
device connection. The built-in manual, from the main menu's Device Manual, describes them.

Coming from upstream's firmware:

- Every book is paginated again when first opened, as the layout has changed.
- The margins, line spacing, paragraph spacing, and paragraph indent return to their
  defaults, as they are now kept in new units; the other settings carry over.
- Upstream's bitmap fonts, YAFF files in the card's `fonts` folder, are not read, and a
  font chosen from them becomes the built-in Vera Sans. Scalable fonts take their place:
  TrueType and OpenType files (`.ttf`, `.otf`) in the card's `fonts` folder, set at any size.
  The easiest way to add them is the [fonts page](https://keith-packard.github.io/Diptyx/fonts.html),
  in Chrome or Edge, which installs collections onto the card over USB: free fonts for the
  ones books ask for most (Times, Arial, Georgia, Palatino, and others), Literata and
  Atkinson Hyperlegible for reading, Unifont for every alphabet, and Microsoft's core fonts
  from their original installers. Fonts can also be dropped on the device's Wi-Fi web page,
  which sends them to the `fonts` folder, or copied there with the card open as a USB drive.
  The device finds new fonts when it starts. The YAFF files can be deleted.

## Manual flashing instructions:
To enter flash mode on your device, make sure it is fully turned off for at least 20 seconds. Then, press and hold the center joystick whilst connecting the device with a USB type-C cable to your pc. 

From there, you can flash the firmware binary with your preferred ESP32 flasher (such as https://www.espboards.dev/tools/program/), in a browser that supports WebSerial (Chrome, Edge)



### Patching
To patch the firmware without resetting all settings upload the diptyx_firmware **patch** file, select address **0x10000**, and proceed to flash the device.


### Fully flashing
To fully flash the device, upload the diptyx_firmware file, select address **0x0000**, and proceed to flash the device. Re-flashing the firmware will reset the device settings and the book metadata stored on the device itself (only if selected from the settings)


After flashing, remove the USB cable, wait for 20 seconds, and boot the device with the power button.
