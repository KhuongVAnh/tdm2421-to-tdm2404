#pragma once

#include <Arduino.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include "modem_ctrl.h"
#include "uart_bridge.h"

// Công cụ nghe lén dữ liệu (Live Sniffer) và bảng lệnh chẩn đoán qua cổng USB-C
class UsbSniffer {
public:
    // Khởi tạo USB Serial CDC, hàng đợi gói tin và task in log ưu tiên thấp
    void begin(UartBridge* bridge, ModemCtrl* modemCtrl, bool defaultEnabled);

    // Đẩy dữ liệu vào hàng đợi không chặn (non-blocking): đầy thì bỏ qua để không làm chậm UART
    void pushTraffic(BridgeDir dir, const uint8_t* data, size_t len);

    void setEnabled(bool enabled);
    bool toggleEnabled();
    bool isEnabled() const;

    // In thông báo sự kiện hệ thống có tiền tố [SYS]
    void logSystem(const char* fmt, ...);

    // Đánh dấu yêu cầu in bảng trạng thái (an toàn để gọi từ task khác)
    void requestStatusPrint();

private:
    enum class PacketKind : uint8_t {
        Traffic = 0, // Lưu lượng UART [H->M] / [M->H]
        SysLog  = 1, // Thông báo hệ thống [SYS]
    };

    struct SniffPacket {
        PacketKind kind;
        BridgeDir dir;
        uint8_t len;
        uint8_t data[128];
    };

    static void snifferTaskEntry(void* arg);
    void runLoop();
    void printPacket(const SniffPacket& pkt);
    void pollUsbCommands();
    void handleCommand(char* line);
    void printStatus();
    void printHelp();

    UartBridge* bridge_ = nullptr;
    ModemCtrl* modemCtrl_ = nullptr;
    QueueHandle_t queue_ = nullptr;

    volatile bool enabled_ = false;
    volatile bool statusRequested_ = false;
    volatile uint32_t droppedPackets_ = 0;

    int8_t lastPrintedDir_ = -1;
    uint32_t lastPrintTick_ = 0;

    char cmdBuf_[128] = {};
    size_t cmdLen_ = 0;
};
