#include <Arduino.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "bridge_config.h"
#include "modem_ctrl.h"
#include "status_led.h"
#include "uart_bridge.h"
#include "usb_sniffer.h"

namespace {

ModemCtrl  gModemCtrl;
UartBridge gUartBridge;
StatusLed  gStatusLed;
#if BRIDGE_ENABLE_USB_SNIFFER
UsbSniffer gUsbSniffer;
#endif

// Chặn toàn bộ log nội bộ của ESP-IDF để tránh rò rỉ byte rác ra UART0 (EG800K)
int nullLogVprintf(const char* fmt, va_list args) {
    (void)fmt;
    (void)args;
    return 0;
}

}  // namespace

void setup() {
    // Tắt log ESP-IDF ngay từ đầu (không khởi tạo Wi-Fi/BLE để giảm dòng và tránh nhiễu RF 4G/GPS)
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_set_vprintf(nullLogVprintf);

    // 1. Khởi chạy bộ nghe lén & console chẩn đoán qua cổng USB-C (non-blocking)
#if BRIDGE_ENABLE_USB_SNIFFER
    gUsbSniffer.begin(&gUartBridge, &gModemCtrl, BRIDGE_SNIFFER_DEFAULT_ON != 0);
#endif

    // 2. Khởi chạy đèn LED trạng thái (IO10) và nút nhấn người dùng (IO9)
    //    - Nhấn ngắn IO9: bật/tắt USB Sniffer
    //    - Giữ IO9 >= 2.5s: in bảng trạng thái ra USB-C
    gStatusLed.begin(
        []() { return gModemCtrl.isPoweredOn(); },
        []() {
#if BRIDGE_ENABLE_USB_SNIFFER
            gUsbSniffer.toggleEnabled();
#endif
        },
        []() {
#if BRIDGE_ENABLE_USB_SNIFFER
            gUsbSniffer.requestStatusPrint();
#endif
        }
    );

    // 3. Khởi chạy cầu nối UART (UART0 <-> UART1) TRƯỚC khi bật nguồn EG800K
    //    Mặc định chạy 460800 bps; tự nâng EG800K từ 115200 xuất xưởng lên 460800 khi bật nguồn
    gUartBridge.begin(
        BRIDGE_DEFAULT_BAUD,
        [](BridgeDir dir, const uint8_t* data, size_t len) {
#if BRIDGE_ENABLE_USB_SNIFFER
            gUsbSniffer.pushTraffic(dir, data, len);
#else
            (void)dir;
            (void)data;
            (void)len;
#endif
        },
        []() { gStatusLed.notifyActivity(); },
        []() { gStatusLed.notifyError(); },
        [](uint32_t oldBaud, uint32_t newBaud) {
#if BRIDGE_ENABLE_USB_SNIFFER
            gUsbSniffer.logSystem("UART baudrate da chuyen: %lu -> %lu",
                                  static_cast<unsigned long>(oldBaud),
                                  static_cast<unsigned long>(newBaud));
#else
            (void)oldBaud;
            (void)newBaud;
#endif
        },
        [](bool ok, uint32_t detectedBaud, uint32_t targetBaud) {
#if BRIDGE_ENABLE_USB_SNIFFER
            if (ok) {
                if (detectedBaud != targetBaud) {
                    gUsbSniffer.logSystem("Da tu dong nang EG800K: %lu -> %lu bps",
                                          static_cast<unsigned long>(detectedBaud),
                                          static_cast<unsigned long>(targetBaud));
                } else {
                    gUsbSniffer.logSystem("EG800K san sang o %lu bps",
                                          static_cast<unsigned long>(targetBaud));
                }
            } else {
                gUsbSniffer.logSystem("Canh bao: EG800K chua phan hoi khi dong bo %lu bps",
                                      static_cast<unsigned long>(targetBaud));
            }
#else
            (void)ok;
            (void)detectedBaud;
            (void)targetBaud;
#endif
        }
    );

    // 4. Khởi chạy bộ điều khiển nguồn, DTR, Reset và STATUS cho EG800K
    //    - Khi bật nguồn EG800K: tự động đồng bộ baud EG800K lên BRIDGE_DEFAULT_BAUD (460800)
    //    - Khi tắt nguồn / Reset: hủy sync, xả buffer và đưa baudrate về mặc định
    gModemCtrl.begin([](bool poweredOn) {
        if (poweredOn) {
            gUartBridge.requestModemSync();
        } else {
            gUartBridge.cancelModemSync();
            gUartBridge.flushBoth();
            gUartBridge.resetToDefaultBaud();
        }
#if BRIDGE_ENABLE_USB_SNIFFER
        gUsbSniffer.logSystem("Nguon EG800K -> %s", poweredOn ? "ON" : "OFF");
#endif
    });

    // Toàn bộ hệ thống chạy trên các task FreeRTOS chuyên biệt; giải phóng stack của loopTask
    vTaskDelete(nullptr);
}

void loop() {
    // Không bao giờ chạy tới đây
}
