#include "button.h"

#include "logger.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/queue.h"

namespace {

enum class BtnEventType : uint8_t {
    Press,
    Release,
    ShortPress,
    LongStart,
    LongProgress,
    LongComplete,
    LongCancel,
};

struct BtnEvent {
    BtnEventType type;
    ButtonId id;
    uint8_t percent;
};

struct ButtonRuntime {
    int pin = -1;
    bool lastRawLevel = false;
    bool pressed = false;
    bool pressConfirmed = false;
    bool longStarted = false;
    bool longCompleted = false;
    bool releasePending = false;      ///< 下降沿已到，等待释放去抖确认
    bool suppressUntilRelease = false; ///< globalButtonDelay 抑制：松开前不再产生 Press
    int64_t pressStartUs = 0;
    int64_t releaseStartUs = 0;
    int64_t lastResponseUs = 0;
    int lastProgressPercent = -1;
};

constexpr int kEventQueueDepth = 32;
constexpr int kButtonTaskStack = 6144;
constexpr UBaseType_t kButtonTaskPriority = 1;
constexpr int kButtonTaskCore = 0;

ButtonConfig s_cfg;
ButtonRuntime s_buttons[BTN_COUNT];
ButtonCallbacks s_callbacks = {};
portMUX_TYPE s_stateMux = portMUX_INITIALIZER_UNLOCKED;
portMUX_TYPE s_cbMux = portMUX_INITIALIZER_UNLOCKED;
QueueHandle_t s_eventQueue = nullptr;
QueueHandle_t s_progressQueue[BTN_COUNT] = {};
volatile bool s_stopRequested = false;
TaskHandle_t s_scanTaskHandle = nullptr;
TaskHandle_t s_handleTaskHandle = nullptr;
int64_t s_globalDelayUntilUs = 0;

const char* const kLabels[BTN_COUNT] = { "LEFT", "RIGHT", "CENTER", "SIDE" };

bool isValidId(ButtonId id)
{
    const int idx = static_cast<int>(id);
    return idx >= 0 && idx < BTN_COUNT;
}

void pushEvent(BtnEventType type, ButtonId id, uint8_t percent = 0)
{
    const BtnEvent ev{ type, id, percent };

    // LongProgress 高频事件走独立单槽邮箱（xQueueOverwrite 覆盖写），只保留最新进度，
    // 避免灌满语义事件队列导致 LongComplete/ShortPress/Release 被丢弃
    if (type == BtnEventType::LongProgress) {
        const int idx = static_cast<int>(id);
        if (idx >= 0 && idx < BTN_COUNT && s_progressQueue[idx] != nullptr) {
            xQueueOverwrite(s_progressQueue[idx], &ev);
        }
        return;
    }

    if (s_eventQueue == nullptr) {return;}
    if (xQueueSend(s_eventQueue, &ev, 0) != pdTRUE) {
        LOG_BUTTON_WARN("event queue full, dropping type=%d id=%d",
                        static_cast<int>(type), static_cast<int>(id));
    }
}

void dispatchEvent(const BtnEvent& ev)
{
    ButtonCallbacks cb{};
    portENTER_CRITICAL(&s_cbMux);
    cb = s_callbacks;
    portEXIT_CRITICAL(&s_cbMux);

    switch (ev.type) {
        case BtnEventType::Press:
            if (cb.onPress) cb.onPress(ev.id);
            break;
        case BtnEventType::Release:
            if (cb.onRelease) cb.onRelease(ev.id);
            break;
        case BtnEventType::ShortPress:
            if (cb.onShortPress) cb.onShortPress(ev.id);
            break;
        case BtnEventType::LongStart:
            if (cb.onLongPress) cb.onLongPress(ev.id);
            break;
        case BtnEventType::LongProgress:
            if (cb.onLongPressProgress) cb.onLongPressProgress(ev.id, ev.percent);
            break;
        case BtnEventType::LongComplete:
            if (cb.onLongPressComplete) cb.onLongPressComplete(ev.id);
            break;
        case BtnEventType::LongCancel:
            if (cb.onLongPressCancel) cb.onLongPressCancel(ev.id);
            break;
    }
}

void scanButtonsTask(void* pvParameters)
{
    (void)pvParameters;
    LOG_BUTTON_DEBUG("scanButtonsTask started");

    const int64_t debounceUs = static_cast<int64_t>(s_cfg.debounceMs) * 1000;
    const int64_t longStartUs = static_cast<int64_t>(s_cfg.longPressStartMs) * 1000;
    const int64_t longCompleteUs = static_cast<int64_t>(s_cfg.longPressCompleteMs) * 1000;
    const int64_t progressWindowUs = longCompleteUs - longStartUs;

    while (!s_stopRequested) {
        const int64_t now = esp_timer_get_time();

        for (int i = 0; i < BTN_COUNT; ++i) {
            ButtonRuntime& b = s_buttons[i];
            if (b.pin < 0) {
                continue;
            }

            const bool level = (gpio_get_level(static_cast<gpio_num_t>(b.pin)) != 0);
            const ButtonId id = static_cast<ButtonId>(i);
            BtnEvent evs[3];
            int evCount = 0;

            if (level && !b.lastRawLevel) {
                b.pressStartUs = now;
                b.pressConfirmed = false;
                b.longStarted = false;
                b.longCompleted = false;
                b.releasePending = false;
                b.lastProgressPercent = -1;
            }

            if (level) {
                b.releasePending = false;
                const int64_t heldUs = now - b.pressStartUs;

                bool becamePressed = false;
                portENTER_CRITICAL(&s_stateMux);
                if (!b.pressed && !b.suppressUntilRelease && heldUs >= debounceUs) {
                    b.pressed = true;
                    becamePressed = true;
                }
                portEXIT_CRITICAL(&s_stateMux);
                if (becamePressed) {
                    b.pressConfirmed = true;
                    evs[evCount++] = BtnEvent{ BtnEventType::Press, id, 0 };
                }

                if (!b.longStarted && b.pressed && heldUs >= longStartUs) {
                    b.longStarted = true;
                    evs[evCount++] = BtnEvent{ BtnEventType::LongStart, id, 0 };
                }

                if (b.longStarted && !b.longCompleted) {
                    if (heldUs >= longCompleteUs) {
                        b.longCompleted = true;
                        evs[evCount++] = BtnEvent{ BtnEventType::LongComplete, id, 100 };
                    } else {
                        int percent = 100;
                        if (progressWindowUs > 0) {
                            const int64_t progressUs = heldUs - longStartUs;
                            percent = static_cast<int>((progressUs * 100) / progressWindowUs);
                            if (percent < 0) percent = 0;
                            if (percent > 100) percent = 100;
                        }
                        if (percent != b.lastProgressPercent) {
                            b.lastProgressPercent = percent;
                            if (evCount < 3) {
                                evs[evCount++] = BtnEvent{ BtnEventType::LongProgress, id,
                                                           static_cast<uint8_t>(percent) };
                            }
                        }
                    }
                }
            } else {
                if (b.lastRawLevel) {
                    // 下降沿：进入释放去抖窗口，防止接触毛刺导致一次按压触发两次
                    b.releasePending = true;
                    b.releaseStartUs = now;
                }

                if (b.releasePending && (now - b.releaseStartUs) >= debounceUs) {
                    b.releasePending = false;
                    const bool wasSuppressed = b.suppressUntilRelease;
                    b.suppressUntilRelease = false;

                    // 语义事件先于 Release：KEY_STOP 由处理任务异步上报
                    bool wasPressed = false;
                    portENTER_CRITICAL(&s_stateMux);
                    wasPressed = b.pressed;
                    b.pressed = false;
                    portEXIT_CRITICAL(&s_stateMux);

                    if (b.longCompleted) {
                        if (wasPressed) {
                            evs[evCount++] = BtnEvent{ BtnEventType::Release, id, 0 };
                        }
                    } else if (b.longStarted) {
                        evs[evCount++] = BtnEvent{ BtnEventType::LongCancel, id, 0 };
                        if (wasPressed) {
                            evs[evCount++] = BtnEvent{ BtnEventType::Release, id, 0 };
                        }
                    } else if (b.pressConfirmed && !wasSuppressed) {
                        evs[evCount++] = BtnEvent{ BtnEventType::ShortPress, id, 0 };
                        if (wasPressed) {
                            evs[evCount++] = BtnEvent{ BtnEventType::Release, id, 0 };
                        }
                    }

                    b.pressConfirmed = false;
                    b.longStarted = false;
                    b.longCompleted = false;
                }
            }

            b.lastRawLevel = level;

            for (int e = 0; e < evCount; ++e) {
                pushEvent(evs[e].type, evs[e].id, evs[e].percent);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(s_cfg.scanIntervalMs));
    }

    s_scanTaskHandle = nullptr;
    LOG_BUTTON_DEBUG("scanButtonsTask exiting");
    vTaskDelete(NULL);
}

void handleButtonsTask(void* pvParameters)
{
    (void)pvParameters;
    LOG_BUTTON_DEBUG("handleButtonsTask started");

    while (!s_stopRequested) {
        // 先取各按键最新 LongProgress（单槽覆盖，不排队），再阻塞等语义事件
        for (int i = 0; i < BTN_COUNT; ++i) {
            BtnEvent pev{};
            if (s_progressQueue[i] != nullptr &&
                xQueueReceive(s_progressQueue[i], &pev, 0) == pdTRUE) {
                dispatchEvent(pev);
            }
        }

        BtnEvent ev{};
        if (xQueueReceive(s_eventQueue, &ev, pdMS_TO_TICKS(50)) == pdTRUE) {
            dispatchEvent(ev);
        }
    }

    s_handleTaskHandle = nullptr;
    LOG_BUTTON_DEBUG("handleButtonsTask exiting");
    vTaskDelete(NULL);
}

} // namespace

void buttonSetCallbacks(const ButtonCallbacks& cb)
{
    portENTER_CRITICAL(&s_cbMux);
    s_callbacks = cb;
    portEXIT_CRITICAL(&s_cbMux);
}

void initButtonsPin(const ButtonConfig& cfg)
{
    s_cfg = cfg;

    const int pins[BTN_COUNT] = { cfg.pinLeft, cfg.pinRight, cfg.pinCenter, cfg.pinSide };

    gpio_config_t io = {};
    io.intr_type = GPIO_INTR_DISABLE;
    io.mode = GPIO_MODE_INPUT;
    io.pull_down_en = GPIO_PULLDOWN_ENABLE;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    io.pin_bit_mask = 0;

    for (int i = 0; i < BTN_COUNT; ++i) {
        s_buttons[i] = ButtonRuntime{};
        s_buttons[i].pin = pins[i];
        if (pins[i] >= 0 && pins[i] < 64) {
            io.pin_bit_mask |= (1ULL << pins[i]);
        }
    }

    if (io.pin_bit_mask != 0) {
        gpio_config(&io);
    }

    portENTER_CRITICAL(&s_stateMux);
    s_globalDelayUntilUs = 0;
    portEXIT_CRITICAL(&s_stateMux);

    LOG_BUTTON_INFO("buttons init: LEFT=%d CENTER=%d RIGHT=%d SIDE=%d",
                    cfg.pinLeft, cfg.pinCenter, cfg.pinRight, cfg.pinSide);
}

void startButtonTask()
{
    // buttonRequestStop 后旧任务可能尚未退出，句柄仍非空会误判“已在运行”而直接返回，
    // 随后旧任务退出导致扫描/处理任务彻底丢失，这里先等旧任务真正退出再重建
    if (s_stopRequested) {
        const int64_t deadlineUs = esp_timer_get_time() + 1000 * 1000;
        while ((s_scanTaskHandle != nullptr || s_handleTaskHandle != nullptr) &&
               esp_timer_get_time() < deadlineUs) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    // 两个任务分别判空补建：半失败（scan 成功 handle 失败）后可重试，不被短路
    if (s_scanTaskHandle != nullptr && s_handleTaskHandle != nullptr) {
        LOG_BUTTON_WARN("button tasks already started");
        return;
    }

    if (s_eventQueue == nullptr) {
        s_eventQueue = xQueueCreate(kEventQueueDepth, sizeof(BtnEvent));
        if (s_eventQueue == nullptr) {
            LOG_BUTTON_ERROR("event queue create failed");
            return;
        }
    }

    // LongProgress 单槽邮箱：每键深度 1，覆盖写，只保留最新进度
    for (int i = 0; i < BTN_COUNT; ++i) {
        if (s_progressQueue[i] == nullptr) {
            s_progressQueue[i] = xQueueCreate(1, sizeof(BtnEvent));
            if (s_progressQueue[i] == nullptr) {
                LOG_BUTTON_ERROR("progress queue create failed");
                return;
            }
        }
    }

    s_stopRequested = false;

    if (s_scanTaskHandle == nullptr &&
        xTaskCreatePinnedToCore(scanButtonsTask, "Button Scan", kButtonTaskStack, nullptr,
                                kButtonTaskPriority, &s_scanTaskHandle, kButtonTaskCore) != pdPASS) {
        s_scanTaskHandle = nullptr;
        LOG_BUTTON_ERROR("create scan task failed");
    }
    if (s_handleTaskHandle == nullptr &&
        xTaskCreatePinnedToCore(handleButtonsTask, "Button Handle", kButtonTaskStack, nullptr,
                                kButtonTaskPriority, &s_handleTaskHandle, kButtonTaskCore) != pdPASS) {
        s_handleTaskHandle = nullptr;
        LOG_BUTTON_ERROR("create handle task failed");
    }
}

void buttonRequestStop()
{
    s_stopRequested = true;
    LOG_BUTTON_INFO("button stop requested");
}

bool buttonIsPressed(ButtonId id)
{
    if (!isValidId(id)) {
        return false;
    }
    portENTER_CRITICAL(&s_stateMux);
    const bool pressed = s_buttons[id].pressed;
    portEXIT_CRITICAL(&s_stateMux);
    return pressed;
}

bool isButtonReadyToRespond(ButtonId id, uint32_t minIntervalMs)
{
    if (!isValidId(id)) {
        return false;
    }

    const int64_t now = esp_timer_get_time();
    const int64_t minIntervalUs = static_cast<int64_t>(minIntervalMs) * 1000;

    portENTER_CRITICAL(&s_stateMux);
    bool ready = true;
    if (now < s_globalDelayUntilUs) {
        ready = false;
    } else if (!s_buttons[id].pressed) {
        ready = false;
    } else if ((now - s_buttons[id].lastResponseUs) < minIntervalUs) {
        ready = false;
    } else {
        s_buttons[id].lastResponseUs = now;
    }
    portEXIT_CRITICAL(&s_stateMux);
    return ready;
}

void globalButtonDelay(uint32_t delayMs)
{
    const int64_t now = esp_timer_get_time();

    portENTER_CRITICAL(&s_stateMux);
    s_globalDelayUntilUs = now + static_cast<int64_t>(delayMs) * 1000;
    for (int i = 0; i < BTN_COUNT; ++i) {
        s_buttons[i].lastResponseUs = now;
        // 按住中的键标记“抑制到松开”，否则下轮扫描会立即重发 Press
        if (s_buttons[i].pressed || s_buttons[i].lastRawLevel) {
            s_buttons[i].suppressUntilRelease = true;
            s_buttons[i].pressed = false;
            s_buttons[i].pressConfirmed = false; // 防止松开时误发 ShortPress
            s_buttons[i].longStarted = false;    // 防止抑制期内误发 LongComplete
        }
    }
    portEXIT_CRITICAL(&s_stateMux);
}

const char* buttonLabel(ButtonId id)
{
    if (!isValidId(id)) {return "?";}
    return kLabels[id];
}

TaskHandle_t buttonScanTaskHandle()
{
    return s_scanTaskHandle;
}

TaskHandle_t buttonHandleTaskHandle()
{
    return s_handleTaskHandle;
}
