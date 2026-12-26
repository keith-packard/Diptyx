#include "allocation.h"
#include <cmath>
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"
#include "esp_log.h"
#include "device.h"
#include "response.h"
#include "translation.h"
#include "localTime.h"
#include "frame.h"
#include <algorithm>
#include <time.h>
#include "wifi.h"
#include "menuHandler.h"
#include "reader.h"
#include "noteEditor.h"

const TimeZone TIME_ZONES[] = {
    {"Automatic", nullptr, ""},
    {"UTC", "UTC0", "UTC Etc/UTC"},
    {"US Pacific", "PST8PDT,M3.2.0,M11.1.0", "America/Los_Angeles US/Pacific America/Vancouver"},
    {"US Mountain", "MST7MDT,M3.2.0,M11.1.0", "America/Denver US/Mountain America/Edmonton"},
    {"Arizona", "MST7", "America/Phoenix US/Arizona"},
    {"US Central", "CST6CDT,M3.2.0,M11.1.0", "America/Chicago US/Central America/Winnipeg"},
    {"US Eastern", "EST5EDT,M3.2.0,M11.1.0", "America/New_York US/Eastern America/Toronto"},
    {"Alaska", "AKST9AKDT,M3.2.0,M11.1.0", "America/Anchorage US/Alaska"},
    {"Hawaii", "HST10", "Pacific/Honolulu US/Hawaii"},
    {"UK and Ireland", "GMT0BST,M3.5.0/1,M10.5.0", "Europe/London Europe/Dublin"},
    {"Central Europe", "CET-1CEST,M3.5.0,M10.5.0/3", "Europe/Paris Europe/Berlin Europe/Amsterdam Europe/Madrid Europe/Rome Europe/Stockholm"},
    {"Eastern Europe", "EET-2EEST,M3.5.0/3,M10.5.0/4", "Europe/Athens Europe/Helsinki Europe/Kiev Europe/Kyiv"},
    {"India", "IST-5:30", "Asia/Kolkata Asia/Calcutta"},
    {"China", "CST-8", "Asia/Shanghai Asia/Hong_Kong Asia/Taipei"},
    {"Japan", "JST-9", "Asia/Tokyo"},
    {"Australia Eastern", "AEST-10AEDT,M10.1.0,M4.1.0/3", "Australia/Sydney Australia/Melbourne"},
    {"New Zealand", "NZST-12NZDT,M9.5.0,M4.1.0/3", "Pacific/Auckland"},
};
const int TIME_ZONE_COUNT = sizeof TIME_ZONES / sizeof TIME_ZONES[0];

bool Device::clockSet()
{
    // A time restored after the device was off is stale by however long it was off.
    return Wifi::clockKnown();
}

bool Device::localTime(time_t t, struct tm &out)
{
    int zone = deviceSettings.timeZone > 0 && deviceSettings.timeZone < TIME_ZONE_COUNT ? deviceSettings.timeZone : 0;
    std::string rule = zone ? TIME_ZONES[zone].rule : Wifi::networkTimeZone();
    if (localTimeByRule(t, rule, out)) return true;
    gmtime_r(&t, &out);
    return false;
}

std::string Device::clockText()
{
    time_t now = time(nullptr);
    if (!clockSet()) return "";
    // Without a time zone, chosen or from the network, the time is not shown at all.
    struct tm when;
    if (!localTime(now, when)) return "";
    char text[24];
    strftime(text, sizeof text, "%I:%M %p", &when);
    return text[0] == '0' ? text + 1 : text;
}
#include "engravings.h"
#include <sys/stat.h>
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_timer.h"
#include "esp_pm.h"
#include "esp_littlefs.h"

static const char *TAG = "DEVICE_SETTINGS";


#define NO_OF_SAMPLES   32         

gpio_num_t button_pins[] = {
    PAGE_LEFT_BUTTON, ARROW_LEFT_BUTTON, MIDDLE_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, ARROW_RIGHT_BUTTON, PAGE_RIGHT_BUTTON
};


#if defined(DIPTYX_X3_HARDWARE)
#include "x3Io.h"
// A button's state: the X3's from its ladders (x3Io.h).
static bool pressed(gpio_num_t pin) { return X3Io::buttonDown(pin); }
#else
static bool pressed(gpio_num_t pin) { return !gpio_get_level(pin); }

// The battery's divided voltage, on ADC2 channel 2, read one sample at a time, and the
// calibration of its readings from the chip's eFuse (curve fitting, as ESP-IDF's legacy
// calibration also used on the ESP32-S3); null if the chip has none.
static adc_oneshot_unit_handle_t adc2 = nullptr;
static adc_cali_handle_t adc2Cali = nullptr;

typedef struct {
    float voltage;
    int percent;
} batt_table_t;

static const batt_table_t batt_table[] = {
    {4.20, 100},
    {4.10,  90},
    {3.95,  75},
    {3.85,  50},
    {3.70,  25},
    {3.55,  0},
};
#endif

std::string Device::savedLanguage()
{
    nvs_handle_t nvs;
    char tag[36] = "";
    size_t length = sizeof tag;
    if (nvs_open("device", NVS_READONLY, &nvs) != ESP_OK) return "";
    if (nvs_get_str(nvs, "language", tag, &length) != ESP_OK) tag[0] = 0;
    nvs_close(nvs);
    return tag;
}

void Device::saveLanguage(const std::string &tag)
{
    Memory::OutsidePools outside;   // NVS keeps what it makes (allocation.h)
    nvs_handle_t nvs;
    if (nvs_open("device", NVS_READWRITE, &nvs) != ESP_OK) return;
    nvs_set_str(nvs, "language", tag.substr(0, 35).c_str());
    nvs_commit(nvs);
    nvs_close(nvs);
}

