#include "status_led.h"
#include "bridge_config.h"

#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

void StatusLed::begin(std::function<bool()> isModemOnFn,
                      ButtonCallback onShortPress,
                      ButtonCallback onLongPress) {
    isModemOnFn_ = std::move(isModemOnFn);
    onShortPress_ = std::move(onShortPress);
    onLongPress_ = std::move(onLongPress);

    // Cấu hình đèn LED trạng thái tích hợp (IO10)
    gpio_config_t ledCfg = {};
    ledCfg.pin_bit_mask = (1ULL << PIN_STATUS_LED);
    ledCfg.mode = GPIO_MODE_OUTPUT;
    ledCfg.pull_up_en = GPIO_PULLUP_DISABLE;
    ledCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    ledCfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&ledCfg);
    setLedHardware(false);

    // Cấu hình nút nhấn Boot/User tích hợp (IO9, nhấn kéo xuống LOW)
    gpio_config_t btnCfg = {};
    btnCfg.pin_bit_mask = (1ULL << PIN_USER_BTN);
    btnCfg.mode = GPIO_MODE_INPUT;
    btnCfg.pull_up_en = GPIO_PULLUP_ENABLE;
    btnCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    btnCfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&btnCfg);

    xTaskCreate(ledTaskEntry, "status_led", STACK_STATUS_LED, this, PRIO_STATUS_LED, nullptr);
}

void StatusLed::notifyActivity() {
    lastActivityTick_ = xTaskGetTickCount();
}

void StatusLed::notifyError() {
    lastErrorTick_ = xTaskGetTickCount();
}

void StatusLed::setLedHardware(bool on) {
    const int level = (on == STATUS_LED_ACTIVE_HIGH) ? 1 : 0;
    gpio_set_level(PIN_STATUS_LED, level);
}

void StatusLed::ledTaskEntry(void* arg) {
    auto* self = static_cast<StatusLed*>(arg);
    self->runLoop();
}

void StatusLed::runLoop() {
    constexpr uint32_t kPollMs = 20;
    constexpr uint32_t kShortPressMinMs = 40;
    constexpr uint32_t kLongPressMs = 2500;

    uint32_t btnHoldMs = 0;
    bool longPressFired = false;
    uint32_t blinkPhase = 0;

    while (true) {
        const uint32_t nowTick = xTaskGetTickCount();

        // --- 1. Cập nhật trạng thái đèn LED (IO10) ---
        const bool modemOn = isModemOnFn_ ? isModemOnFn_() : true;
        const bool recentError = (lastErrorTick_ != 0) &&
                                 ((nowTick - lastErrorTick_) < pdMS_TO_TICKS(1500));
        const bool recentActivity = (lastActivityTick_ != 0) &&
                                    ((nowTick - lastActivityTick_) < pdMS_TO_TICKS(60));

        bool ledOn = false;
        if (recentError) {
            // Chớp nhanh (~12.5 Hz) trong 1.5s để cảnh báo vừa có lỗi overflow UART
            ledOn = ((blinkPhase / 2) % 2) == 0;
        } else if (!modemOn) {
            // Tắt hẳn khi EG800K đang tắt nguồn
            ledOn = false;
        } else if (recentActivity) {
            // Nháy tắt/bật ngắn khi có gói tin truyền qua cầu nối
            ledOn = ((blinkPhase / 2) % 2) == 0;
        } else {
            // Sáng đứng khi EG800K đang bật nguồn và rỗi
            ledOn = true;
        }
        setLedHardware(ledOn);
        blinkPhase++;

        // --- 2. Đọc nút nhấn người dùng (IO9, mức LOW khi nhấn) ---
        if (gpio_get_level(PIN_USER_BTN) == 0) {
            btnHoldMs += kPollMs;
            if (!longPressFired && btnHoldMs >= kLongPressMs) {
                longPressFired = true;
                if (onLongPress_) {
                    onLongPress_();
                }
            }
        } else {
            if (!longPressFired && btnHoldMs >= kShortPressMinMs) {
                if (onShortPress_) {
                    onShortPress_();
                }
            }
            btnHoldMs = 0;
            longPressFired = false;
        }

        vTaskDelay(pdMS_TO_TICKS(kPollMs));
    }
}
