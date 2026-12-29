#include "usb_sniffer.h"
#include "bridge_config.h"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <freertos/task.h>

namespace {
constexpr size_t kSniffQueueLen = 32;    // Số gói tin tối đa giữ trong hàng đợi in ra USB-C
constexpr uint32_t kDirectionGapMs = 250; // Nếu im lặng > 250ms thì in lại nhãn chiều [H->M]/[M->H]
}  // namespace

void UsbSniffer::begin(UartBridge* bridge, ModemCtrl* modemCtrl, bool defaultEnabled) {
    bridge_ = bridge;
    modemCtrl_ = modemCtrl;
    enabled_ = defaultEnabled;

    Serial.begin(115200);
    queue_ = xQueueCreate(kSniffQueueLen, sizeof(SniffPacket));

    xTaskCreate(snifferTaskEntry, "usb_sniffer", STACK_USB_SNIFFER, this, PRIO_USB_SNIFFER, nullptr);
}

void UsbSniffer::pushTraffic(BridgeDir dir, const uint8_t* data, size_t len) {
    // Bỏ qua ngay nếu sniffer đang tắt hoặc máy tính chưa mở cổng USB-C
    if (!enabled_ || queue_ == nullptr || !Serial || data == nullptr || len == 0) {
        return;
    }

    size_t offset = 0;
    while (offset < len) {
        SniffPacket pkt;
        pkt.kind = PacketKind::Traffic;
        pkt.dir = dir;
        const size_t chunk = ((len - offset) > sizeof(pkt.data)) ? sizeof(pkt.data) : (len - offset);
        pkt.len = static_cast<uint8_t>(chunk);
        std::memcpy(pkt.data, data + offset, chunk);

        // Dùng timeout = 0 để không bao giờ chặn các task cầu nối UART
        if (xQueueSend(queue_, &pkt, 0) != pdTRUE) {
            droppedPackets_++;
            break;
        }
        offset += chunk;
    }
}

void UsbSniffer::setEnabled(bool enabled) {
    enabled_ = enabled;
    logSystem("Sniffer %s", enabled ? "ON" : "OFF");
}

bool UsbSniffer::toggleEnabled() {
    const bool next = !enabled_;
    setEnabled(next);
    return next;
}

bool UsbSniffer::isEnabled() const {
    return enabled_;
}

void UsbSniffer::logSystem(const char* fmt, ...) {
    if (queue_ == nullptr || !Serial) {
        return;
    }
    SniffPacket pkt;
    pkt.kind = PacketKind::SysLog;
    pkt.dir = BridgeDir::HostToModem;

    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(reinterpret_cast<char*>(pkt.data), sizeof(pkt.data), fmt, args);
    va_end(args);

    if (n <= 0) {
        return;
    }
    pkt.len = static_cast<uint8_t>((static_cast<size_t>(n) >= sizeof(pkt.data)) ? (sizeof(pkt.data) - 1) : static_cast<size_t>(n));
    // Đẩy qua queue non-blocking để chỉ duy nhất task usb_sniffer ghi ra Serial (tránh race & block UART)
    if (xQueueSend(queue_, &pkt, 0) != pdTRUE) {
        droppedPackets_++;
    }
}

void UsbSniffer::requestStatusPrint() {
    statusRequested_ = true;
}

void UsbSniffer::snifferTaskEntry(void* arg) {
    auto* self = static_cast<UsbSniffer*>(arg);
    self->runLoop();
}

