#include <cmath>
#include "nvs_flash.h"
#include "nvs.h"
#include "cJSON.h"
#include "esp_log.h"
#include "device.h"
#include <algorithm>
#include <time.h>
#include "wifi.h"

const TimeZone TIME_ZONES[] = {
    {"Automatic (from the network)", nullptr, ""},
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
    return time(nullptr) >= 1700000000; // after 2023, so set by NTP, or restored from NVS
}

std::string Device::clockText()
{
    time_t now = time(nullptr);
    if (!clockSet()) return "";
    // Without a time zone, chosen or from the network, the time is not shown at all.
    int zone = deviceSettings.timeZone > 0 && deviceSettings.timeZone < TIME_ZONE_COUNT ? deviceSettings.timeZone : 0;
    std::string rule = zone ? TIME_ZONES[zone].rule : Wifi::networkTimeZone();
    if (rule.empty()) return "";
    setenv("TZ", rule.c_str(), 1);
    tzset();
    struct tm when; // (not "local", which zlib's zutil.h defines as a macro)
    localtime_r(&now, &when);
    char text[24];
    strftime(text, sizeof text, "%I:%M %p", &when);
    return text[0] == '0' ? text + 1 : text;
}
#include "engravings.h"
#include <sys/stat.h>
#include "driver/adc.h"
#include "esp_adc_cal.h"
#include "esp_timer.h"
#include "esp_littlefs.h"

static const char *TAG = "DEVICE_SETTINGS";


#define DEFAULT_VREF    1100        
#define NO_OF_SAMPLES   32         

gpio_num_t button_pins[] = {
    PAGE_LEFT_BUTTON, ARROW_LEFT_BUTTON, MIDDLE_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, ARROW_RIGHT_BUTTON, PAGE_RIGHT_BUTTON
};


static esp_adc_cal_characteristics_t adc2_chars;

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

void Device::saveSettings() {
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
    cJSON_AddNumberToObject(device, "vcomLeft", deviceSettings.vcomLeft);
    cJSON_AddNumberToObject(device, "vcomRight", deviceSettings.vcomRight);
    cJSON_AddNumberToObject(device, "doubleTap", deviceSettings.doubleTapActive);
    cJSON_AddNumberToObject(device, "bookSortingMethod", static_cast<int> (deviceSettings.bookSortingMethod));
    cJSON_AddItemToObject(root, "deviceSettings", device);

    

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
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("device", NVS_READONLY, &nvs);
    if (err != ESP_OK) {
        ESP_LOGW("Device", "No settings found in NVS, using defaults");
        // Start with the built-in font, which every device has.
        renderSettings.fontPoints = 16;
        renderSettings.fontFamily = renderer->fontHandler.familyIndex(FontHandler::BUILTIN_FAMILY);
        return;
    }

    size_t len = 0;
    if (nvs_get_blob(nvs, "settings", NULL, &len) != ESP_OK || len == 0) {
        ESP_LOGW("Device", "Settings blob missing, using defaults");
        nvs_close(nvs);
        return;
    }

    std::vector<char> buffer(len + 1, 0);
    if (nvs_get_blob(nvs, "settings", buffer.data(), &len) == ESP_OK) {
        ESP_LOGI("Device", "Loaded settings JSON: %s", buffer.data());
        cJSON *root = cJSON_Parse(buffer.data());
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
                if ((j = cJSON_GetObjectItem(device, "vcomLeft")) && cJSON_IsNumber(j))
                    deviceSettings.vcomLeft = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "vcomRight")) && cJSON_IsNumber(j))
                    deviceSettings.vcomRight = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "doubleTap")) && cJSON_IsNumber(j))
                    deviceSettings.doubleTapActive = j->valueint;
                if ((j = cJSON_GetObjectItem(device, "bookSortingMethod")) && cJSON_IsNumber(j))
                    deviceSettings.bookSortingMethod = static_cast<BookSortingMethod> (j->valueint);
                }

            cJSON_Delete(root);
        } else {
            ESP_LOGW("Device", "Failed to parse settings JSON, using defaults");
        }
    }

    nvs_close(nvs);
}

