#include "uart_bridge.h"
#include "bridge_config.h"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <driver/gpio.h>
#include <freertos/task.h>

bool UartBridge::isSupportedBaud(uint32_t baud) {
    static constexpr uint32_t kAllowedBauds[] = {
        9600, 19200, 38400, 57600, 115200, 230400, 460800, 921600
    };
    for (uint32_t allowed : kAllowedBauds) {
        if (baud == allowed) {
            return true;
        }
    }
    return false;
}

void UartBridge::begin(uint32_t initialBaud,
                       TrafficCallback onTraffic,
                       EventCallback onActivity,
                       EventCallback onError,
                       BaudCallback onBaudChanged,
                       SyncCallback onSyncDone) {
    onTraffic_ = std::move(onTraffic);
    onActivity_ = std::move(onActivity);
    onError_ = std::move(onError);
    onBaudChanged_ = std::move(onBaudChanged);
    onSyncDone_ = std::move(onSyncDone);
    currentBaud_ = isSupportedBaud(initialBaud) ? initialBaud : BRIDGE_DEFAULT_BAUD;

    baudMutex_ = xSemaphoreCreateMutex();
    modemTxMutex_ = xSemaphoreCreateMutex();

    // Cài đặt 2 cổng UART phần cứng (UART0 <-> EG800K, UART1 <-> MCU ngoài)
    installUart(MODEM_UART_PORT, PIN_MODEM_UART_TX, PIN_MODEM_UART_RX, currentBaud_, &modemQueue_);
    installUart(HOST_UART_PORT, PIN_HOST_UART_TX, PIN_HOST_UART_RX, currentBaud_, &hostQueue_);
    initialized_ = true;

    // Tạo 2 task song song cho 2 chiều truyền nhận (Full-Duplex)
    xTaskCreate(hostToModemTaskEntry, "uart_h2m", STACK_UART_BRIDGE, this, PRIO_UART_BRIDGE, nullptr);
    xTaskCreate(modemToHostTaskEntry, "uart_m2h", STACK_UART_BRIDGE, this, PRIO_UART_BRIDGE, nullptr);
}

