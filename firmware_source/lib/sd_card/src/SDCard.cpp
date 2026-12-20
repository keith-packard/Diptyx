#include <stdio.h>
#include <string.h>
#include <sys/unistd.h>
#include <sys/stat.h>
#include "esp_err.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "diskio_sdmmc.h"
#include "board.h"
#if defined(DIPTYX_BOARD_X3)
#include "driver/gpio.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#else
#include "driver/sdmmc_host.h"
#endif
#include "sdmmc_cmd.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "SDCard.h"
#include "cardFs.h"
#include "cardDisk.h"

static const char *TAG = "SDC";

SDCard::SDCard(const char *mount_point,
               gpio_num_t clk, gpio_num_t cmd, gpio_num_t d0)
{
    m_mount_point = mount_point;
    esp_err_t ret;

    // Mount options
    esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
    mount_config.format_if_mount_failed = false;
    // The card layer's handles (cardFs.h), which every open file shares.
    mount_config.max_files = CARD_HANDLES;
    mount_config.allocation_unit_size = 16 * 1024;

#if defined(DIPTYX_BOARD_X3)
    // The X3's card is on the SPI bus it shares with the panel (clk, cmd, and d0 are its
    // clock, data out, and data in), selected by GPIO12, powered by GPIO13 high; the bus is
    // brought up by whichever comes first. 20 MHz, as the probe found it ran.
    ESP_LOGI(TAG, "Initializing SD card over SPI");
    // Off first, then on: a reset (a host opening the console's port resets the chip) can come
    // in the middle of a command to the card, which keeps its power through it and then
    // answers no command until its power is cut.
    gpio_reset_pin(GPIO_NUM_13);
    gpio_set_direction(GPIO_NUM_13, GPIO_MODE_OUTPUT);
    gpio_set_level(GPIO_NUM_13, 0);
    vTaskDelay(pdMS_TO_TICKS(100));
    gpio_set_level(GPIO_NUM_13, 1);
    vTaskDelay(pdMS_TO_TICKS(50));
    spi_bus_config_t bus = {};
    bus.mosi_io_num = cmd;
    bus.miso_io_num = d0;
    bus.sclk_io_num = clk;
    bus.quadwp_io_num = -1;
    bus.quadhd_io_num = -1;
    bus.max_transfer_sz = 4096;
    ret = spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
        lastError = firstError = ret;
        ESP_LOGE(TAG, "No SPI bus for the card (%s)", esp_err_to_name(ret));
        return;
    }
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SPI2_HOST;
    host.max_freq_khz = SDMMC_FREQ_DEFAULT;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = GPIO_NUM_12;
    slot.host_id = SPI2_HOST;
    for (attempts = 1; attempts <= MAX_MOUNT_ATTEMPTS; attempts++) {
        ret = esp_vfs_fat_sdspi_mount(CardFs::UNDER, &host, &slot, &mount_config, &m_card);
        if (attempts == 1) firstError = ret;
        if (ret == ESP_OK) break;
        ESP_LOGW(TAG, "Mount attempt %d failed (%s)", attempts, esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(100 * attempts));
    }
#else
    ESP_LOGI(TAG, "Initializing SD card using SDMMC 1-bit mode");

    // Use SDMMC host
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT;   // Force 1-bit mode
    // 40 MHz: the card is switched to high speed (CMD6) and its SCR read back at it, or it
    // stays at 20 MHz if it has no high speed. A failed switch fails the mount, so the
    // later attempts below are at 20 MHz; and the disk layer drops to 20 MHz on an error
    // at 40, remembering the card (CardDisk::attach).
    host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;

    // Slot config
    sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
    slot_config.width = 1;  // 1-bit mode
    slot_config.clk = clk;
    slot_config.cmd = cmd;
    slot_config.d0  = d0;
    slot_config.d1  = GPIO_NUM_NC; // not used
    slot_config.d2  = GPIO_NUM_NC; // not used
    slot_config.d3  = GPIO_NUM_NC; // not used
    slot_config.gpio_cd = GPIO_NUM_NC;
    slot_config.gpio_wp = GPIO_NUM_NC;

    // Mount filesystem. After a reset the card may still be busy with a command
    // from before it, and the first attempt times out; a failed mount releases
    // the host, so each attempt starts from scratch
    for (attempts = 1; attempts <= MAX_MOUNT_ATTEMPTS; attempts++) {
        if (attempts == 3) host.max_freq_khz = SDMMC_FREQ_DEFAULT;   // two at 40 MHz failed
        ret = esp_vfs_fat_sdmmc_mount(CardFs::UNDER,
                                      &host,
                                      &slot_config,
                                      &mount_config,
                                      &m_card);
        if (attempts == 1) firstError = ret;
        if (ret == ESP_OK) break;
        ESP_LOGW(TAG, "Mount attempt %d failed (%s)", attempts, esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(100 * attempts));
    }
#endif
    lastError = ret;

    if (ret != ESP_OK) {
        attempts = MAX_MOUNT_ATTEMPTS;
        if (ret == ESP_FAIL) {
            ESP_LOGE(TAG, "Failed to mount filesystem. "
                          "Set format_if_mount_failed = true to format.");
        } else {
            ESP_LOGE(TAG, "Failed to initialize the card (%s). "
                          "Check pull-ups on CMD, CLK, D0.",
                     esp_err_to_name(ret));
        }
        return;
    }

    // Success — print card info
    sdmmc_card_print_info(stdout, m_card);
    // Every task sees the card through the layer at the mount point, which shares each
    // file's FatFS handle among its openers.
    if (!CardFs::mount(m_mount_point.c_str(), CARD_HANDLES, CARD_OPENS)) {
        esp_vfs_fat_sdcard_unmount(CardFs::UNDER, m_card);
        return;
    }
    CardFs::setDrive(ff_diskio_get_pdrv_card(m_card));
    // FatFS reaches the card through our disk layer, which counts its traffic.
    CardDisk::attach(ff_diskio_get_pdrv_card(m_card), m_card);
    mountedSuccesfully = true;
}

SDCard::~SDCard()
{
    // Unmount partition and release SDMMC; the unmount shuts the host down too, so a second
    // sdmmc_host_deinit only logs an error, which ESP-IDF 6 does.
    CardFs::unmount();
    esp_vfs_fat_sdcard_unmount(CardFs::UNDER, m_card);
    ESP_LOGI(TAG, "Card unmounted");
    mountedSuccesfully = false;
}
