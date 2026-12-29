#include "modem_ctrl.h"
#include "bridge_config.h"

#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

// Ngắt cạnh thay đổi trên chân DTR ngoài (IO4): sao chép ngay sang chân DTR của EG800K (IO0)
void IRAM_ATTR ModemCtrl::dtrIsrHandler(void* arg) {
    auto* self = static_cast<ModemCtrl*>(arg);
    const int level = gpio_get_level(PIN_EXT_DTR);
    gpio_set_level(PIN_MODEM_DTR, level);
    if (self != nullptr) {
        self->dtrLevel_ = (level != 0);
    }
}

void ModemCtrl::begin(PowerEventCallback onPowerChanged) {
    onPowerChanged_ = std::move(onPowerChanged);

    // 1. Cấu hình các chân ngõ vào từ MCU ngoài kèm điện trở kéo lên nội bộ (an toàn khi để hở)
    gpio_config_t inCfg = {};
    inCfg.pin_bit_mask = (1ULL << PIN_EXT_PWRKEY) |
                         (1ULL << PIN_EXT_DTR) |
                         (1ULL << PIN_EXT_RESET_N);
    inCfg.mode = GPIO_MODE_INPUT;
    inCfg.pull_up_en = GPIO_PULLUP_ENABLE;
    inCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    inCfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&inCfg);

    // 2. Cấu hình các chân ngõ ra (Nguồn SIM, DTR của SIM, chân báo STATUS ra MCU ngoài)
    gpio_config_t outCfg = {};
    outCfg.pin_bit_mask = (1ULL << PIN_MODEM_PWR_EN) |
                          (1ULL << PIN_MODEM_DTR) |
                          (1ULL << PIN_EXT_STATUS);
    outCfg.mode = GPIO_MODE_OUTPUT;
    outCfg.pull_up_en = GPIO_PULLUP_DISABLE;
    outCfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    outCfg.intr_type = GPIO_INTR_DISABLE;
    gpio_config(&outCfg);

    // 3. Đồng bộ trạng thái DTR ban đầu và gắn ngắt phản xạ tức thì (IO4 -> IO0)
    const int initDtr = gpio_get_level(PIN_EXT_DTR);
    dtrLevel_ = (initDtr != 0);
    gpio_set_level(PIN_MODEM_DTR, initDtr);
    esp_err_t isrErr = gpio_install_isr_service(0);
    if (isrErr == ESP_OK || isrErr == ESP_ERR_INVALID_STATE) {
        gpio_set_intr_type(PIN_EXT_DTR, GPIO_INTR_ANYEDGE);
        gpio_isr_handler_add(PIN_EXT_DTR, dtrIsrHandler, this);
    }

    // 4. Thiết lập trạng thái nguồn ban đầu cho EG800K theo chế độ đã chọn trong bridge_config.h
#if BRIDGE_PWR_MODE == PWR_MODE_DIRECT
    const bool initialOn = (gpio_get_level(PIN_EXT_PWRKEY) == 1);
    applyPowerHardware(initialOn);
#else
    applyPowerHardware(false);
#endif

    // 5. Khởi chạy task nền giám sát chân nguồn (chống dội) và chân Reset cứng
    xTaskCreate(ctrlTaskEntry, "modem_ctrl", STACK_MODEM_CTRL, this, PRIO_MODEM_CTRL, nullptr);
}

void ModemCtrl::applyPowerHardware(bool on) {
    const int pwrPinLevel = (on == MODEM_PWR_ACTIVE_HIGH) ? 1 : 0;
    gpio_set_level(PIN_MODEM_PWR_EN, pwrPinLevel);
    gpio_set_level(PIN_EXT_STATUS, on ? 1 : 0);

    const bool changed = (poweredOn_ != on);
    poweredOn_ = on;

    if (changed && onPowerChanged_) {
        onPowerChanged_(on);
    }
}

void ModemCtrl::setPower(bool on) {
    pendingPowerCmd_ = on ? 1 : 0;
}

void ModemCtrl::triggerReset() {
    resetRequested_ = true;
}

bool ModemCtrl::isPoweredOn() const {
    return poweredOn_;
}

bool ModemCtrl::getDtrLevel() const {
    return dtrLevel_;
}

void ModemCtrl::ctrlTaskEntry(void* arg) {
    auto* self = static_cast<ModemCtrl*>(arg);
    self->runCtrlLoop();
}