void UartBridge::installUart(uart_port_t port, gpio_num_t txPin, gpio_num_t rxPin,
                             uint32_t baud, QueueHandle_t* outQueue) {
    // Gỡ driver cũ nếu đã từng cài trước đó để tránh xung đột
    if (uart_is_driver_installed(port)) {
        uart_driver_delete(port);
    }

    uart_config_t cfg = {};
    cfg.baud_rate = static_cast<int>(baud);
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.rx_flow_ctrl_thresh = 0;
    cfg.source_clk = UART_SCLK_APB;

    ESP_ERROR_CHECK(uart_driver_install(port, UART_RX_BUF_SIZE, UART_TX_BUF_SIZE,
                                        UART_EVENT_QUEUE_LEN, outQueue, 0));
    ESP_ERROR_CHECK(uart_param_config(port, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(port, txPin, rxPin, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));

    // Bật kéo lên nội bộ cho chân RX để tránh nhiễu tạo byte rác khi MCU ngoài tắt nguồn hoặc rút dây
    gpio_set_pull_mode(rxPin, GPIO_PULLUP_ONLY);

    // Tinh chỉnh ngưỡng ngắt FIFO đầy và timeout rỗi để vừa phản hồi AT nhanh (<0.3ms) vừa chạy stream mượt
    uart_set_rx_full_threshold(port, UART_RX_FULL_THRESH);
    uart_set_rx_timeout(port, UART_RX_TOUT_THRESH);
    uart_flush_input(port);
}

bool UartBridge::setBaudrate(uint32_t newBaud) {
    if (!initialized_ || !isSupportedBaud(newBaud)) {
        return false;
    }

    if (baudMutex_ != nullptr) {
        xSemaphoreTake(baudMutex_, portMAX_DELAY);
    }

    const uint32_t oldBaud = currentBaud_;
    if (oldBaud != newBaud) {
        uart_set_baudrate(MODEM_UART_PORT, newBaud);
        uart_set_baudrate(HOST_UART_PORT, newBaud);
        currentBaud_ = newBaud;
    }

    if (baudMutex_ != nullptr) {
        xSemaphoreGive(baudMutex_);
    }

    if (oldBaud != newBaud && onBaudChanged_) {
        onBaudChanged_(oldBaud, newBaud);
    }
    return true;
}

void UartBridge::resetToDefaultBaud() {
    pendingBaud_ = 0;
    hostCmdLen_ = 0;
    hostCmdOverflow_ = false;
    modemRespLen_ = 0;
    setBaudrate(BRIDGE_DEFAULT_BAUD);
}

bool UartBridge::isSyncActive() const {
    portENTER_CRITICAL(&syncMux_);
    const bool active = (syncState_ != SyncState::Idle);
    portEXIT_CRITICAL(&syncMux_);
    return active;
}

bool UartBridge::takeSyncRequest() {
    portENTER_CRITICAL(&syncMux_);
    if (syncState_ == SyncState::Requested) {
        syncState_ = SyncState::Running;
        portEXIT_CRITICAL(&syncMux_);
        return true;
    }
    portEXIT_CRITICAL(&syncMux_);
    return false;
}

void UartBridge::requestModemSync() {
#if BRIDGE_AUTO_SYNC_MODEM_BAUD
    if (!initialized_) {
        return;
    }
    portENTER_CRITICAL(&syncMux_);
    syncAbort_ = false;
    modemSynced_ = false;
    if (syncState_ == SyncState::Idle) {
        syncState_ = SyncState::Requested;
    }
    portEXIT_CRITICAL(&syncMux_);
#endif
}

void UartBridge::cancelModemSync() {
    portENTER_CRITICAL(&syncMux_);
    syncAbort_ = true;
    modemSynced_ = false;
    // Nếu chưa kịp chạy vào performModemBaudSync() thì trả ngay về Idle, tránh kẹt cờ vĩnh viễn
    if (syncState_ == SyncState::Requested) {
        syncState_ = SyncState::Idle;
    }
    portEXIT_CRITICAL(&syncMux_);
}

void UartBridge::flushBoth() {
    if (!initialized_) {
        return;
    }
    uart_flush_input(MODEM_UART_PORT);
    uart_flush_input(HOST_UART_PORT);
}

void UartBridge::injectToModem(const uint8_t* data, size_t len) {
    if (!initialized_ || isSyncActive() || data == nullptr || len == 0) {
        return;
    }
    if (modemTxMutex_ != nullptr) {
        xSemaphoreTake(modemTxMutex_, portMAX_DELAY);
    }
    uart_write_bytes(MODEM_UART_PORT, reinterpret_cast<const char*>(data), len);
    hostToModemBytes_ += static_cast<uint32_t>(len);
#if BRIDGE_ENABLE_AUTO_BAUD
    inspectHostForAutoBaud(data, len);
#endif
    if (modemTxMutex_ != nullptr) {
        xSemaphoreGive(modemTxMutex_);
    }

    if (onActivity_) {
        onActivity_();
    }
    if (onTraffic_) {
        onTraffic_(BridgeDir::HostToModem, data, len);
    }
}

BridgeStats UartBridge::getStats() const {
    BridgeStats s;
    s.baudrate = currentBaud_;
    s.hostToModemBytes = hostToModemBytes_;
    s.modemToHostBytes = modemToHostBytes_;
    s.hostOverflows = hostOverflows_;
    s.modemOverflows = modemOverflows_;
    s.autoBaudSwitches = autoBaudSwitches_;
    s.modemSynced = modemSynced_;
    s.syncInProgress = isSyncActive();
    return s;
}

void UartBridge::hostToModemTaskEntry(void* arg) {
    auto* self = static_cast<UartBridge*>(arg);
    self->runHostToModem();
}

void UartBridge::modemToHostTaskEntry(void* arg) {
    auto* self = static_cast<UartBridge*>(arg);
    self->runModemToHost();
}

// Task chuyển tiếp chiều MCU ngoài (UART1) -> EG800K (UART0)
void UartBridge::runHostToModem() {
    uint8_t buf[UART_CHUNK_SIZE];
    uart_event_t evt;

    while (true) {
        // Nếu đang đồng bộ baud EG800K lúc khởi động, tạm giữ dữ liệu Host trong RX buffer 8KB của UART1
        if (isSyncActive()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        if (xQueueReceive(hostQueue_, &evt, pdMS_TO_TICKS(50)) != pdTRUE) {
            continue;
        }

        // Kiểm tra lại sau khi vừa thức dậy tránh ghi chồng khi sync vừa bắt đầu
        while (isSyncActive()) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }

        switch (evt.type) {
            case UART_DATA: {
                // Đọc trọn toàn bộ dữ liệu đang nằm trong ring buffer theo từng block lớn
                size_t avail = 0;
                while (uart_get_buffered_data_len(HOST_UART_PORT, &avail) == ESP_OK && avail > 0) {
                    const size_t toRead = (avail > sizeof(buf)) ? sizeof(buf) : avail;
                    const int n = uart_read_bytes(HOST_UART_PORT, buf, toRead, 0);
                    if (n <= 0) {
                        break;
                    }
                    if (modemTxMutex_ != nullptr) {
                        xSemaphoreTake(modemTxMutex_, portMAX_DELAY);
                    }
                    uart_write_bytes(MODEM_UART_PORT, reinterpret_cast<const char*>(buf), n);
                    hostToModemBytes_ += static_cast<uint32_t>(n);
#if BRIDGE_ENABLE_AUTO_BAUD
                    inspectHostForAutoBaud(buf, static_cast<size_t>(n));
#endif
                    if (modemTxMutex_ != nullptr) {
                        xSemaphoreGive(modemTxMutex_);
                    }

                    if (onActivity_) {
                        onActivity_();
                    }
                    if (onTraffic_) {
                        onTraffic_(BridgeDir::HostToModem, buf, static_cast<size_t>(n));
                    }
                }
                break;
            }
            case UART_FIFO_OVF:
            case UART_BUFFER_FULL:
                hostOverflows_++;
                uart_flush_input(HOST_UART_PORT);
                xQueueReset(hostQueue_);
                if (onError_) {
                    onError_();
                }
                break;
            default:
                break;
        }
    }
}

// Task chuyển tiếp chiều EG800K (UART0) -> MCU ngoài (UART1)
void UartBridge::runModemToHost() {
    uint8_t buf[UART_CHUNK_SIZE];
    uart_event_t evt;

    while (true) {
        if (takeSyncRequest()) {
            performModemBaudSync();
            continue;
        }

        if (xQueueReceive(modemQueue_, &evt, pdMS_TO_TICKS(50)) != pdTRUE) {
            continue;
        }

        if (takeSyncRequest()) {
            performModemBaudSync();
            continue;
        }

        switch (evt.type) {
            case UART_DATA: {
                size_t avail = 0;
                while (uart_get_buffered_data_len(MODEM_UART_PORT, &avail) == ESP_OK && avail > 0) {
                    const size_t toRead = (avail > sizeof(buf)) ? sizeof(buf) : avail;
                    const int n = uart_read_bytes(MODEM_UART_PORT, buf, toRead, 0);
                    if (n <= 0) {
                        break;
                    }
                    uart_write_bytes(HOST_UART_PORT, reinterpret_cast<const char*>(buf), n);
                    modemToHostBytes_ += static_cast<uint32_t>(n);

                    if (onActivity_) {
                        onActivity_();
                    }
                    if (onTraffic_) {
                        onTraffic_(BridgeDir::ModemToHost, buf, static_cast<size_t>(n));
                    }
#if BRIDGE_ENABLE_AUTO_BAUD
                    inspectModemForAutoBaud(buf, static_cast<size_t>(n));
#endif
                }
                break;
            }
            case UART_FIFO_OVF:
            case UART_BUFFER_FULL:
                modemOverflows_++;
                uart_flush_input(MODEM_UART_PORT);
                xQueueReset(modemQueue_);
                if (onError_) {
                    onError_();
                }
                break;
            default:
                break;
        }
    }
}

// Bắt lệnh đổi baud "AT+IPR=<baud>" từ MCU ngoài (không phân biệt hoa/thường, không can thiệp dữ liệu)
void UartBridge::inspectHostForAutoBaud(const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        const char c = static_cast<char>(data[i]);
        if (c == '\r' || c == '\n') {
            if (!hostCmdOverflow_ && hostCmdLen_ >= 8) {
                hostCmdBuf_[hostCmdLen_] = '\0';

                // Kiểm tra khớp tiền tố "AT+IPR=" (cho phép kèm hậu tố như "; &W")
                if (std::toupper(static_cast<unsigned char>(hostCmdBuf_[0])) == 'A' &&
                    std::toupper(static_cast<unsigned char>(hostCmdBuf_[1])) == 'T' &&
                    hostCmdBuf_[2] == '+' &&
                    std::toupper(static_cast<unsigned char>(hostCmdBuf_[3])) == 'I' &&
                    std::toupper(static_cast<unsigned char>(hostCmdBuf_[4])) == 'P' &&
                    std::toupper(static_cast<unsigned char>(hostCmdBuf_[5])) == 'R' &&
                    hostCmdBuf_[6] == '=') {
                    uint32_t parsed = 0;
                    size_t idx = 7;
                    bool digitOverflow = false;
                    while (idx < hostCmdLen_ && std::isdigit(static_cast<unsigned char>(hostCmdBuf_[idx]))) {
                        if (parsed > 1000000U) {
                            digitOverflow = true;
                            break;
                        }
                        parsed = (parsed * 10U) + static_cast<uint32_t>(hostCmdBuf_[idx] - '0');
                        idx++;
                    }
                    const bool validEnd = !digitOverflow && (idx > 7) &&
                                          (idx == hostCmdLen_ || hostCmdBuf_[idx] == ';' || hostCmdBuf_[idx] == ' ');
                    if (validEnd && isSupportedBaud(parsed) && parsed != currentBaud_) {
                        pendingBaud_ = parsed;
                        pendingBaudTick_ = xTaskGetTickCount();
                        modemRespLen_ = 0;
                    }
                }
            }
            hostCmdLen_ = 0;
            hostCmdOverflow_ = false;
        } else if (hostCmdLen_ < sizeof(hostCmdBuf_) - 1) {
            hostCmdBuf_[hostCmdLen_++] = c;
        } else {
            hostCmdOverflow_ = true;
        }
    }
}