void Device::saveSettings() {
    Memory::OutsidePools outside;   // NVS keeps what it makes (allocation.h)
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("device", NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE("Device", "Failed to open NVS: %s", esp_err_to_name(err));
        return;
    }

    // Build JSON
    cJSON *root = cJSON_CreateObject();

    // Render settings
    cJSON *render = cJSON_CreateObject();
    cJSON_AddNumberToObject(render, "spacingUnits", SPACING_UNITS);
    cJSON_AddNumberToObject(render, "marginsHorizontal", spacingToJSON(renderSettings.marginsHorizontal));
    cJSON_AddNumberToObject(render, "marginsVertical", spacingToJSON(renderSettings.marginsVertical));
    cJSON_AddNumberToObject(render, "fontSize", renderSettings.fontSize);
    cJSON_AddNumberToObject(render, "fontBold", renderSettings.fontBold);
    cJSON_AddNumberToObject(render, "fontUsage", renderSettings.fontUsage);
    cJSON_AddNumberToObject(render, "hyphenation", renderSettings.hyphenation);
    cJSON_AddNumberToObject(render, "chapterStart", renderSettings.chapterStart);
    cJSON_AddNumberToObject(render, "fontPoints", renderSettings.fontPoints);
    cJSON_AddNumberToObject(render, "lineHeight", spacingToJSON(renderSettings.lineHeight));
    cJSON_AddNumberToObject(render, "paragraphSpace", spacingToJSON(renderSettings.paragraphSpacing));
    cJSON_AddNumberToObject(render, "paragraphIndent", spacingToJSON(renderSettings.paragraphIndent));
    cJSON_AddStringToObject(render, "fontName", renderer->fontHandler.families[renderSettings.fontFamily].name.c_str());
    cJSON_AddItemToObject(root, "renderSettings", render);

    // Device settings
    cJSON *device = cJSON_CreateObject();
    cJSON_AddNumberToObject(device, "displayRefresh", deviceSettings.displayRefresh);
    cJSON_AddNumberToObject(device, "buzzerEnabled", deviceSettings.buzzerEnabled);
    cJSON_AddNumberToObject(device, "buzzerIntensity", deviceSettings.buzzerIntensity);
    cJSON_AddNumberToObject(device, "nightMode", deviceSettings.nightMode);
    cJSON_AddNumberToObject(device, "displayBattery", deviceSettings.displayBattery);
    cJSON_AddNumberToObject(device, "standbyTimeout", deviceSettings.standbyTimeout);
    cJSON_AddNumberToObject(device, "standbyScreen", deviceSettings.standbyScreen);
    cJSON_AddNumberToObject(device, "sunlightMode", deviceSettings.sunlightMode);
    cJSON_AddNumberToObject(device, "showPagePercentage", deviceSettings.showPagePercentage);
    cJSON_AddNumberToObject(device, "storeDataOnSD", deviceSettings.storeDataOnSD);
    cJSON_AddNumberToObject(device, "smartImageDetect", deviceSettings.smartImageDetect);
    cJSON_AddNumberToObject(device, "standbyShutdown", deviceSettings.standbyShutdown);
    cJSON_AddNumberToObject(device, "timeZone", deviceSettings.timeZone);
    cJSON_AddNumberToObject(device, "sunlightFullRefresh", deviceSettings.sunlightFullRefresh);
    cJSON_AddNumberToObject(device, "menuPixels", deviceSettings.menuPixels);
    auto &families = renderer->fontHandler.families;
    bool chosen = deviceSettings.menuFont >= 0 && deviceSettings.menuFont < (int)families.size();
    cJSON_AddStringToObject(device, "menuFont", chosen ? families[deviceSettings.menuFont].name.c_str() : "");
    cJSON_AddNumberToObject(device, "repeatDelay", deviceSettings.repeatDelay);
    cJSON_AddNumberToObject(device, "repeatInterval", deviceSettings.repeatInterval);
    cJSON_AddNumberToObject(device, "bluetooth", deviceSettings.bluetooth);
    cJSON_AddNumberToObject(device, "bluetoothIdle", deviceSettings.bluetoothIdle);
    cJSON_AddNumberToObject(device, "vcomLeft", deviceSettings.vcomLeft);
    cJSON_AddNumberToObject(device, "vcomRight", deviceSettings.vcomRight);
    cJSON_AddNumberToObject(device, "doubleTapPageMs", deviceSettings.doubleTapMs);
    cJSON_AddNumberToObject(device, "doubleTapJoystickMs", deviceSettings.doubleTapJoystickMs);
    cJSON_AddNumberToObject(device, "bookSortingMethod", static_cast<int> (deviceSettings.bookSortingMethod));
    cJSON_AddNumberToObject(device, "bookOrder", static_cast<int> (deviceSettings.bookOrder));
    cJSON_AddItemToObject(root, "deviceSettings", device);

    // The panel tuning: only what differs from the firmware's defaults, so an untuned device
    // follows the defaults of firmware to come.
    cJSON *panel = cJSON_CreateObject();
    for (const auto &setting : renderer->epd.panelSettings())
        if (*setting.value != setting.byDefault) cJSON_AddNumberToObject(panel, setting.name, *setting.value);
    cJSON_AddItemToObject(root, "panel", panel);

    

    char *jsonStr = cJSON_PrintUnformatted(root);
    if (jsonStr) {
        ESP_LOGI("Device", "Saving settings: %s", jsonStr);
        ESP_ERROR_CHECK(nvs_set_blob(nvs, "settings", jsonStr, strlen(jsonStr)));
        cJSON_free(jsonStr);
    }

    cJSON_Delete(root);
    nvs_commit(nvs);
    nvs_close(nvs);
}