void Device::applyMenuFont()
{
    auto &families = renderer->fontHandler.families;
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
}

void Device::initADC()
{
    adc2_config_channel_atten(ADC2_CHANNEL_2, ADC_ATTEN_DB_11);

    // Characterize ADC
    esp_adc_cal_characterize(ADC_UNIT_2,
                             ADC_ATTEN_DB_11,
                             ADC_WIDTH_BIT_12,
                             DEFAULT_VREF,
                             &adc2_chars);
}

// float Device::getBatteryVoltage()
// {
//     int raw = 0;
//     int sum = 0;

//     // Take multiple samples
//     for (int i = 0; i < NO_OF_SAMPLES; i++) {
//         int val;
//         if (adc2_get_raw(ADC2_CHANNEL_2, ADC_WIDTH_BIT_12, &val) == ESP_OK) {
//             sum += val;
//         }
//     }
//     raw = sum / NO_OF_SAMPLES;

//     // Convert raw reading to voltage (mV at ADC pin)
//     uint32_t voltage_mv = esp_adc_cal_raw_to_voltage(raw, &adc2_chars);

//     // Scale up for divider (100k / 100k = ×2)
//     return (voltage_mv / 1000.0f) * 2.0f;
// }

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
        if (adc2_get_raw(ADC2_CHANNEL_2, ADC_WIDTH_BIT_12, &val) == ESP_OK) {
            sum += val;
        }
    }
    raw = sum / NO_OF_SAMPLES;

    // Convert raw reading to voltage (mV at ADC pin)
    uint32_t voltage_mv = esp_adc_cal_raw_to_voltage(raw, &adc2_chars);

    // Scale up for divider (100k / 100k = ×2)
    gpio_set_level(B_SENSE_CTRL, 0);
    gpio_hold_en(B_SENSE_CTRL);
    return (voltage_mv / 1000.0f) * 2.0f;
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

    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_wakeup_enable(button_pins[i],GPIO_INTR_LOW_LEVEL);
    }

}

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
// poller task reads the buttons; a change within 25 ms of the button's last is contact bounce.
void Device::pollButtons()
{
    int64_t now = esp_timer_get_time();
    // The first reading is where the buttons are, not a change: the poller can start before
    // the buttons' pull-ups are set, and a button held at power on chooses a boot mode rather
    // than pressing.
    static bool started = false;
    for (int i = 0; i < NUM_BUTTONS && !started; i++) buttonDown[button_pins[i]] = !gpio_get_level(button_pins[i]);
    started = true;
    for (int i = 0; i < NUM_BUTTONS; i++) {
        gpio_num_t pin = button_pins[i];
        bool down = !gpio_get_level(pin);
        if (down != buttonDown[pin] && now - buttonEdgeAt[pin] >= 25000) {
            buttonDown[pin] = down;
            buttonEdgeAt[pin] = now;
            queueButton(pin, down, false, now);
        }
        buttonStates[pin] = buttonDown[pin] || heldByKey[pin];
    }
    latchQueued();
}

void Device::queueButton(gpio_num_t pin, bool down, bool jump, int64_t time)
{
    if (pin < 0 || pin >= 7) return;
    bool dropped = false;
    taskENTER_CRITICAL(&buttonEventLock);
    if (buttonEventCount == BUTTON_EVENTS) {
        buttonEventHead = (buttonEventHead + 1) % BUTTON_EVENTS;
        buttonEventCount--;
        dropped = true;
    }
    buttonEvents[(buttonEventHead + buttonEventCount) % BUTTON_EVENTS] =
        {buttonEventNumber++, time ? time : esp_timer_get_time(), (uint8_t)pin, down, jump};
    buttonEventCount++;
    taskEXIT_CRITICAL(&buttonEventLock);
    if (dropped) ESP_LOGW("Device", "button events full: the oldest dropped");
}

