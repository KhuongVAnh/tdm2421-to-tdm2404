#pragma once

#include <Arduino.h>
#include <driver/gpio.h>
#include <driver/uart.h>

// ============================================================================
// Sơ đồ chân phần cứng TDM2421 (ESP32-C3FH4 + Quectel EG800K)
// ============================================================================

// --- Các chân nội bộ nối cố định trên PCB TDM2421 (ESP32-C3 <-> EG800K) ---
constexpr gpio_num_t PIN_MODEM_UART_TX = GPIO_NUM_21;  // ESP32-C3 TXD -> EG800K RX
constexpr gpio_num_t PIN_MODEM_UART_RX = GPIO_NUM_20;  // ESP32-C3 RXD <- EG800K TX
constexpr gpio_num_t PIN_MODEM_PWR_EN  = GPIO_NUM_2;   // Điều khiển nguồn SIM (LOW = tắt nguồn)
constexpr gpio_num_t PIN_MODEM_DTR     = GPIO_NUM_0;   // Chân SIM DTR (đánh thức chế độ ngủ)
constexpr gpio_num_t PIN_USER_BTN      = GPIO_NUM_9;   // Nút Boot/User tích hợp trên mạch (mức LOW khi nhấn)
constexpr gpio_num_t PIN_STATUS_LED    = GPIO_NUM_10;  // Đèn LED trạng thái tích hợp trên mạch

// --- Các chân Header ngoài (thứ tự vật lý: VCC | GND | IO7 | IO6 | IO5 | IO8 | IO4 | IO3 | IO1) ---
// Cụm chính (nằm ngay sát VCC & GND): dùng dây bẹ 4 hoặc 5 chân liền nhau
constexpr gpio_num_t PIN_HOST_UART_TX  = GPIO_NUM_7;   // Bridge TX -> RX của MCU ngoài (đóng vai trò EG800K TX)
constexpr gpio_num_t PIN_HOST_UART_RX  = GPIO_NUM_6;   // Bridge RX <- TX của MCU ngoài (đóng vai trò EG800K RX)
constexpr gpio_num_t PIN_EXT_PWRKEY    = GPIO_NUM_5;   // Ngõ vào điều khiển nguồn từ MCU ngoài (INPUT_PULLUP)
// GPIO_NUM_8 cố tình để trống (strapping pin boot của ESP32-C3, tránh bị kéo LOW khi khởi động)
// Cụm phụ (các chân điều khiển nâng cao, không bắt buộc nối)
constexpr gpio_num_t PIN_EXT_DTR       = GPIO_NUM_4;   // Ngõ vào DTR từ MCU ngoài -> phản xạ sang PIN_MODEM_DTR
constexpr gpio_num_t PIN_EXT_RESET_N   = GPIO_NUM_3;   // Ngõ vào Reset mức LOW từ MCU ngoài -> tắt/bật lại nguồn EG800K
constexpr gpio_num_t PIN_EXT_STATUS    = GPIO_NUM_1;   // Ngõ ra báo trạng thái cho MCU ngoài (HIGH = EG800K đang bật)

// ============================================================================
// Cực tính tín hiệu (Signal Polarities)
// ============================================================================
constexpr bool MODEM_PWR_ACTIVE_HIGH  = true;  // TDM2421: LOW = Tắt nguồn, HIGH = Bật nguồn
constexpr bool STATUS_LED_ACTIVE_HIGH = true;  // Đổi thành false nếu lô mạch của bạn dùng LED kích mức LOW

// ============================================================================
// Chế độ điều khiển nguồn cho chân PIN_EXT_PWRKEY (IO5)
// ============================================================================
// PWR_MODE_DIRECT (mặc định):
//   IO5 dùng INPUT_PULLUP. Khi để hở (HIGH) => EG800K tự động bật nguồn lúc khởi động.
//   MCU ngoài kéo IO5 xuống LOW => tắt EG800K; đưa lên HIGH => bật EG800K.
//
// PWR_MODE_PWRKEY_EMU:
//   Giả lập đúng hành vi xung PWRKEY theo datasheet Quectel EG800K:
//   MCU ngoài kéo IO5 xuống LOW >= 500ms rồi thả => bật nguồn (khi đang tắt),
//   MCU ngoài kéo IO5 xuống LOW >= 650ms rồi thả => tắt nguồn (khi đang bật).
#define PWR_MODE_DIRECT      1
#define PWR_MODE_PWRKEY_EMU  2

#ifndef BRIDGE_PWR_MODE
#define BRIDGE_PWR_MODE PWR_MODE_DIRECT
#endif

