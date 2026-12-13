#ifndef EPDIF_H
#define EPDIF_H

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <vector>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// GPIO Pin assignments (update as needed)
#define RST_PIN_LEFT     GPIO_NUM_8
#define DC_PIN_LEFT      GPIO_NUM_9
#define CS_PIN_LEFT      GPIO_NUM_10
#define BUSY_PIN_LEFT    GPIO_NUM_7

#define RST_PIN_RIGHT     GPIO_NUM_17
#define DC_PIN_RIGHT      GPIO_NUM_18
#define CS_PIN_RIGHT      GPIO_NUM_21
#define BUSY_PIN_RIGHT    GPIO_NUM_14

#ifdef __cplusplus
}
#endif

class EpdIf {
public:
    EpdIf(void);
    ~EpdIf(void);

    static int  initSPI(void);
    static void shutDownSPI(void);
    static void DigitalWrite(gpio_num_t pin, int value); 
    static int  DigitalRead(gpio_num_t pin);
    static void DelayMs(unsigned int delaytime);
    static void SpiTransfer(uint8_t data,gpio_num_t cs_pin);
    static void SpiTransfer(const unsigned char *data,gpio_num_t cs_pin,int length);
    static spi_device_handle_t spi_handle;
    static bool SPIactive;
    // For testing over the console ("panels off"): nothing is sent to the panels and they
    // read as idle at once, so displays take no time; what would be shown is still recorded.
    static bool panelsOff;
    // Display jobs (Epd::beginJob): while job is set, the primitives above called from any
    // task but the display task append themselves to it rather than act, and runJob does
    // them later, in order, in the display task. A busy wait is recorded with recordWait and
    // done through waitHook.
    static std::vector<uint8_t> *job;
    static TaskHandle_t displayTask;
    static bool recording();
    static void recordWait(gpio_num_t first, gpio_num_t second, int blinks);
    static void (*waitHook)(gpio_num_t first, gpio_num_t second, int blinks);
    static void runJob(const std::vector<uint8_t> &ops);
    // A part of a job the display task may skip, recorded between beginSkippable and
    // endSkippable: as the task comes to it, it asks skipHook, and when told to, goes on after
    // it and sets the part's bit in skipped, for the recording code to account for.
    static size_t beginSkippable(uint8_t bit);
    static void endSkippable(size_t at);
    static bool (*skipHook)();
    static volatile uint8_t skipped;

private:
    
};

#endif // EPDIF_H