// Chờ EG800K phản hồi "OK" sau lệnh AT+IPR để đồng bộ chuyển baud cho cả 2 cổng UART
void UartBridge::inspectModemForAutoBaud(const uint8_t* data, size_t len) {
    const uint32_t targetBaud = pendingBaud_;
    if (targetBaud == 0) {
        return;
    }

    // Hủy chờ nếu quá thời gian quy định mà EG800K không phản hồi OK
    if ((xTaskGetTickCount() - pendingBaudTick_) > pdMS_TO_TICKS(AUTO_BAUD_CONFIRM_TIMEOUT_MS)) {
        pendingBaud_ = 0;
        modemRespLen_ = 0;
        return;
    }

    for (size_t i = 0; i < len; ++i) {
        const char c = static_cast<char>(data[i]);
        if (c == '\r' || c == '\n') {
            if (modemRespLen_ == 2 && modemRespBuf_[0] == 'O' && modemRespBuf_[1] == 'K') {
                pendingBaud_ = 0;
                modemRespLen_ = 0;

                // Chờ UART1 phát xong hoàn toàn chuỗi "OK\r\n" ở baud cũ trước khi chuyển sang baud mới
                uart_wait_tx_done(HOST_UART_PORT, pdMS_TO_TICKS(100));
                if (setBaudrate(targetBaud)) {
                    autoBaudSwitches_++;
                }
                return;
            }
            modemRespLen_ = 0;
        } else if (modemRespLen_ < sizeof(modemRespBuf_) - 1) {
            modemRespBuf_[modemRespLen_++] = c;
        }
    }
}