// Các ngưỡng thời gian lọc nhiễu và tạo xung (mili-giây)
constexpr uint32_t PWR_DEBOUNCE_MS             = 20;   // Thời gian chống dội chân IO5
constexpr uint32_t PWRKEY_ON_MIN_MS            = 500;  // Độ rộng xung LOW tối thiểu để bật (chế độ PWRKEY_EMU)
constexpr uint32_t PWRKEY_OFF_MIN_MS           = 650;  // Độ rộng xung LOW tối thiểu để tắt (chế độ PWRKEY_EMU)
constexpr uint32_t RESET_HOLD_MIN_MS           = 100;  // Thời gian giữ LOW trên IO3 để xác nhận lệnh Reset
constexpr uint32_t RESET_POWER_OFF_DURATION_MS = 500;  // Thời gian ngắt nguồn EG800K khi thực hiện Hard Reset

// ============================================================================
// Cấu hình cầu nối UART (ESP-IDF Event-Driven)
// ============================================================================
constexpr uart_port_t MODEM_UART_PORT    = UART_NUM_0; // Cổng UART0 nối nội bộ với EG800K
constexpr uart_port_t HOST_UART_PORT     = UART_NUM_1; // Cổng UART1 nối ra Header (MCU ngoài)

constexpr uint32_t BRIDGE_DEFAULT_BAUD   = 460800;     // Baudrate mặc định của cầu nối (phía MCU ngoài và EG800K sau khi sync)
constexpr uint32_t MODEM_FACTORY_BAUD    = 115200;     // Baudrate xuất xưởng của Quectel EG800K (dùng để tự nâng lên 460800)
constexpr int      UART_RX_BUF_SIZE      = 8192;       // Bộ đệm nhận 8 KB chống tràn khi chạy PPPoS / tải HTTP
constexpr int      UART_TX_BUF_SIZE      = 4096;       // Bộ đệm truyền 4 KB
constexpr int      UART_EVENT_QUEUE_LEN  = 32;         // Độ dài hàng đợi sự kiện UART
constexpr size_t   UART_CHUNK_SIZE       = 512;        // Kích thước mỗi block đọc/ghi
constexpr uint8_t  UART_RX_FULL_THRESH   = 64;         // Ngắt ngay khi FIFO nhận đủ 64 byte (tối ưu thông lượng)
constexpr uint8_t  UART_RX_TOUT_THRESH   = 2;          // Hoặc ngắt sau 2 chu kỳ ký tự rỗi (~170us @ 115200)

// ============================================================================
// Bật / Tắt tính năng mở rộng
// ============================================================================
#ifndef BRIDGE_AUTO_SYNC_MODEM_BAUD
#define BRIDGE_AUTO_SYNC_MODEM_BAUD 1 // 1 = Tự động nâng EG800K từ 115200 lên BRIDGE_DEFAULT_BAUD khi bật nguồn
#endif

constexpr uint8_t  MODEM_SYNC_MAX_RETRIES = 15; // Số lần thử đồng bộ tối đa khi EG800K vừa khởi động (~6-8s)

#ifndef BRIDGE_ENABLE_AUTO_BAUD
#define BRIDGE_ENABLE_AUTO_BAUD 1   // 1 = Tự động bắt lệnh AT+IPR=<baud> để đổi baud đồng bộ 2 cổng
#endif

#ifndef BRIDGE_ENABLE_USB_SNIFFER
#define BRIDGE_ENABLE_USB_SNIFFER 1 // 1 = Bật console debug & nghe lén luồng dữ liệu qua cổng USB-C
#endif

#ifndef BRIDGE_SNIFFER_DEFAULT_ON
#define BRIDGE_SNIFFER_DEFAULT_ON 1 // 1 = Bật sẵn in log Sniffer khi khởi động (có thể tắt bằng nút IO9)
#endif

constexpr uint32_t AUTO_BAUD_CONFIRM_TIMEOUT_MS = 500; // Thời gian chờ EG800K trả "OK" sau lệnh AT+IPR

// Mức ưu tiên và dung lượng stack cho các task FreeRTOS
constexpr UBaseType_t PRIO_UART_BRIDGE  = 5;    // Ưu tiên cao nhất cho cầu nối dữ liệu UART
constexpr UBaseType_t PRIO_MODEM_CTRL   = 3;    // Điều khiển nguồn / Reset
constexpr UBaseType_t PRIO_STATUS_LED   = 2;    // LED trạng thái và nút nhấn
constexpr UBaseType_t PRIO_USB_SNIFFER  = 1;    // Ưu tiên thấp nhất để không bao giờ ảnh hưởng cầu nối

constexpr uint32_t STACK_UART_BRIDGE    = 4096;
constexpr uint32_t STACK_MODEM_CTRL     = 2560;
constexpr uint32_t STACK_STATUS_LED     = 2048;
constexpr uint32_t STACK_USB_SNIFFER    = 4096;