void Device::loadSettings() {
    // Without settings, start with the built-in font, which every device has. The namespace
    // can be there without them, holding the language or another setting saved on its own.
    auto defaults = [&] {
        renderSettings.fontPoints = boardPixels(16);
        renderSettings.fontFamily = renderer->fontHandler.familyIndex(FontHandler::BUILTIN_FAMILY);
    };
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("device", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW("Device", "No settings found in NVS, using defaults");
        defaults();
        return;
    }

    size_t len = 0;
    if (nvs_get_blob(nvs, "settings", NULL, &len) != ESP_OK || len == 0) {
        ESP_LOGW("Device", "Settings blob missing, using defaults");
        nvs_close(nvs);
        defaults();
        return;
    }

    std::vector<char> buffer(len + 1, 0);
    if (nvs_get_blob(nvs, "settings", buffer.data(), &len) == ESP_OK) {
        ESP_LOGI("Device", "Loaded settings JSON: %s", buffer.data());
        cJSON *root = cJSON_Parse(buffer.data());
        auto unwind_root = Memory::onUnwind([&] { if (root) cJSON_Delete(root); });
        if (root) {
            cJSON *j;

            // Render settings
            cJSON *render = cJSON_GetObjectItem(root, "renderSettings");
            if (render && cJSON_IsObject(render)) {
                bool spacing = (j = cJSON_GetObjectItem(render, "spacingUnits")) && cJSON_IsNumber(j) && j->valueint == SPACING_UNITS;
                if (spacing && (j = cJSON_GetObjectItem(render, "marginsHorizontal")) && cJSON_IsNumber(j))
                    renderSettings.marginsHorizontal = spacingFromJSON(j->valuedouble);
                if (spacing && (j = cJSON_GetObjectItem(render, "marginsVertical")) && cJSON_IsNumber(j))
                    renderSettings.marginsVertical = spacingFromJSON(j->valuedouble);
                if ((j = cJSON_GetObjectItem(render, "fontSize")) && cJSON_IsNumber(j))
                    renderSettings.fontSize = j->valueint;
                if ((j = cJSON_GetObjectItem(render, "fontBold")) && cJSON_IsNumber(j))
                    renderSettings.fontBold = j->valueint;
                if ((j = cJSON_GetObjectItem(render, "fontUsage")) && cJSON_IsNumber(j))
                    renderSettings.fontUsage = j->valueint;
                if ((j = cJSON_GetObjectItem(render, "hyphenation")) && cJSON_IsNumber(j))
                    renderSettings.hyphenation = j->valueint;
                if ((j = cJSON_GetObjectItem(render, "chapterStart")) && cJSON_IsNumber(j))
                    renderSettings.chapterStart = j->valueint;
                if ((j = cJSON_GetObjectItem(render, "fontPoints")) && cJSON_IsNumber(j))
                    renderSettings.fontPoints = j->valueint;
                // Line spacing added a fraction of a line to the font's; it becomes the line height
                // nearest that ("None", 1, is "As book").
                if (spacing && (j = cJSON_GetObjectItem(render, "lineHeight")) && cJSON_IsNumber(j))
                    renderSettings.lineHeight = nearestLineHeight(spacingFromJSON(j->valuedouble));
                else if (spacing && (j = cJSON_GetObjectItem(render, "lineSpacing")) && cJSON_IsNumber(j) && j->valuedouble > 0)
                    renderSettings.lineHeight = nearestLineHeight(SPACING_ONE + spacingFromJSON(j->valuedouble));
                // Before "As book" was offered, paragraphs' CSS margins were always replaced and "None"
                // was the default, so a saved "None" (the older key) becomes "As book".
                if (spacing && (j = cJSON_GetObjectItem(render, "paragraphSpace")) && cJSON_IsNumber(j))
                    renderSettings.paragraphSpacing = spacingFromJSON(j->valuedouble);
                else if (spacing && (j = cJSON_GetObjectItem(render, "paragraphSpacing")) && cJSON_IsNumber(j) && j->valuedouble > 0)
                    renderSettings.paragraphSpacing = spacingFromJSON(j->valuedouble);
                if (spacing && (j = cJSON_GetObjectItem(render, "paragraphIndent")) && cJSON_IsNumber(j))
                    renderSettings.paragraphIndent = spacingFromJSON(j->valuedouble);
                if ((j = cJSON_GetObjectItem(render, "fontName")) && cJSON_IsString(j))
                {
                    std::string fontName = j->valuestring;
                    renderSettings.fontFamily = renderer->fontHandler.familyIndex(fontName);
                    
                }

            }

            // Device settings
            cJSON *device = cJSON_GetObjectItem(root, "deviceSettings");
            if (device && cJSON_IsObject(device)) {
                if ((j = cJSON_GetObjectItem(device, "displayRefresh")) && cJSON_IsNumber(j))
                    deviceSettings.displayRefresh = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "buzzerEnabled")) && cJSON_IsNumber(j))
                    deviceSettings.buzzerEnabled = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "buzzerIntensity")) && cJSON_IsNumber(j))
                    deviceSettings.buzzerIntensity = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "nightMode")) && cJSON_IsNumber(j))
                    deviceSettings.nightMode = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "displayBattery")) && cJSON_IsNumber(j))
                    deviceSettings.displayBattery = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "standbyTimeout")) && cJSON_IsNumber(j))
                    deviceSettings.standbyTimeout= j->valueint;
                if ((j = cJSON_GetObjectItem(device, "standbyScreen")) && cJSON_IsNumber(j))
                    deviceSettings.standbyScreen = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "sunlightMode")) && cJSON_IsNumber(j))
                    deviceSettings.sunlightMode = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "showPagePercentage")) && cJSON_IsNumber(j))
                    deviceSettings.showPagePercentage = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "storeDataOnSD")) && cJSON_IsNumber(j))
                    deviceSettings.storeDataOnSD = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "smartImageDetect")) && cJSON_IsNumber(j))
                    deviceSettings.smartImageDetect = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "standbyShutdown")) && cJSON_IsNumber(j))
                    deviceSettings.standbyShutdown = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "timeZone")) && cJSON_IsNumber(j))
                    deviceSettings.timeZone = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "sunlightFullRefresh")) && cJSON_IsNumber(j))
                    deviceSettings.sunlightFullRefresh = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "menuPixels")) && cJSON_IsNumber(j))
                    deviceSettings.menuPixels = j->valueint;
                else if ((j = cJSON_GetObjectItem(device, "menuTextSize")) && cJSON_IsNumber(j)) // the older setting, in points
                    deviceSettings.menuPixels = lround(j->valueint * FontHandler::PANEL_DPI / 72);
                if ((j = cJSON_GetObjectItem(device, "menuFont")) && cJSON_IsString(j))
                {
                    deviceSettings.menuFont = -1;
                    auto &families = renderer->fontHandler.families;
                    for (int i = 0; i < (int)families.size(); i++)
                        if (families[i].name == j->valuestring) deviceSettings.menuFont = i;
                }
                if ((j = cJSON_GetObjectItem(device, "repeatDelay")) && cJSON_IsNumber(j))
                    deviceSettings.repeatDelay = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "repeatInterval")) && cJSON_IsNumber(j))
                    deviceSettings.repeatInterval = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "bluetooth")) && cJSON_IsNumber(j))
                    deviceSettings.bluetooth = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "bluetoothIdle")) && cJSON_IsNumber(j))
                    deviceSettings.bluetoothIdle = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "vcomLeft")) && cJSON_IsNumber(j))
                    deviceSettings.vcomLeft = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "vcomRight")) && cJSON_IsNumber(j))
                    deviceSettings.vcomRight = j->valueint;
                // "doubleTap" was on or off, at a fixed 350 ms, before the time could be chosen;
                // "doubleTapMs" one time for every button, before the page buttons' and the
                // joystick's were set apart: off stays off for both, any time takes their own.
                if ((j = cJSON_GetObjectItem(device, "doubleTapPageMs")) && cJSON_IsNumber(j))
                    deviceSettings.doubleTapMs = j->valueint;
                else if ((j = cJSON_GetObjectItem(device, "doubleTapMs")) && cJSON_IsNumber(j) && j->valueint == 0)
                    deviceSettings.doubleTapMs = deviceSettings.doubleTapJoystickMs = 0;
                else if ((j = cJSON_GetObjectItem(device, "doubleTap")) && cJSON_IsNumber(j) && j->valueint == 0)
                    deviceSettings.doubleTapMs = deviceSettings.doubleTapJoystickMs = 0;
                if ((j = cJSON_GetObjectItem(device, "doubleTapJoystickMs")) && cJSON_IsNumber(j))
                    deviceSettings.doubleTapJoystickMs = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "bookSortingMethod")) && cJSON_IsNumber(j))
                    deviceSettings.bookSortingMethod = static_cast<BookSortingMethod> (j->valueint);
                if ((j = cJSON_GetObjectItem(device, "bookOrder")) && cJSON_IsNumber(j) && j->valueint >= 0 &&
                    j->valueint <= static_cast<int>(BookOrder::Series))
                    deviceSettings.bookOrder = static_cast<BookOrder> (j->valueint);
                }

            cJSON *panel = cJSON_GetObjectItem(root, "panel");
            for (const auto &setting : renderer->epd.panelSettings()) {
                cJSON *j = panel ? cJSON_GetObjectItem(panel, setting.name) : nullptr;
                if (j && cJSON_IsNumber(j) && j->valueint >= setting.low && j->valueint <= setting.high)
                    *setting.value = j->valueint;
            }

            Memory::released(root, cJSON_Delete);
        } else {
            ESP_LOGW("Device", "Failed to parse settings JSON, using defaults");
        }
    }

    nvs_close(nvs);
}

