#pragma once

#include <Arduino.h>
#include <functional>

// Quản lý đèn LED trạng thái (IO10) và nút nhấn người dùng (IO9) trên TDM2421
class StatusLed {
public:
    using ButtonCallback = std::function<void()>;

    // Khởi tạo LED, nút nhấn và task cập nhật nền
    void begin(std::function<bool()> isModemOnFn,
               ButtonCallback onShortPress = nullptr,
               ButtonCallback onLongPress = nullptr);

    // Báo có dữ liệu UART chạy qua (nhẹ, gọi an toàn từ các task UART)
    void notifyActivity();

    // Báo xảy ra lỗi tràn bộ đệm (overflow) để nháy LED cảnh báo
    void notifyError();

private:
    static void ledTaskEntry(void* arg);
    void setLedHardware(bool on);
    void runLoop();

    std::function<bool()> isModemOnFn_;
    ButtonCallback onShortPress_;
    ButtonCallback onLongPress_;

    volatile uint32_t lastActivityTick_ = 0;
    volatile uint32_t lastErrorTick_ = 0;
};