// Chờ EG800K trả về dòng "OK" trên UART0 trong khoảng timeoutMs
bool UartBridge::waitModemOk(uint32_t timeoutMs) {
    const uint32_t startTick = xTaskGetTickCount();
    const uint32_t timeoutTicks = pdMS_TO_TICKS(timeoutMs);

    char line[32] = {};
    size_t lineLen = 0;
    uint8_t rx[64];

    while (!syncAbort_ && (xTaskGetTickCount() - startTick) < timeoutTicks) {
        const int n = uart_read_bytes(MODEM_UART_PORT, rx, sizeof(rx), pdMS_TO_TICKS(20));
        if (n <= 0) {
            continue;
        }
        for (int i = 0; i < n; ++i) {
            const char c = static_cast<char>(rx[i]);
            if (c == '\r' || c == '\n') {
                if (lineLen == 2 && line[0] == 'O' && line[1] == 'K') {
                    return true;
                }
                lineLen = 0;
            } else if (lineLen < sizeof(line) - 1) {
                line[lineLen++] = c;
            }
        }
    }
    return false;
}

// Thử gửi lệnh "AT" ở tốc độ baud chỉ định và kiểm tra xem EG800K có trả "OK" không
bool UartBridge::probeModemAt(uint32_t baud, uint32_t waitMs) {
    if (syncAbort_) {
        return false;
    }
    uart_set_baudrate(MODEM_UART_PORT, baud);

    // Gửi "\r\n" trước và chờ ngắn để xả sạch byte rác (do lần dò ở baud khác gây ra)
    // đang kẹt trong bộ đệm nhận lệnh AT của EG800K
    static constexpr char kClearCmd[] = "\r\n";
    uart_write_bytes(MODEM_UART_PORT, kClearCmd, sizeof(kClearCmd) - 1);
    uart_wait_tx_done(MODEM_UART_PORT, pdMS_TO_TICKS(30));
    vTaskDelay(pdMS_TO_TICKS(40));
    uart_flush_input(MODEM_UART_PORT);

    // Gửi lệnh AT sạch để kiểm tra phản hồi OK
    static constexpr char kAtCmd[] = "AT\r\n";
    uart_write_bytes(MODEM_UART_PORT, kAtCmd, sizeof(kAtCmd) - 1);
    uart_wait_tx_done(MODEM_UART_PORT, pdMS_TO_TICKS(50));
    return waitModemOk(waitMs);
}