void Device::applyMenuFont()
{
    auto &families = renderer->fontHandler.families;
    // Without a Menu font setting, the menus are in the book's family (board.h).
    if (!BOARD_MENU_FONT) deviceSettings.menuFont = renderSettings.fontFamily;
    if (deviceSettings.menuFont < 0 || deviceSettings.menuFont >= (int)families.size())
        deviceSettings.menuFont = renderer->fontHandler.familyIndex(""); // Vera Sans
    renderer->fontHandler.setUiFamily(families[deviceSettings.menuFont].name);
}

bool Device::rescanFonts()
{
    FontHandler &fonts = renderer->fontHandler;
    auto name = [&fonts](int family) {
        return family >= 0 && family < (int)fonts.families.size() ? fonts.families[family].name : std::string();
    };
    std::string book = name(renderSettings.fontFamily), menu = name(deviceSettings.menuFont);
    fonts.indexFonts();
    // A family that is gone falls back to Vera Sans, as at startup.
    renderSettings.fontFamily = fonts.familyIndex(book);
    deviceSettings.menuFont = fonts.familyIndex(menu);
    bool bookKept = name(renderSettings.fontFamily) == book, menuKept = name(deviceSettings.menuFont) == menu;
    applyMenuFont();
    loadFont();
    if (!bookKept || !menuKept) saveSettings();
    return !menuKept;
}

void Device::loadFont()
{
    // Load the saved size, or the family's nearest one. Sizes are pixels per em, and bitmap
    // fonts converted from YAFF do not match the point sizes that older firmware saved.
    auto &families = renderer->fontHandler.families;
    if(renderSettings.fontFamily < 0 || renderSettings.fontFamily >= (int)families.size()) renderSettings.fontFamily = renderer->fontHandler.familyIndex("");
    renderer->fontHandler.loadFont(renderSettings.fontFamily, renderSettings.fontPoints);
    renderSettings.fontPoints = renderer->fontHandler.currentFont.pixels;
    if (!BOARD_MENU_FONT && deviceSettings.menuFont != renderSettings.fontFamily) applyMenuFont();
}

#if defined(DIPTYX_X3_HARDWARE)
// The X3's fuel gauge says the charge itself.
void Device::initADC()
{
    X3Io::begin();
}

float Device::getBatteryVoltage()
{
    float volts = X3Io::batteryVolts();
    lastVolts = volts;
    lastVoltsAt = esp_timer_get_time();
    if (!X3Io::externalPower()) {
        lastBatteryVolts = volts;
        lastBatteryVoltsAt = lastVoltsAt;
    }
    return volts;
}

int Device::getBatteryPercentage()
{
    getBatteryVoltage();
    int percent = X3Io::batteryPercent();
    return percent < 0 ? 0 : percent;
}
#else
void Device::initADC()
{
    adc_oneshot_unit_init_cfg_t unit = {};
    unit.unit_id = ADC_UNIT_2;
    unit.ulp_mode = ADC_ULP_MODE_DISABLE;
    if (adc_oneshot_new_unit(&unit, &adc2) != ESP_OK) {
        adc2 = nullptr;
        return;
    }
    adc_oneshot_chan_cfg_t channel = {};
    channel.atten = ADC_ATTEN_DB_12;
    channel.bitwidth = ADC_BITWIDTH_12;
    adc_oneshot_config_channel(adc2, ADC_CHANNEL_2, &channel);
    adc_cali_curve_fitting_config_t calibration = {};
    calibration.unit_id = ADC_UNIT_2;
    calibration.chan = ADC_CHANNEL_2;
    calibration.atten = ADC_ATTEN_DB_12;
    calibration.bitwidth = ADC_BITWIDTH_12;
    if (adc_cali_create_scheme_curve_fitting(&calibration, &adc2Cali) != ESP_OK) adc2Cali = nullptr;
}

float Device::getBatteryVoltage()
{
    int raw = 0;
    int sum = 0;

    gpio_hold_dis(B_SENSE_CTRL);
    gpio_set_level(B_SENSE_CTRL, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
    // Take multiple samples
    for (int i = 0; i < NO_OF_SAMPLES; i++) {
        int val;
        if (adc2 && adc_oneshot_read(adc2, ADC_CHANNEL_2, &val) == ESP_OK) {
            sum += val;
        }
    }
    raw = sum / NO_OF_SAMPLES;

    // Convert raw reading to voltage (mV at ADC pin); uncalibrated, the nominal full scale
    // at 12 dB, about 3.1 V.
    int voltage_mv = raw * 3100 / 4095;
    if (adc2Cali) adc_cali_raw_to_voltage(adc2Cali, raw, &voltage_mv);

    // Scale up for divider (100k / 100k = ×2)
    gpio_set_level(B_SENSE_CTRL, 0);
    gpio_hold_en(B_SENSE_CTRL);
    float volts = (voltage_mv / 1000.0f) * 2.0f;
    lastVolts = volts;
    lastVoltsAt = esp_timer_get_time();
    if (!gpio_get_level(GPIO_NUM_16)) {   // no USB power
        lastBatteryVolts = volts;
        lastBatteryVoltsAt = lastVoltsAt;
    }
    return volts;
}

int Device::getBatteryPercentage()
{
    float vbat = this->getInstance().getBatteryVoltage();
    if (vbat >= batt_table[0].voltage) return batt_table[0].percent; // interpolating above the table would exceed 100%
    for (int i = 0; i < sizeof(batt_table)/sizeof(batt_table[0]) - 1; i++) {
        if (vbat >= batt_table[i+1].voltage) {
            float v1 = batt_table[i].voltage;
            float v2 = batt_table[i+1].voltage;
            int p1 = batt_table[i].percent;
            int p2 = batt_table[i+1].percent;

            // linear interpolation
            return p1 + (int)((vbat - v1) * (p2 - p1) / (v2 - v1));
        }
    }
    return 0; // below lowest entry
}
#endif

// The buttons interrupt rather than being polled. Light sleep wakes only on a level, and a
// pin's wakeup level is its interrupt's type, so each pin interrupts on the level opposite to
// where it rests: low while up, high while held. The interrupt disables itself and wakes the
// input task, which reads the buttons until they have settled (pollButtons: a change within
// 25 ms of a button's last is contact bounce), then arms each pin for the other level. While
// no button changes, nothing runs.
static TaskHandle_t inputTask = nullptr;
// From a button's interrupt until the input task has armed the buttons again: the main loop
// stays awake meanwhile, as light sleep would stop the input task with a change unread.
static volatile bool inputSettling = false;

#if !defined(DIPTYX_X3_HARDWARE)   // the X3's buttons are on ladders, read by polling
static void IRAM_ATTR buttonInterrupt(void *pin)
{
    inputSettling = true;
    gpio_intr_disable((gpio_num_t)(intptr_t)pin);
    BaseType_t woken = pdFALSE;
    if (inputTask) vTaskNotifyGiveFromISR(inputTask, &woken);
    portYIELD_FROM_ISR(woken);
}

// Each pin waits for the level opposite to where the input task last took it to be, not
// where it is: a button let go between the task's last reading and this would otherwise wait
// for its next press, its release never queued, and repeat for good. If a pin has moved on
// already, its interrupt comes at once, and the task reads it again.
static void armButtons()
{
    Device &device = Device::getInstance();
    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_num_t pin = button_pins[i];
        gpio_int_type_t type = device.buttonDown[pin] ? GPIO_INTR_HIGH_LEVEL : GPIO_INTR_LOW_LEVEL;
        gpio_set_intr_type(pin, type);
        gpio_wakeup_enable(pin, type);
        gpio_intr_enable(pin);
    }
}
#endif