bool Device::takeQueuedPress(gpio_num_t pin)
{
    bool found = false;
    taskENTER_CRITICAL(&buttonEventLock);
    for (int k = 0; k < buttonEventCount && !found; k++) {
        ButtonEvent &e = buttonEvents[(buttonEventHead + k) % BUTTON_EVENTS];
        if (e.pin == pin && e.down) {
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

void Device::clearQueuedButtons()
{
    taskENTER_CRITICAL(&buttonEventLock);
    buttonEventCount = 0;
    taskEXIT_CRITICAL(&buttonEventLock);
}

// The next queued press is latched once the press before it has been taken (no latch is set)
// and presses are not held back. A second press of the button that set monitorDoubleTap,
// within 350 ms of the first, is a double press, timed by when each happened, not by when it
// is acted on. On this device, deliberate double presses came 90 to 340 ms apart and the
// quickest single steps 390 ms.
static const int64_t DOUBLE_PRESS_US = 350000;

void Device::latchQueued()
{
    if (esp_timer_get_time() <= latchTimeOut) return;
    ButtonEvent e;
    bool found = false;
    taskENTER_CRITICAL(&buttonEventLock);
    bool latched = false;
    for (int i = 0; i < NUM_BUTTONS; i++) latched |= buttonLatchedStates[button_pins[i]] != 0;
    while (!latched && buttonEventCount > 0) {
        e = buttonEvents[buttonEventHead];
        buttonEventHead = (buttonEventHead + 1) % BUTTON_EVENTS;
        buttonEventCount--;
        if (!e.down) continue;
        found = true;
        if (e.jump) {
            doubleTapDetected = true;
            pageKey = true;
        }
        else if (monitoringDoubleTap && e.pin == doubleTapPin && e.time - doubleTapStart < DOUBLE_PRESS_US && deviceSettings.doubleTapActive)
            doubleTapDetected = true;
        pressedAt[e.pin] = e.time;
        buttonLatchedStates[e.pin] = true;
        break;
    }
    taskEXIT_CRITICAL(&buttonEventLock);
    if (!found) return;
    ESP_LOGI("Device", "Button press %u: %d, %lld ms ago%s", (unsigned)e.number, e.pin,
             (long long)((esp_timer_get_time() - e.time) / 1000), doubleTapDetected ? ", a double press" : "");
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
    int64_t now = esp_timer_get_time();
    if (buttonRepeats[pin] == 0 ? now - buttonDoneAt[pin] < deviceSettings.repeatDelay * 1000LL
                                : now - buttonStartAt[pin] < deviceSettings.repeatInterval * 1000LL) return false;
    // Step by the intervals since the previous step, at most 10 and at most one more than
    // the previous step, so a slow redraw does not end in a long jump.
    actionSteps = buttonRepeats[pin] == 0 ? 1
                : std::max(1, std::min({10, lastSteps + 1, int((now - buttonStartAt[pin]) / (deviceSettings.repeatInterval * 1000LL))}));
    lastSteps = actionSteps;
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

bool Device::takeRepeatEnded()
{
    bool ended = repeatEnded;
    repeatEnded = false;
    return ended;
}

void Device::restartRepeatTiming()
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < NUM_BUTTONS; i++)
        if (buttonStates[button_pins[i]] && buttonRepeats[button_pins[i]] > 0) buttonStartAt[button_pins[i]] = now;
    lastSteps = 0;
}

bool Device::buttonRepeating()
{
    for (int i = 0; i < NUM_BUTTONS; i++)
        if (buttonStates[button_pins[i]] && buttonRepeats[button_pins[i]] > 0) return true;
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
            if (buttonRepeats[pin] > 0) repeatEnded = true;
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

void Device::displayOffScreen(std::string message)
{
    //when entering deep sleep, there are 3 possible idle screens. 

    // Idle screen 1 is a picture across both pages: idle_screen_left.jpg and
    // idle_screen_right.jpg from the card if both are there, or else the built-in printing
    // shop engraving.
    if (Device::getInstance().deviceSettings.standbyScreen==2) {
        struct stat st;
        bool custom = stat("/sdcard/idle_screen_left.jpg", &st) == 0 && stat("/sdcard/idle_screen_right.jpg", &st) == 0;
        const char *paths[] = {"/sdcard/idle_screen_left.jpg", "/sdcard/idle_screen_right.jpg"};
        const uint8_t *engraving[] = {ENGRAVING_STANDBY_LEFT, ENGRAVING_STANDBY_RIGHT};
        unsigned char *pages[] = {menuHandler->leftPageFrameBuffer, menuHandler->rightPageFrameBuffer};
        for (int side = 0; side < 2; side++) {
            renderer->framebuffer = pages[side];
            if (custom) {
                Image image = Image(paths[side], "");
                image.decodeToPage(EPD_HEIGHT, EPD_WIDTH);
                image.floydSteinbergDither();
                renderer->drawImage(image, 0, 0);
            } else {
                renderer->clearScreenBuffer();
                renderer->drawBitmap(engraving[side]);
            }
        }

        renderer->framebuffer = menuHandler->leftPageFrameBuffer;
        int width, height;
        renderer->drawStandbyBand(message, width, height);

        renderer->epd.forceRefresh();
        renderer->epd.DisplayPictureBoth(menuHandler->leftPageFrameBuffer,menuHandler->rightPageFrameBuffer);
    } 
    else if(Device::getInstance().deviceSettings.standbyScreen==1 && Device::getInstance().state==Device::State::Reading) //Idle screen 2: the cover of the current book
    {
        //ESP_LOGI(TAG, "data: %s",reader->epub->get_cover_image_item().c_str());
        //ESP_LOGI(TAG, "data: %s",reader->epub->get_path().c_str());
        renderer->framebuffer = reader->leftPageFrameBuffer; //set the renderer framebuffer to the current left page, just in case the cover can't be loaded
        Image cover_image = Image(reader->fileParser->getCoverImagePath(),reader->fileParser->getPath());
        cover_image.decodeToPage(EPD_HEIGHT,EPD_WIDTH);
        cover_image.floydSteinbergDither();
        renderer->drawImage(cover_image,0,0);
        
        int width, height;
        renderer->drawStandbyBand(message, width, height);
        renderer->epd.forceRefresh();
        renderer->epd.DisplayPicture(true,renderer->framebuffer);
    }
    else if(Device::getInstance().deviceSettings.standbyScreen==1 && Device::getInstance().state==Device::State::simpleReader) //Idle screen 2: the cover of the current book
    {
        //ESP_LOGI(TAG, "data: %s",simpleReader->epub->get_cover_image_item().c_str());
        //ESP_LOGI(TAG, "data: %s",simpleReader->epub->get_path().c_str());
        renderer->framebuffer = reader->leftPageFrameBuffer; //set the renderer framebuffer to the current left page, just in case the cover can't be loaded
        Image cover_image = Image(simpleReader->fileParser->getCoverImagePath(),simpleReader->fileParser->getPath());
        cover_image.decodeToPage(EPD_HEIGHT,EPD_WIDTH);
        cover_image.floydSteinbergDither();
        renderer->drawImage(cover_image,0,0);
        
        int width, height;
        renderer->drawStandbyBand(message, width, height);
        renderer->epd.forceRefresh();
        renderer->epd.DisplayPicture(true,renderer->framebuffer);
    }
    else { // Idle screen 3: a standby band at the bottom of the left page
        int width, height;
        renderer->drawStandbyBand(message, width, height);
        renderer->drawScreenPartial(true,0,0,width,height);
    }
}

void Device::errorBlinkLED(int count)
{
    for(int i=0;i<count;i++)
    {
        vTaskDelay(pdMS_TO_TICKS(300));
        gpio_set_level(GPIO_NUM_48, 0);
        vTaskDelay(pdMS_TO_TICKS(30));
        gpio_set_level(GPIO_NUM_48, 1);
    }
}


void Device::saveAppState() {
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
            if (cJSON_IsString(jrecent)) {
                Device::getInstance().recentBookPath = jrecent->valuestring;  
            }

            cJSON_Delete(root);
        }
    }

    nvs_close(nvs);
}