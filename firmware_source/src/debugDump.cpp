#include "debugDump.h"
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "device.h"

static void dumpFramebuffer(char panel, const unsigned char *framebuffer)
{
    if (!framebuffer) return;
    const int size = EPD_WIDTH * EPD_HEIGHT / 8;
    for (int offset = 0; offset < size; offset += 64)
    {
        bool blank = true;
        for (int i = offset; i < offset + 64 && i < size; i++) blank = blank && framebuffer[i] == 0;
        if (blank) continue;
        // Format the whole line first, since each console call costs about as much as a line.
        static const char hex[] = "0123456789abcdef";
        char line[16 + 2 * 64 + 2];
        int n = snprintf(line, sizeof line, "FBDUMP %c %05d ", panel, offset);
        for (int i = offset; i < offset + 64 && i < size; i++)
        {
            line[n++] = hex[framebuffer[i] >> 4];
            line[n++] = hex[framebuffer[i] & 15];
        }
        line[n++] = '\n';
        fwrite(line, 1, n, stdout);
    }
}

void dumpDisplayedScreens()
{
    Epd &epd = Device::getInstance().renderer->epd;
    dumpFramebuffer('L', epd.shown[true]);
    dumpFramebuffer('R', epd.shown[false]);
    printf("FBDUMP END\n");
}