static void inputTaskMainBody(void * a0);
// A task, so nothing may be thrown back into FreeRTOS, nor may it return.
static void inputTaskMain(void * a0) noexcept
{
    Memory::guarded("input", [&] { inputTaskMainBody(a0); });
    vTaskDelete(nullptr);   // a task may not return, even when its work threw
}

#if defined(DIPTYX_X3_HARDWARE)
// The X3's ladders are read every 10 ms: a press is a voltage, which no interrupt follows.
static void inputTaskMainBody(void *)
{
    Device &device = Device::getInstance();
    while (true) {
        X3Io::readButtons();
        device.pollButtons();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}
#else
static void inputTaskMainBody(void * a0)
{
    Device &device = Device::getInstance();
    // Awake while a change settles: light sleep would stop the debouncing delays.
    esp_pm_lock_handle_t settlingLock;
    esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "input", &settlingLock);
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        esp_pm_lock_acquire(settlingLock);
        // Read until every button is where it was last taken to be and no change is recent.
        while (true) {
            device.pollButtons();
            bool settling = false;
            int64_t now = esp_timer_get_time();
            for (int i = 0; i < NUM_BUTTONS; i++) {
                gpio_num_t pin = button_pins[i];
                settling |= pressed(pin) != device.buttonDown[pin] || now - device.buttonEdgeAt[pin] < 30000;
            }
            if (!settling) break;
            vTaskDelay(pdMS_TO_TICKS(5));
        }
        armButtons();
        inputSettling = false;
        esp_pm_lock_release(settlingLock);
    }
}
#endif

void Device::rearmButtons()
{
    if (!inputTask) return;
    inputSettling = true;
    xTaskNotifyGive(inputTask);
}

bool Device::inputSettlingNow()
{
    return inputSettling;
}

// The main loop waits on this between passes, given as input arrives.
static SemaphoreHandle_t inputArrived()
{
    static SemaphoreHandle_t semaphore = xSemaphoreCreateBinary();
    return semaphore;
}

// The power button (GPIO42) wakes the main loop too, which acts on it; it is no button of the
// input events. USB power's pin (GPIO16) is TinyUSB's to watch (vbus_monitor_io), whose own
// interrupt handler another would replace, leaving USB never connecting: USB power arriving
// wakes the chip from light sleep (USB_POWER_TRIGGER), and leaving resets TinyUSB's drivers,
// whose 9P reset wakes the loop. The X3's input task wakes it instead.
#if !defined(DIPTYX_X3_HARDWARE)
static void IRAM_ATTR wakeInterrupt(void *)
{
    BaseType_t woken = pdFALSE;
    xSemaphoreGiveFromISR(inputArrived(), &woken);
    portYIELD_FROM_ISR(woken);
}
#endif

void Device::waitForInput(int64_t microseconds)
{
    TickType_t ticks = microseconds < 0 ? portMAX_DELAY : pdMS_TO_TICKS(microseconds / 1000);
    xSemaphoreTake(inputArrived(), ticks ? ticks : 1);
}

void Device::wake()
{
    xSemaphoreGive(inputArrived());
}

#if defined(DIPTYX_X3_HARDWARE)
void Device::configureButtons()
{
    if (inputTask) return;
    inputArrived();
    xTaskCreate(inputTaskMain, "input", 3072, NULL, 5, &inputTask);
}
#else
void Device::configureButtons()
{
    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_config_t io_conf = {
            .pin_bit_mask = 1ULL << button_pins[i],
            .mode = GPIO_MODE_INPUT,
            .pull_up_en = GPIO_PULLUP_ENABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE
        };
        gpio_config(&io_conf);
    }
    // Interrupts once the pull-ups hold the pins, which float before.
    if (inputTask) return;
    gpio_install_isr_service(0);
    for (int i = 0; i < NUM_BUTTONS; i++) gpio_isr_handler_add(button_pins[i], buttonInterrupt, (void *)(intptr_t)button_pins[i]);
    inputArrived();   // made before any interrupt gives it
    gpio_set_intr_type(GPIO_NUM_42, GPIO_INTR_ANYEDGE);
    gpio_isr_handler_add(GPIO_NUM_42, wakeInterrupt, nullptr);
    gpio_intr_enable(GPIO_NUM_42);
    xTaskCreatePinnedToCore(inputTaskMain, "input", 3072, NULL, 5, &inputTask, 0);
    xTaskNotifyGive(inputTask);   // where the buttons are now, and their interrupts armed
}
#endif

void Device::waitForDisplays()
{
    Device &device = getInstance();
    if (device.renderer) device.renderer->epd.waitForRefresh();
}

void Device::clearButtonLatches()
{
    //ESP_LOGI("Device", "Clearing all latches");
    for (int i = 0; i < NUM_BUTTONS; i++) {
        buttonLatchedStates[button_pins[i]]=false;
    }
}

void Device::monitorDoubleTap(int buttonPin)
{
    monitoringDoubleTap = true;
    doubleTapPin = buttonPin;
    doubleTapDetected = false;
    // The window runs from when the first press went down, not from when it was acted on.
    doubleTapStart = buttonPin >= 0 && buttonPin < 7 && pressedAt[buttonPin] ? pressedAt[buttonPin] : esp_timer_get_time();
    //ESP_LOGI("Device", "activated double tap at: %d: ", doubleTapStart);
}

void Device::clearDoubleTap()
{
    monitoringDoubleTap = false;
    doubleTapDetected = false;
    pageKey = false;
    //ESP_LOGI("Device", "stopped doubletap");
}