void ModemCtrl::runCtrlLoop() {
    constexpr uint32_t kPollMs = 10;

    // Biến theo dõi chống dội cho chân PWRKEY (IO5)
    int lastRawPwr = gpio_get_level(PIN_EXT_PWRKEY);
    int stablePwr = lastRawPwr;
    uint32_t pwrStableMs = 0;
#if BRIDGE_PWR_MODE == PWR_MODE_PWRKEY_EMU
    bool pwrPulseActive = false;
    uint32_t pwrLowHoldMs = 0;
#endif

    // Bộ đếm thời gian giữ mức LOW của chân RESET_N (IO3)
    uint32_t resetLowMs = 0;

    while (true) {
        // --- 1. Xử lý lệnh bật/tắt nguồn từ phần mềm (VD: lệnh !pwr trên console USB-C) ---
        if (pendingPowerCmd_ != -1) {
            const bool targetOn = (pendingPowerCmd_ == 1);
            pendingPowerCmd_ = -1;
            applyPowerHardware(targetOn);
        }

        // --- 2. Xử lý Reset cứng từ chân IO3 hoặc lệnh !pwr reset ---
        const bool resetPinLow = (gpio_get_level(PIN_EXT_RESET_N) == 0);
        if (resetPinLow) {
            resetLowMs += kPollMs;
        } else {
            resetLowMs = 0;
        }

        if (resetRequested_ || resetLowMs >= RESET_HOLD_MIN_MS) {
            resetRequested_ = false;
            const bool wasPowered = poweredOn_;

            // Ngắt nguồn EG800K ngay lập tức
            applyPowerHardware(false);
            vTaskDelay(pdMS_TO_TICKS(RESET_POWER_OFF_DURATION_MS));

            // Nếu chân RESET_N bên ngoài vẫn đang bị giữ LOW thì giữ modem tắt cho đến khi thả ra
            while (gpio_get_level(PIN_EXT_RESET_N) == 0) {
                vTaskDelay(pdMS_TO_TICKS(kPollMs));
            }
            resetLowMs = 0;

            // Cấp nguồn lại cho EG800K sau khi kết thúc chu kỳ Reset
#if BRIDGE_PWR_MODE == PWR_MODE_DIRECT
            const bool shouldTurnOn = wasPowered ? (gpio_get_level(PIN_EXT_PWRKEY) == 1) : true;
#else
            (void)wasPowered;
            const bool shouldTurnOn = true;
#endif
            applyPowerHardware(shouldTurnOn);
            continue;
        }

        // --- 3. Giám sát chân nguồn ngoài PWRKEY (IO5) có chống dội ---
        const int rawPwr = gpio_get_level(PIN_EXT_PWRKEY);
        if (rawPwr == lastRawPwr) {
            if (pwrStableMs < 10000) {
                pwrStableMs += kPollMs;
            }
        } else {
            lastRawPwr = rawPwr;
            pwrStableMs = 0;
        }

        if (pwrStableMs >= PWR_DEBOUNCE_MS && rawPwr != stablePwr) {
            stablePwr = rawPwr;

#if BRIDGE_PWR_MODE == PWR_MODE_DIRECT
            // Chế độ trực tiếp: HIGH = Bật nguồn, LOW = Tắt nguồn
            applyPowerHardware(stablePwr == 1);
#else
            // Chế độ giả lập xung PWRKEY chuẩn Quectel (kích mức LOW rồi thả)
            if (stablePwr == 0) {
                pwrPulseActive = true;
                pwrLowHoldMs = PWR_DEBOUNCE_MS;
            } else if (pwrPulseActive) {
                pwrPulseActive = false;
                if (!poweredOn_ && pwrLowHoldMs >= PWRKEY_ON_MIN_MS) {
                    applyPowerHardware(true);
                } else if (poweredOn_ && pwrLowHoldMs >= PWRKEY_OFF_MIN_MS) {
                    applyPowerHardware(false);
                }
                pwrLowHoldMs = 0;
            }
#endif
        }

#if BRIDGE_PWR_MODE == PWR_MODE_PWRKEY_EMU
        if (pwrPulseActive && stablePwr == 0 && pwrLowHoldMs < 10000) {
            pwrLowHoldMs += kPollMs;
        }
#endif

        vTaskDelay(pdMS_TO_TICKS(kPollMs));
    }
}
