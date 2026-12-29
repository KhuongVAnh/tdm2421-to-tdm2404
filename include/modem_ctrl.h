#pragma once

#include <Arduino.h>
#include <functional>

// Quản lý các chân điều khiển phần cứng của EG800K (Nguồn, DTR, Reset, Status)
class ModemCtrl {
public:
    using PowerEventCallback = std::function<void(bool poweredOn)>;

    // Khởi tạo GPIO, ngắt DTR và task giám sát nguồn/reset
    void begin(PowerEventCallback onPowerChanged = nullptr);

    // Yêu cầu bật/tắt nguồn EG800K bằng phần mềm (dùng cho console USB-C)
    void setPower(bool on);

    // Yêu cầu thực hiện chu kỳ cắt nguồn 500ms rồi bật lại (Hard Reset)
    void triggerReset();

    // Kiểm tra EG800K hiện đang bật hay tắt nguồn
    bool isPoweredOn() const;

    // Đọc mức logic hiện tại của chân SIM DTR (IO0)
    bool getDtrLevel() const;

private:
    // Hàm ngắt (IRAM) phản xạ tức thì chân DTR ngoài (IO4) sang SIM DTR (IO0)
    static void IRAM_ATTR dtrIsrHandler(void* arg);
    static void ctrlTaskEntry(void* arg);

    // Xuất mức điện áp thực tế ra chân IO2 (nguồn SIM) và IO1 (chân STATUS)
    void applyPowerHardware(bool on);
    void runCtrlLoop();

    PowerEventCallback onPowerChanged_;
    volatile bool poweredOn_ = false;
    volatile bool dtrLevel_ = true;
    volatile bool resetRequested_ = false;
    volatile int8_t pendingPowerCmd_ = -1;  // -1 = không có lệnh, 0 = tắt, 1 = bật
};