// Read the buttons, queueing each change, then latch the next press if one is due. Only the
// input task reads the buttons; a change within 25 ms of the button's last is contact bounce.
void Device::pollButtons()
{
    int64_t now = esp_timer_get_time();
    // The first reading is where the buttons are, not a change: a button held at power on
    // chooses a boot mode rather than pressing.
    static bool started = false;
    for (int i = 0; i < NUM_BUTTONS && !started; i++) buttonDown[button_pins[i]] = pressed(button_pins[i]);
    started = true;
    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_num_t pin = button_pins[i];
        bool down = pressed(pin);
        if (down != buttonDown[pin] && now - buttonEdgeAt[pin] >= 25000) {
            buttonDown[pin] = down;
            buttonEdgeAt[pin] = now;
            queueButton(pin, down, false, now);
        }
        buttonStates[pin] = buttonDown[pin] || heldByKey[pin];
    }
}

uint32_t Device::queueButton(gpio_num_t pin, bool down, bool jump, int64_t time)
{
    if (pin < 0 || pin >= 7) return 0;
    bool dropped = false;
    uint32_t number;
    taskENTER_CRITICAL(&buttonEventLock);
    if (buttonEventCount == BUTTON_EVENTS) {
        buttonEventHead = (buttonEventHead + 1) % BUTTON_EVENTS;
        buttonEventCount--;
        dropped = true;
    }
    number = buttonEventNumber++;
    buttonEvents[(buttonEventHead + buttonEventCount) % BUTTON_EVENTS] =
        {number, time ? time : esp_timer_get_time(), (uint8_t)pin, down, jump, false, 0, 0, 0};
    buttonEventCount++;
    taskEXIT_CRITICAL(&buttonEventLock);
    if (dropped) ESP_LOGW("Device", "button events full: the oldest dropped");
    wake();
    return number;
}

bool Device::takeQueuedPress(gpio_num_t pin)
{
    bool found = false;
    taskENTER_CRITICAL(&buttonEventLock);
    for (int k = 0; k < buttonEventCount && !found; k++) {
        ButtonEvent &e = buttonEvents[(buttonEventHead + k) % BUTTON_EVENTS];
        if (!e.key && e.pin == pin && e.down) {
            // Taken, it is acted on: its "ready" carries its number.
            lastPress = e.number;
            pressesTaken++;
            // Close the gap it leaves, keeping the others in order.
            for (int j = k; j + 1 < buttonEventCount; j++)
                buttonEvents[(buttonEventHead + j) % BUTTON_EVENTS] = buttonEvents[(buttonEventHead + j + 1) % BUTTON_EVENTS];
            buttonEventCount--;
            found = true;
        }
    }
    taskEXIT_CRITICAL(&buttonEventLock);
    return found;
}

void Device::drawOwedNow()
{
    drawOwed = false;
    if (menuHandler) {
        if (state == State::Menu) menuHandler->drawOwed();
        else menuHandler->owed = MenuHandler::Owed::None;
    }
    if (reader) reader->drawOwed();   // only while reading
#if BOARD_NOTES
    NoteEditor::instance().drawOwed();   // only while the note is open
#endif
}

void Device::dropOwedDraws()
{
    drawOwed = false;
    if (menuHandler) menuHandler->owed = MenuHandler::Owed::None;
    if (reader) reader->dropOwed();
#if BOARD_NOTES
    NoteEditor::instance().dropOwed();
#endif
}

bool Device::pressWaiting()
{
    for (int i = 0; i < NUM_BUTTONS; i++)
        if (buttonLatchedStates[button_pins[i]]) return true;
    bool waiting = false;
    taskENTER_CRITICAL(&buttonEventLock);
    for (int k = 0; k < buttonEventCount && !waiting; k++)
        waiting = buttonEvents[(buttonEventHead + k) % BUTTON_EVENTS].down;
    taskEXIT_CRITICAL(&buttonEventLock);
    return waiting;
}

void Device::clearQueuedButtons()
{
    taskENTER_CRITICAL(&buttonEventLock);
    buttonEventCount = 0;
    taskEXIT_CRITICAL(&buttonEventLock);
}

// The next queued press is latched once the press before it has been taken (no latch is set)
// and presses are not held back. A second press of the button that set monitorDoubleTap,
// within the chosen time of the first (Device settings' double press: 1/4, 1/3, or 1/2 s), is
// a double press, timed by when each happened, not by when it is acted on. On this device,
// deliberate double presses came 90 to 340 ms apart and the quickest single steps 390 ms, so
// at 1/2 s quick single steps count as double presses.

uint32_t Device::queueKey(uint16_t page, uint16_t usage, uint8_t modifiers, bool down)
{
    bool dropped = false;
    uint32_t number;
    taskENTER_CRITICAL(&buttonEventLock);
    if (buttonEventCount == BUTTON_EVENTS) {
        buttonEventHead = (buttonEventHead + 1) % BUTTON_EVENTS;
        buttonEventCount--;
        dropped = true;
    }
    number = buttonEventNumber++;
    buttonEvents[(buttonEventHead + buttonEventCount) % BUTTON_EVENTS] =
        {number, esp_timer_get_time(), 0, down, false, true, page, usage, modifiers};
    buttonEventCount++;
    taskEXIT_CRITICAL(&buttonEventLock);
    if (dropped) ESP_LOGW("Device", "input events full: the oldest dropped");
    wake();
    return number;
}

uint32_t Device::queueText(uint32_t character)
{
    bool dropped = false;
    uint32_t number;
    taskENTER_CRITICAL(&buttonEventLock);
    if (buttonEventCount == BUTTON_EVENTS) {
        buttonEventHead = (buttonEventHead + 1) % BUTTON_EVENTS;
        buttonEventCount--;
        dropped = true;
    }
    number = buttonEventNumber++;
    ButtonEvent e = {number, esp_timer_get_time(), 0, true, false, true, 0, 0, 0};
    e.text = true;
    e.character = character;
    buttonEvents[(buttonEventHead + buttonEventCount) % BUTTON_EVENTS] = e;
    buttonEventCount++;
    taskEXIT_CRITICAL(&buttonEventLock);
    if (dropped) ESP_LOGW("Device", "input events full: the oldest dropped");
    wake();
    return number;
}

void Device::latchQueued()
{
    if (esp_timer_get_time() <= latchTimeOut) return;
    while (true) {
        ButtonEvent e;
        bool got = false;
        taskENTER_CRITICAL(&buttonEventLock);
        bool latched = false;
        for (int i = 0; i < NUM_BUTTONS; i++) latched |= buttonLatchedStates[button_pins[i]] != 0;
        if (!latched && buttonEventCount > 0) {
            e = buttonEvents[buttonEventHead];
            buttonEventHead = (buttonEventHead + 1) % BUTTON_EVENTS;
            buttonEventCount--;
            got = true;
        }
        taskEXIT_CRITICAL(&buttonEventLock);
        if (!got) return;
        if (e.key) {
            if (keyDispatcher && keyDispatcher(e)) return;
            continue;
        }
        if (!e.down) continue;
        latchPress((gpio_num_t)e.pin, e.jump, e.number, e.time);
        return;
    }
}

