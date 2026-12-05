#include "setting.h"

#include <cstdio>
#include <string>

#include "battery_adc.h"
#include "button.h"
#include "buzzer.h"
#include "config_store.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "sleep_manager.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lcd_driver.h"
#include "logger.h"
#include "menu.h"
#include "ui/hold_progress.h"
#include "wifi_link.h"

#include "apps_internal.h"

namespace {

// 前置声明（内部帧处理函数）
void handleBrightnessInterface();
void handleBatteryInfoInterface();
void handleConnectInfoInterface();
constexpr uint32_t kToggleProgressStartMs = 300;
constexpr uint32_t kToggleTriggerMs = 1800;

struct BrightnessScreenState {
    bool active = false;
    int lastBrightness = -1;
    bool exitPending = false;
    uint32_t exitAtMs = 0;
};

struct BatteryInfoScreenState {
    bool active = false;
    uint32_t lastBatteryUpdate = 0;
};

struct ConnectInfoScreenState {
    bool active = false;
    uint32_t lastRefreshMs = 0;
};

BrightnessScreenState s_brightnessScreen;
BatteryInfoScreenState s_batteryInfoScreen;
ConnectInfoScreenState s_connectInfoScreen;

void s_showTogglePrompt(const char* itemName, bool enabled)
{
    char line1[17];
    snprintf(line1, sizeof(line1), "%s:%s", itemName, enabled ? "ON" : "OFF");
    lcdText(line1, 1);
    lcdText("Long Press C", 2);
}

bool s_waitToggleConfirm(const char* itemName, bool currentEnabled)
{
    while (buttonIsPressed(BTN_CENTER)) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    s_showTogglePrompt(itemName, currentEnabled);

    bool centerLastState = false;
    bool overlayStarted = false;
    uint32_t pressStartMs = 0;
    const uint32_t enterMs = appsMillisNow();

    for (;;) {
        // 深睡请求/超时保护：避免按钮任务停摆时菜单任务被此循环永久阻塞
        if (sleepManagerExitRequested() || (appsMillisNow() - enterMs) > 30000) {
            if (overlayStarted) {
                lcdPopOverlayFrame();
            }
            return false;
        }
        const uint32_t now = appsMillisNow();
        const bool centerPressed = buttonIsPressed(BTN_CENTER);

        if (centerPressed && !centerLastState) {
            pressStartMs = now;
            overlayStarted = false;
        }

        if (centerPressed) {
            const uint32_t pressDurationMs = now - pressStartMs;
            if (!overlayStarted && pressDurationMs >= kToggleProgressStartMs) {
                overlayStarted = true;
                lcdPushOverlayFrame();
                lcdClear();
                renderHoldProgressBar("Hold to toggle", 0);
            }
            if (overlayStarted) {
                const uint32_t progressElapsed = pressDurationMs - kToggleProgressStartMs;
                const uint32_t progressWindow = kToggleTriggerMs - kToggleProgressStartMs;
                const uint32_t rawPercent = (progressWindow == 0) ? 100U : ((progressElapsed * 100U) / progressWindow);
                const uint8_t percent = static_cast<uint8_t>(rawPercent > 100U ? 100U : rawPercent);
                renderHoldProgressBar("Hold to toggle", percent);
                if (pressDurationMs >= kToggleTriggerMs) {
                    lcdPopOverlayFrame();
                    return true;
                }
            }
        }

        if (!centerPressed && centerLastState) {
            if (overlayStarted) {
                lcdPopOverlayFrame();
            }
            buzzerPlayBackSound();
            return false;
        }

        centerLastState = centerPressed;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void s_renderBrightnessScreen()
{
    char buf[16];
    snprintf(buf, sizeof(buf), "%d%%", (brightness * 100 + 127) / 255);
    lcdText("Brightness:", 1);
    lcdText(buf, 2);
}

void s_renderBatteryInfoScreen()
{
    // ADC 粗测电量
    const uint32_t mv = batteryAdcReadVoltageMv();
    const uint8_t pct = batteryAdcReadPercent();
    char line1[17], line2[17];
    snprintf(line1, sizeof(line1), "%umV", static_cast<unsigned>(mv));
    snprintf(line2, sizeof(line2), "%u%% ADC", static_cast<unsigned>(pct));
    lcdText(line1, 1);
    lcdText(line2, 2);
}

std::string s_getStationIpString()
{
    esp_netif_t* netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ipInfo{};
    if (netif != nullptr && esp_netif_get_ip_info(netif, &ipInfo) == ESP_OK) {
        char buf[16];
        snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ipInfo.ip));
        return std::string(buf);
    }
    return std::string("0.0.0.0");
}

void s_renderConnectInfoScreen()
{
    if (wifiLinkIsConnected()) {
        WifiCredentials creds;
        const std::string ssid = wifiLinkLoadCredentials(creds) ? creds.ssid : std::string();
        lcdText("SSID:" + ssid, 1);
        lcdText("IP:" + s_getStationIpString(), 2);
    } else {
        lcdText("Not Connected", 1);
        lcdText("C:Back", 2);
    }
}


void handleBrightnessInterface()
{
    if (!s_brightnessScreen.active) {
        return;
    }

    const uint32_t nowMs = appsMillisNow();
    if (s_brightnessScreen.exitPending) {
        if (static_cast<int32_t>(nowMs - s_brightnessScreen.exitAtMs) >= 0) {
            s_brightnessScreen.active = false;
            exitAppInterface(FIRST_TIME_DELAY);
        }
        return;
    }

    if (isButtonReadyToRespond(BTN_LEFT, 10)) {
        buzzerPlayNavigateSound();
        changeBrightness(-1);
    }
    if (isButtonReadyToRespond(BTN_RIGHT, 10)) {
        buzzerPlayNavigateSound();
        changeBrightness(1);
    }

    if (brightness != s_brightnessScreen.lastBrightness) {
        s_brightnessScreen.lastBrightness = brightness;
        s_renderBrightnessScreen();
    }

    if (isButtonReadyToRespond(BTN_CENTER, BUTTON_DEBOUNCE_DELAY)) {
        buzzerPlaySelectSound();
        lcdText("Brightness saved", 1);
        lcdText("Back to Menu", 2);
        s_brightnessScreen.exitPending = true;
        s_brightnessScreen.exitAtMs = nowMs + 500;
    }
}

void handleBatteryInfoInterface()
{
    if (!s_batteryInfoScreen.active) {
        return;
    }
    if (appHandleCenterExit()) {
        s_batteryInfoScreen.active = false;
        return;
    }
    if (appShouldRunPeriodic(s_batteryInfoScreen.lastBatteryUpdate, 10000U)) {
        s_renderBatteryInfoScreen();
    }
}

void handleConnectInfoInterface()
{
    if (!s_connectInfoScreen.active) {
        return;
    }
    if (appHandleCenterExit()) {
        s_connectInfoScreen.active = false;
        return;
    }
    if (appShouldRunPeriodic(s_connectInfoScreen.lastRefreshMs, 2000U)) {
        s_renderConnectInfoScreen();
    }
}

}  // namespace