// Dò baud hiện tại của EG800K (460800 hoặc 115200 xuất xưởng) và tự nâng lên BRIDGE_DEFAULT_BAUD
void UartBridge::performModemBaudSync() {
    const uint32_t targetBaud = BRIDGE_DEFAULT_BAUD;
    bool synced = false;
    uint32_t detectedBaud = 0;

    for (uint8_t attempt = 0; attempt < MODEM_SYNC_MAX_RETRIES && !syncAbort_; ++attempt) {
        // 1. Kiểm tra xem EG800K đã sẵn sàng ở baud mục tiêu (460800) chưa
        if (probeModemAt(targetBaud, 220)) {
            synced = true;
            detectedBaud = targetBaud;
            break;
        }

        // 2. Nếu chưa, thử ở baud xuất xưởng (115200) rồi gửi AT+IPR=<targetBaud> để nâng lên
        if (!syncAbort_ && targetBaud != MODEM_FACTORY_BAUD) {
            if (probeModemAt(MODEM_FACTORY_BAUD, 220)) {
                char iprCmd[32];
                const int cmdLen = std::snprintf(iprCmd, sizeof(iprCmd), "AT+IPR=%lu\r\n",
                                                 static_cast<unsigned long>(targetBaud));
                if (cmdLen > 0) {
                    uart_flush_input(MODEM_UART_PORT);
                    uart_write_bytes(MODEM_UART_PORT, iprCmd, static_cast<size_t>(cmdLen));
                    uart_wait_tx_done(MODEM_UART_PORT, pdMS_TO_TICKS(50));
                    waitModemOk(400);
                    vTaskDelay(pdMS_TO_TICKS(50));

                    // Xác nhận EG800K đã chuyển sang baud mới thành công
                    if (probeModemAt(targetBaud, 300)) {
                        synced = true;
                        detectedBaud = MODEM_FACTORY_BAUD;
                        break;
                    }
                }
            }
        }

        // Đợi EG800K hoàn tất khởi động nguội (~1.5 - 2.5s sau khi cấp nguồn)
        for (int s = 0; s < 3 && !syncAbort_; ++s) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
    }

    // Đưa cả 2 cổng UART về đúng baud mục tiêu và xả sạch dữ liệu probe nội bộ
    if (baudMutex_ != nullptr) {
        xSemaphoreTake(baudMutex_, portMAX_DELAY);
    }
    uart_set_baudrate(MODEM_UART_PORT, targetBaud);
    uart_set_baudrate(HOST_UART_PORT, targetBaud);
    currentBaud_ = targetBaud;
    uart_flush_input(MODEM_UART_PORT);
    xQueueReset(modemQueue_);
    if (baudMutex_ != nullptr) {
        xSemaphoreGive(baudMutex_);
    }

    portENTER_CRITICAL(&syncMux_);
    modemSynced_ = synced;
    syncState_ = SyncState::Idle;
    portEXIT_CRITICAL(&syncMux_);

    if (!syncAbort_ && onSyncDone_) {
        onSyncDone_(synced, detectedBaud, targetBaud);
    }
}