int Device::DeviceSettings::doubleTapWindow(int pin) const
{
    return pin == PAGE_LEFT_BUTTON || pin == PAGE_RIGHT_BUTTON ? doubleTapMs : doubleTapJoystickMs;
}

void Device::latchPress(gpio_num_t pin, bool jump, uint32_t number, int64_t time)
{
    if (jump) {
        doubleTapDetected = true;
        pageKey = true;
    }
    else if (monitoringDoubleTap && pin == doubleTapPin && deviceSettings.doubleTapWindow(pin) > 0 &&
             time - doubleTapStart < (int64_t)deviceSettings.doubleTapWindow(pin) * 1000)
        doubleTapDetected = true;
    pressedAt[pin] = time;
    buttonLatchedStates[pin] = true;
    lastPress = number;
    pressesTaken++;
    Response::latched(number, time);
    ESP_LOGI("Device", "Button press %u: %d, %lld ms ago%s", (unsigned)number, pin,
             (long long)((esp_timer_get_time() - time) / 1000), doubleTapDetected ? ", a double press" : "");
    buzz();
}


bool Device::buttonFires(gpio_num_t pin)
{
    longList = false; // until the action says what it moves through
    if (buttonLatchedStates[pin]) {
        buttonRepeats[pin] = 0;
        buttonPending[pin] = true;
        actionSteps = 1;
        return true;
    }
    if (!buttonStates[pin] || deviceSettings.repeatDelay <= 0 || buttonDoneAt[pin] == 0) return false;
    // A repeat waits for the panels to show the last step, so each starts from what is seen
    // and letting go stops where the panels stopped: updates are asynchronous, and one still
    // drawing when the next step was taken showed a step after the button was released.
    if (renderer && renderer->epd.updating()) return false;
    int64_t now = esp_timer_get_time();
    if (buttonRepeats[pin] == 0 ? now - buttonDoneAt[pin] < deviceSettings.repeatDelay * 1000LL
                                : now - buttonStartAt[pin] < deviceSettings.repeatInterval * 1000LL) return false;
    actionSteps = REPEAT_STEPS;
    buttonRepeats[pin]++;
    buttonStartAt[pin] = now;
    buttonPending[pin] = true;
    return true;
}

bool Device::repeatUnfinished()
{
    for (int i = 0; i < NUM_BUTTONS; i++)
        if (buttonRepeats[button_pins[i]] > 0) return true;
    return false;
}

void Device::restartRepeatTiming()
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < NUM_BUTTONS; i++)
        if (buttonStates[button_pins[i]] && buttonRepeats[button_pins[i]] > 0) buttonStartAt[button_pins[i]] = now;
}

bool Device::buttonHeld()
{
    for (int i = 0; i < NUM_BUTTONS; i++)
        if (buttonStates[button_pins[i]]) return true;
    return false;
}

bool Device::finishButtonActions()
{
    int64_t now = esp_timer_get_time();
    bool acted = false;
    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_num_t pin = button_pins[i];
        acted |= buttonPending[pin];
        if (buttonPending[pin]) buttonDoneAt[pin] = now;
        else if (!buttonStates[pin]) { // released: no repeat until pressed again
            buttonDoneAt[pin] = 0;
            buttonRepeats[pin] = 0;
        }
        buttonPending[pin] = false;
    }
    return acted;
}

void Device::setLatchTimeOut(int duration)
{
    int64_t until = esp_timer_get_time() + duration;
    if (until > latchTimeOut) latchTimeOut = until;
}

void Device::resetLatchTimeOut(int duration)
{
    latchTimeOut = esp_timer_get_time() + duration;
}

// The right page as its panel shows it, for the standby band to be drawn over, at the bottom
// of the right page, above the power button that enters standby and leaves it.
static unsigned char *standbyRightPage(Renderer *renderer)
{
    static unsigned char *page = (unsigned char *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_CONTENT);
    renderer->epd.finishRefresh();
    const unsigned char *shown = renderer->epd.shown(false);
    if (!page) return nullptr;
    if (shown) memcpy(page, shown, FRAME_BYTES);
    else memset(page, 0, FRAME_BYTES);
    return page;
}

// The book's cover, drawn in the renderer's buffer, on the left page, with the standby band
// over the right page as it is shown.
static void standbyCover(Renderer *renderer, const std::string &message)
{
    unsigned char *cover = renderer->framebuffer;
    unsigned char *right = standbyRightPage(renderer);
    renderer->epd.fullUpdateNext();
    if (!right) {
        renderer->epd.DisplayPicture(true, cover);
        return;
    }
    renderer->framebuffer = right;
    int width, height;
    renderer->drawStandbyBand(message, width, height);
    renderer->framebuffer = cover;
    renderer->epd.DisplayPictureBoth(cover, right);
}

void Device::displayOffScreen(std::string message)
{
    message = Translation::text(message); // marked by its callers (N_)
    //when entering deep sleep, there are 3 possible idle screens. 

    // Idle screen 1 is a picture across both pages: idle_screen_left.jpg and
    // idle_screen_right.jpg from the card if both are there, or else the logo's dormouse,
    // asleep, and its name (art.h); it is also the current book's, when no book is open.
    int screen = Device::getInstance().deviceSettings.standbyScreen;
    if (screen==2 || (screen==1 && Device::getInstance().state!=Device::State::Reading)) {
        struct stat st;
        bool custom = stat("/sdcard/idle_screen_left.jpg", &st) == 0 && stat("/sdcard/idle_screen_right.jpg", &st) == 0;
        const char *paths[] = {"/sdcard/idle_screen_left.jpg", "/sdcard/idle_screen_right.jpg"};
        const Engraving *engraving[] = {ENGRAVING_STANDBY_LEFT, ENGRAVING_STANDBY_RIGHT};
        unsigned char *pages[] = {menuHandler->leftPageFrameBuffer, menuHandler->rightPageFrameBuffer};
        for (int side = 0; side < 2; side++) {
            renderer->framebuffer = pages[side];
            if (custom) {
                Image image = Image(paths[side], "");
                image.draw(*renderer, 0, 0, EPD_HEIGHT, EPD_WIDTH, true);
            } else {
                renderer->clearScreenBuffer();
                renderer->drawBitmap(engraving[side]);
            }
        }

        // The message at the bottom of the right page, above the power button that enters
        // standby and leaves it, as the power-off notice is placed.
        renderer->framebuffer = menuHandler->rightPageFrameBuffer;
        int width, height;
        renderer->drawStandbyBand(message, width, height);
        renderer->framebuffer = menuHandler->leftPageFrameBuffer;

        renderer->epd.fullUpdateNext();
        renderer->epd.DisplayPictureBoth(menuHandler->leftPageFrameBuffer,menuHandler->rightPageFrameBuffer);
    } 
    else if(Device::getInstance().deviceSettings.standbyScreen==1 && Device::getInstance().state==Device::State::Reading) //Idle screen 2: the cover of the current book
    {
        //ESP_LOGI(TAG, "data: %s",reader->epub->get_cover_image_item().c_str());
        //ESP_LOGI(TAG, "data: %s",reader->epub->get_path().c_str());
        renderer->framebuffer = reader->leftPageFrameBuffer; //set the renderer framebuffer to the current left page, just in case the cover can't be loaded
        Image cover_image = Image(reader->fileParser->getCoverImagePath(),reader->fileParser->getPath());
        cover_image.draw(*renderer, 0, 0, EPD_HEIGHT, EPD_WIDTH, true);
        standbyCover(renderer, message);
    }
    else { // Idle screen 3: a standby band at the bottom of the right page
        // Over what the right panel shows, whatever drew it: the renderer's buffer may be
        // none of the pages (nullptr after a start into the menus).
        unsigned char *page = standbyRightPage(renderer);
        if (!page) return;
        renderer->framebuffer = page;
        int width, height;
        renderer->drawStandbyBand(message, width, height);
        renderer->drawScreenPartial(false,0,0,width,height);
    }
}

