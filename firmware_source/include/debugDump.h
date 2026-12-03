#pragma once

// Print the buffers last sent to the panels as FBDUMP lines on the console, for
// inspection on a host. Lines that are all zero are left out. A 38400 bps line coding
// change on the USB console requests the dump.
void dumpDisplayedScreens();

#include <string>

// Draw a notice the host asked to see ("show NAME" on the USB console) as the firmware
// would, without entering its mode, so the screen dump can capture it. "show back"
// redraws the menu or book page. Returns false for a name that has no notice.
bool showNotice(const std::string &name);