void UsbSniffer::runLoop() {
    SniffPacket pkt;
    bool bannerShown = false;

    while (true) {
        // Hiện banner chào mừng mỗi khi máy tính vừa mở cổng Serial Monitor USB-C
        if (Serial && !bannerShown) {
            bannerShown = true;
            Serial.println("\r\n========================================");
            Serial.println(" TDM2421 Transparent 4G/GPS Bridge");
            Serial.println(" Go !help de xem lenh, hoac AT de test");
            Serial.println("========================================");
            printStatus();
        } else if (!Serial) {
            bannerShown = false;
        }

        // In bảng trạng thái nếu được kích hoạt từ nút nhấn IO9
        if (statusRequested_) {
            statusRequested_ = false;
            if (Serial) {
                printStatus();
            }
        }

        // Xả các gói tin trong hàng đợi ra USB-C nhưng vẫn dành thời gian đọc lệnh từ PC
        if (queue_ != nullptr && xQueueReceive(queue_, &pkt, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (Serial) {
                printPacket(pkt);
            }
            while (xQueueReceive(queue_, &pkt, 0) == pdTRUE) {
                if (Serial) {
                    printPacket(pkt);
                }
            }
        }

        pollUsbCommands();
    }
}

void UsbSniffer::printPacket(const SniffPacket& pkt) {
    if (pkt.kind == PacketKind::SysLog) {
        Serial.print("\r\n[SYS] ");
        Serial.write(pkt.data, pkt.len);
        Serial.print("\r\n");
        lastPrintedDir_ = -1;
        return;
    }

    if (!enabled_) {
        return;
    }

    const uint32_t now = xTaskGetTickCount();
    const int8_t dirVal = static_cast<int8_t>(pkt.dir);
    const bool gapExceeded = (now - lastPrintTick_) > pdMS_TO_TICKS(kDirectionGapMs);

    if (lastPrintedDir_ != dirVal || gapExceeded) {
        Serial.print(pkt.dir == BridgeDir::HostToModem ? "\r\n[H->M] " : "\r\n[M->H] ");
        lastPrintedDir_ = dirVal;
    }
    lastPrintTick_ = now;

    // In thẳng ký tự ASCII hiển thị được; chuyển byte nhị phân (VD: frame PPP) sang dạng \xHH
    for (uint8_t i = 0; i < pkt.len; ++i) {
        const uint8_t b = pkt.data[i];
        if ((b >= 0x20 && b <= 0x7E) || b == '\r' || b == '\n' || b == '\t') {
            Serial.write(b);
        } else {
            Serial.printf("\\x%02X", b);
        }
    }
}

void UsbSniffer::pollUsbCommands() {
    if (!Serial) {
        return;
    }

    while (Serial.available() > 0) {
        const int ch = Serial.read();
        if (ch < 0) {
            break;
        }
        const char c = static_cast<char>(ch);
        if (c == '\r' || c == '\n') {
            if (cmdLen_ > 0) {
                cmdBuf_[cmdLen_] = '\0';
                handleCommand(cmdBuf_);
                cmdLen_ = 0;
            }
        } else if (cmdLen_ < sizeof(cmdBuf_) - 1) {
            cmdBuf_[cmdLen_++] = c;
        }
    }
}

void UsbSniffer::handleCommand(char* line) {
    // Bỏ khoảng trắng đầu dòng
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    if (*line == '\0') {
        return;
    }

    // Dòng không bắt đầu bằng '!' sẽ được gửi thẳng xuống EG800K (dùng để test AT nhanh từ PC)
    if (line[0] != '!') {
        if (bridge_ != nullptr) {
            const size_t len = std::strlen(line);
            char txBuf[132];
            if (len + 2 < sizeof(txBuf)) {
                std::memcpy(txBuf, line, len);
                txBuf[len] = '\r';
                txBuf[len + 1] = '\n';
                bridge_->injectToModem(reinterpret_cast<const uint8_t*>(txBuf), len + 2);
            }
        }
        return;
    }

    // Xử lý các lệnh quản trị bắt đầu bằng '!'
    if (std::strcmp(line, "!help") == 0) {
        printHelp();
    } else if (std::strcmp(line, "!status") == 0) {
        printStatus();
    } else if (std::strcmp(line, "!sniff on") == 0) {
        setEnabled(true);
    } else if (std::strcmp(line, "!sniff off") == 0) {
        setEnabled(false);
    } else if (std::strcmp(line, "!pwr on") == 0) {
        if (modemCtrl_ != nullptr) {
            modemCtrl_->setPower(true);
            logSystem("Da yeu cau bat nguon EG800K");
        }
    } else if (std::strcmp(line, "!pwr off") == 0) {
        if (modemCtrl_ != nullptr) {
            modemCtrl_->setPower(false);
            logSystem("Da yeu cau tat nguon EG800K");
        }
    } else if (std::strcmp(line, "!pwr reset") == 0) {
        if (modemCtrl_ != nullptr) {
            modemCtrl_->triggerReset();
            logSystem("Da yeu cau Hard Reset EG800K");
        }
    } else if (std::strcmp(line, "!sync") == 0) {
        if (bridge_ != nullptr) {
            bridge_->requestModemSync();
            logSystem("Da yeu cau dong bo lai baud EG800K -> %lu",
                      static_cast<unsigned long>(BRIDGE_DEFAULT_BAUD));
        }
    } else if (std::strncmp(line, "!baud ", 6) == 0) {
        const uint32_t baud = static_cast<uint32_t>(std::strtoul(line + 6, nullptr, 10));
        if (bridge_ != nullptr && bridge_->setBaudrate(baud)) {
            logSystem("Da doi baudrate sang %lu", static_cast<unsigned long>(baud));
        } else {
            logSystem("Baudrate khong ho tro: %s", line + 6);
        }
    } else {
        logSystem("Lenh khong hop le: %s (go !help)", line);
    }
}

void UsbSniffer::printStatus() {
    if (!Serial || bridge_ == nullptr || modemCtrl_ == nullptr) {
        return;
    }
    const BridgeStats s = bridge_->getStats();
    Serial.println("\r\n--- TDM2421 Bridge Status ---");
    Serial.printf("Modem Power : %s (mode: %s)\r\n",
                  modemCtrl_->isPoweredOn() ? "ON" : "OFF",
                  (BRIDGE_PWR_MODE == PWR_MODE_DIRECT) ? "DIRECT" : "PWRKEY_EMU");
    Serial.printf("Modem DTR   : %s\r\n", modemCtrl_->getDtrLevel() ? "HIGH" : "LOW");
    Serial.printf("UART Baud   : %lu (sync: %s | auto-switches: %lu)\r\n",
                  static_cast<unsigned long>(s.baudrate),
                  s.syncInProgress ? "SYNCING" : (s.modemSynced ? "OK" : "IDLE"),
                  static_cast<unsigned long>(s.autoBaudSwitches));
    Serial.printf("Traffic     : H->M %lu B | M->H %lu B\r\n",
                  static_cast<unsigned long>(s.hostToModemBytes),
                  static_cast<unsigned long>(s.modemToHostBytes));
    Serial.printf("Overflows   : Host %lu | Modem %lu\r\n",
                  static_cast<unsigned long>(s.hostOverflows),
                  static_cast<unsigned long>(s.modemOverflows));
    Serial.printf("USB Sniffer : %s (dropped: %lu)\r\n",
                  enabled_ ? "ON" : "OFF",
                  static_cast<unsigned long>(droppedPackets_));
    Serial.println("-----------------------------");
    lastPrintedDir_ = -1;
}

void UsbSniffer::printHelp() {
    if (!Serial) {
        return;
    }
    Serial.println("\r\n--- USB-C Console Commands ---");
    Serial.println("  !status         Xem trang thai nguon, baud, luu luong, loi");
    Serial.println("  !sniff on|off   Bat/tat log nghe len du lieu");
    Serial.println("  !pwr on|off     Bat/tat nguon EG800K");
    Serial.println("  !pwr reset      Ngat nguon 500ms roi bat lai EG800K");
    Serial.println("  !sync           Tu dong do & nang baud EG800K len mac dinh");
    Serial.println("  !baud <rate>    Doi baudrate thu cong (9600..921600)");
    Serial.println("  <Lenh AT>       Gui thang xuong EG800K (VD: AT, ATI)");
    Serial.println("------------------------------");
    lastPrintedDir_ = -1;
}