void Device::errorBlinkLED(int count)
{
#if defined(DIPTYX_X3_HARDWARE)
    (void)count;   // the X3 has no LED of ours
#else
    for(int i=0;i<count;i++)
    {
        vTaskDelay(pdMS_TO_TICKS(300));
        gpio_set_level(GPIO_NUM_48, 0);
        vTaskDelay(pdMS_TO_TICKS(30));
        gpio_set_level(GPIO_NUM_48, 1);
    }
#endif
}


void Device::saveAppState() {
    Memory::OutsidePools outside;   // NVS keeps what it makes (allocation.h)
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("device", NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open NVS for app_state: %s", esp_err_to_name(err));
        return;
    }

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "activeBookPath", Device::getInstance().activeBookPath.c_str());
    cJSON_AddStringToObject(root, "recentBookPath", Device::getInstance().recentBookPath.c_str());
    // A note is not reopened at boot: the device starts in the menu instead.
    State state = Device::getInstance().state == State::Notes ? State::Menu : Device::getInstance().state;
    cJSON_AddNumberToObject(root, "state", (int)state);

    char *jsonStr = cJSON_PrintUnformatted(root);
    if (jsonStr) {
        ESP_ERROR_CHECK(nvs_set_blob(nvs, "app_state", jsonStr, strlen(jsonStr)));
        cJSON_free(jsonStr);
    }


    

    cJSON_Delete(root);
    nvs_commit(nvs);
    nvs_close(nvs);
}

void Device::loadAppState() {
    // Without PSRAM, room for a path in each, made at startup in what lasts, so the books
    // opened later (MenuHandler::openBook) take nothing more for them.
    if (!BOARD_PSRAM) {
        Memory::Region::Use region(Memory::lasting);
        activeBookPath.reserve(PATH_ROOM);
        recentBookPath.reserve(PATH_ROOM);
    }
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("device", NVS_READONLY, &nvs);
    if (err != ESP_OK) return;

    size_t len = 0;
    if (nvs_get_blob(nvs, "app_state", NULL, &len) != ESP_OK || len == 0) {
        nvs_close(nvs);
        return;
    }

    std::vector<char> buffer(len + 1, 0);
    if (nvs_get_blob(nvs, "app_state", buffer.data(), &len) == ESP_OK) {
        cJSON *root = cJSON_Parse(buffer.data());
        auto unwind_root = Memory::onUnwind([&] { if (root) cJSON_Delete(root); });
        if (root) {
            cJSON *jpath = cJSON_GetObjectItem(root, "activeBookPath");
            cJSON *jstate = cJSON_GetObjectItem(root, "state");
            cJSON *jrecent = cJSON_GetObjectItem(root, "recentBookPath");

            if (cJSON_IsString(jpath)) {
                Device::getInstance().activeBookPath = jpath->valuestring;
            }
            if (cJSON_IsNumber(jstate)) {
                Device::getInstance().state = (Device::State) jstate->valueint;  
            }
            // The manual was read by a reader of its own; it is now a book like any other.
            if (Device::getInstance().state == State::retiredManual) {
                Device::getInstance().state = State::Reading;
                Device::getInstance().activeBookPath = BookHandler::MANUAL_PATH;
            }
            if (cJSON_IsString(jrecent)) {
                Device::getInstance().recentBookPath = jrecent->valuestring;  
            }

            Memory::released(root, cJSON_Delete);
        }
    }

    nvs_close(nvs);
}

// Free what is kept only to save time, leave the book if one was open (its pages, part laid
// out, are not to be trusted), and say so; the next press goes on from the menu. Failures one
// after another with nothing between them end in an abort, for a core dump and a restart into
// the menu, rather than a loop.
void Device::recoverFromShortage(const char *what) noexcept
{
    static int inARow = 0;
    static int64_t last = 0;
    Memory::report("main loop", what);
    int64_t now = esp_timer_get_time();
    inARow = now - last < 10000000 ? inARow + 1 : 1;
    last = now;
    if (inARow > 3) {
        ESP_LOGE(TAG, "memory: failures one after another; restarting");
        abort();
    }
    try {
        Device &device = getInstance();
        // Without PSRAM, a book being read is first kept: its view closed, which gives back its
        // pages' data and faces, pages and all, and what is held only to save time given back,
        // then its page laid out afresh, which often finds the room the failed pass, after
        // others had broken up the memory, did not. Failing again soon after, it is closed.
        if (!BOARD_PSRAM && inARow == 1 && device.state == State::Reading && device.reader && device.reader->book) {
            device.reader->closeView();
            for (int i = 0; i < 64 && Memory::release(); i++) {}
            device.clearButtonLatches();
            device.clearQueuedButtons();
            // Laid out again, it may fail as the first pass did; then the book is closed below.
            if (Memory::guarded("laying the page out again", false, [&] {
                    device.reader->openPage();
                    return true;
                })) {
                ESP_LOGI(TAG, "memory: the book's view closed and its page laid out again");
                return;
            }
        }
        Memory::release();
        // The book is closed at once, read or being opened, as freeing it is what makes room;
        // the notice says so and waits for Close.
        bool bookClosed = device.reader && device.reader->book != nullptr;
        if (bookClosed) device.reader->close();   // saved, and its pages and caches freed
        // Without PSRAM, the menus as a mode of their own, the book's ended.
        if (!BOARD_PSRAM && device.menuHandler) device.menuHandler->enterMenusMode();
        device.state = State::Menu;
        device.clearButtonLatches();
        device.clearQueuedButtons();
        device.notificationHandler->drawMemoryNotice(bookClosed);
        device.memoryNoticeShown = true;
        ESP_LOGI(TAG, "memory: recovered, in the menu");
        ESP_LOGI(TAG, "ready");
    } catch (...) {
        ESP_LOGE(TAG, "memory: recovering failed too; restarting");
        abort();
    }
}