void enterBrightnessInterface()
{
    s_brightnessScreen = BrightnessScreenState{};
    s_brightnessScreen.active = true;
    s_brightnessScreen.lastBrightness = brightness;
    enterAppInterface(handleBrightnessInterface, false);
    globalButtonDelay(FIRST_TIME_DELAY);
    s_renderBrightnessScreen();
}

void _toggleSoundEffects()
{
    const bool currentEnabled = buzzerIsUiSoundEnabled();
    if (!s_waitToggleConfirm("SoundFX", currentEnabled)) {
        return;
    }

    const bool enabled = !currentEnabled;
    buzzerSetUiSoundEnabled(enabled);
    configStoreSaveSoundEffects(enabled);
    if (enabled) {
        buzzerPlaySelectSound();
    }
    s_showTogglePrompt("SoundFX", enabled);
    LOG_SYSTEM_INFO("Sound effects %s", enabled ? "enabled" : "disabled");
    vTaskDelay(pdMS_TO_TICKS(500));
}

void _resetWifi()
{
    wifiLinkClearCredentials();
    lcdText("WiFi cleared", 1);
    lcdText("Rebooting...", 2);
    LOG_SYSTEM_INFO("WiFi config cleared, restarting...");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
}

void enterConnectInfoInterface()
{
    s_connectInfoScreen = ConnectInfoScreenState{};
    s_connectInfoScreen.active = true;
    s_connectInfoScreen.lastRefreshMs = appsMillisNow() - 2000;
    enterAppInterface(handleConnectInfoInterface, true);
    globalButtonDelay(FIRST_TIME_DELAY);
    s_renderConnectInfoScreen();
}

void enterBatteryInfoInterface()
{
    s_batteryInfoScreen = BatteryInfoScreenState{};
    s_batteryInfoScreen.active = true;
    s_batteryInfoScreen.lastBatteryUpdate = appsMillisNow() - 10000;
    enterAppInterface(handleBatteryInfoInterface, false);
    globalButtonDelay(FIRST_TIME_DELAY);
    s_renderBatteryInfoScreen();
}

void _rebootSystem()
{
    lcdText("Rebooting...", 1);
    lcdText("", 2);
    LOG_SYSTEM_INFO("System rebooting...");
    vTaskDelay(pdMS_TO_TICKS(400));
    esp_restart();
}

