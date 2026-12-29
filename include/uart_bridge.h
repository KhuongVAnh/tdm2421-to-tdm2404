#pragma once

#include <Arduino.h>
#include <driver/uart.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include <functional>

// Chiều truyền dữ liệu qua cầu nối
enum class BridgeDir : uint8_t {
    HostToModem = 0, // Từ MCU ngoài -> EG800K
    ModemToHost = 1, // Từ EG800K -> MCU ngoài
};

// Bộ đếm thống kê hoạt động của cầu nối UART
struct BridgeStats {
    uint32_t baudrate;          // Tốc độ baud hiện tại của cả 2 cổng
    uint32_t hostToModemBytes;  // Tổng số byte truyền chiều Host -> Modem
    uint32_t modemToHostBytes;  // Tổng số byte truyền chiều Modem -> Host
    uint32_t hostOverflows;     // Số lần tràn bộ đệm phía Host (UART1)
    uint32_t modemOverflows;    // Số lần tràn bộ đệm phía Modem (UART0)
    uint32_t autoBaudSwitches;  // Số lần Auto-Baud tự động đổi tốc độ thành công
    bool     modemSynced;       // true nếu EG800K đã phản hồi OK ở baud mục tiêu
    bool     syncInProgress;    // true nếu đang trong quá trình đồng bộ baud với EG800K
};

// Cầu nối UART song công (Full-Duplex) dùng hàng đợi sự kiện ESP-IDF
class UartBridge {
public:
    using TrafficCallback = std::function<void(BridgeDir dir, const uint8_t* data, size_t len)>;
    using EventCallback   = std::function<void()>;
    using BaudCallback    = std::function<void(uint32_t oldBaud, uint32_t newBaud)>;
    using SyncCallback    = std::function<void(bool ok, uint32_t detectedBaud, uint32_t targetBaud)>;

    // Khởi tạo UART0 (EG800K), UART1 (MCU ngoài) và tạo 2 task chuyển tiếp song song
    void begin(uint32_t initialBaud,
               TrafficCallback onTraffic = nullptr,
               EventCallback onActivity = nullptr,
               EventCallback onError = nullptr,
               BaudCallback onBaudChanged = nullptr,
               SyncCallback onSyncDone = nullptr);

    // Đổi tốc độ baud đồng bộ cho cả 2 cổng UART
    bool setBaudrate(uint32_t newBaud);

    // Đưa cầu nối về baud mặc định (BRIDGE_DEFAULT_BAUD) khi modem tắt nguồn hoặc reset
    void resetToDefaultBaud();

    // Yêu cầu tự động dò & nâng baud EG800K (115200 -> BRIDGE_DEFAULT_BAUD) sau khi bật nguồn
    void requestModemSync();

    // Hủy quá trình đồng bộ nếu EG800K bị tắt nguồn đột ngột
    void cancelModemSync();

    // Xóa sạch dữ liệu rác còn tồn trong bộ đệm nhận của cả 2 cổng
    void flushBoth();

    // Gửi dữ liệu trực tiếp xuống EG800K (dùng để test AT từ console USB-C)
    void injectToModem(const uint8_t* data, size_t len);

    // Lấy bản sao thống kê hiện tại
    BridgeStats getStats() const;

    // Kiểm tra tốc độ baud có nằm trong danh sách hỗ trợ chuẩn hay không
    static bool isSupportedBaud(uint32_t baud);

private:
    void installUart(uart_port_t port, gpio_num_t txPin, gpio_num_t rxPin,
                     uint32_t baud, QueueHandle_t* outQueue);

    static void hostToModemTaskEntry(void* arg);
    static void modemToHostTaskEntry(void* arg);

    void runHostToModem();
    void runModemToHost();

    // Bộ theo dõi chuỗi AT+IPR=<baud> và phản hồi OK cho tính năng Auto-Baud
    void inspectHostForAutoBaud(const uint8_t* data, size_t len);
    void inspectModemForAutoBaud(const uint8_t* data, size_t len);

    // Tự động dò và nâng baud EG800K khi mới cấp nguồn (chỉ chạy trong taskModemToHost để tránh race)
    void performModemBaudSync();
    bool probeModemAt(uint32_t baud, uint32_t waitMs);
    bool waitModemOk(uint32_t timeoutMs);
    bool isSyncActive() const;
    bool takeSyncRequest();

    enum class SyncState : uint8_t {
        Idle = 0,
        Requested = 1,
        Running = 2,
    };

    QueueHandle_t hostQueue_ = nullptr;
    QueueHandle_t modemQueue_ = nullptr;
    SemaphoreHandle_t baudMutex_ = nullptr;
    SemaphoreHandle_t modemTxMutex_ = nullptr;
    mutable portMUX_TYPE syncMux_ = portMUX_INITIALIZER_UNLOCKED;

    TrafficCallback onTraffic_;
    EventCallback onActivity_;
    EventCallback onError_;
    BaudCallback onBaudChanged_;
    SyncCallback onSyncDone_;

    volatile bool initialized_ = false;
    volatile uint32_t currentBaud_ = 460800;
    volatile uint32_t hostToModemBytes_ = 0;
    volatile uint32_t modemToHostBytes_ = 0;
    volatile uint32_t hostOverflows_ = 0;
    volatile uint32_t modemOverflows_ = 0;
    volatile uint32_t autoBaudSwitches_ = 0;

    volatile SyncState syncState_ = SyncState::Idle;
    volatile bool syncAbort_ = false;
    volatile bool modemSynced_ = false;

    // Trạng thái bộ phân tích cú pháp Auto-Baud
    char hostCmdBuf_[48] = {};
    size_t hostCmdLen_ = 0;
    bool hostCmdOverflow_ = false;

    char modemRespBuf_[32] = {};
    size_t modemRespLen_ = 0;

    volatile uint32_t pendingBaud_ = 0;
    volatile uint32_t pendingBaudTick_ = 0;
};
