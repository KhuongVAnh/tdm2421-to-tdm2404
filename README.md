# Biến TDM2421 thành TDM2404 (`tdm2421-bridge`)

Firmware biến vi điều khiển **ESP32-C3** trên board **TDM2421** thành cầu nối trong suốt (transparent bridge) để một MCU ngoài (ví dụ **ESP32-S3**, STM32, Arduino 3.3V...) giao tiếp trực tiếp với module **Quectel EG800K (4G LTE + GPS)** tích hợp trên mạch.

> **Lợi ích chính:** Code trên MCU ngoài giao tiếp với TDM2421 giống hệt như đang gắn một **module EG800K rời**. Sau này thay TDM2421 bằng module EG800K rời sẽ **không cần sửa code** trên MCU ngoài.

---

## 1. Sơ đồ chân Header vật lý trên board TDM2421

Thứ tự hàng rào chân trên mạch TDM2421: `VCC | GND | IO7 | IO6 | IO5 | IO8 | IO4 | IO3 | IO1`

```text
[VCC]  [GND]  [IO7]      [IO6]      [IO5]      [IO8]   [IO4]   [IO3]      [IO1]
5-12V   GND   MODEM_TX   MODEM_RX   PWRKEY      NC      DTR    RESET_N    STATUS
              (→MCU RX)  (←MCU TX)  (←MCU IO)          (←MCU)  (←MCU)     (→MCU)
 \__________ Cụm chính (4–5 dây liền) ________/         \___ Cụm phụ (tuỳ chọn) ___/
```

---

## 2. Bảng mô tả chi tiết từng chân GPIO

### A. Các chân giao tiếp trên Header (nối ra MCU ngoài)

| Thứ tự | Chân TDM2421 | Tên chức năng | Chiều (so với TDM2421) | Nối vào MCU ngoài (VD: ESP32-S3) | Mặc định khi để hở | Ghi chú chi tiết |
| :---: | :---: | :--- | :--- | :--- | :--- | :--- |
| 1 | **`VCC`** | Nguồn vào | Power In | Nguồn **5V – 12V DC** | — | Cần nguồn đủ dòng (≥ 2A peak cho 4G), không cấp bằng 3.3V. |
| 2 | **`GND`** | Mass chung | Common | **`GND`** của MCU ngoài | — | **Bắt buộc nối chung GND** giữa TDM2421 và MCU ngoài. |
| 3 | **`IO7`** | **`MODEM_TX`** | Output (`UART1 TX`) | **`RX`** của MCU ngoài | `HIGH` (Idle) | Đóng vai trò chân **TX của EG800K** (đẩy dữ liệu từ EG800K về MCU ngoài). |
| 4 | **`IO6`** | **`MODEM_RX`** | Input (`UART1 RX`) | **`TX`** của MCU ngoài | `HIGH` (Pull-up) | Đóng vai trò chân **RX của EG800K** (nhận dữ liệu từ MCU ngoài gửi xuống EG800K). |
| 5 | **`IO5`** | **`PWRKEY`** | Input (`PULLUP`) | GPIO điều khiển nguồn | `HIGH` (**Tự bật**) | Mặc định (`PWR_MODE_DIRECT`): `HIGH`/hở = bật EG800K, `LOW` = tắt EG800K. |
| 6 | **`IO8`** | **`NC` (Bỏ trống)** | — | **KHÔNG NỐI** | — | **Strapping pin boot** của ESP32-C3; nếu kéo `LOW` lúc khởi động sẽ gây lỗi boot. |
| 7 | **`IO4`** | **`DTR`** | Input (`PULLUP`) | GPIO `DTR` *(tuỳ chọn)* | `HIGH` | Phản xạ trực tiếp bằng interrupt (độ trễ < vài µs) sang `SIM DTR (IO0)` để đánh thức chế độ ngủ (`AT+QSCLK=1`). |
| 8 | **`IO3`** | **`RESET_N`** | Input (`PULLUP`) | GPIO `RESET` *(tuỳ chọn)* | `HIGH` | Kéo xuống `LOW` ≥ 100ms để reset cứng EG800K (tự cắt nguồn 500ms rồi bật lại khi thả về `HIGH`). |
| 9 | **`IO1`** | **`STATUS`** | Output | GPIO đọc trạng thái *(tuỳ chọn)* | `HIGH` khi ON | Xuất `HIGH` (3.3V) khi EG800K đang được cấp nguồn, `LOW` khi tắt. |

### B. Các chân nội bộ trên PCB TDM2421 (không ra Header, firmware tự quản lý)

| Chân ESP32-C3 | Kết nối nội bộ trên mạch | Chức năng trong firmware |
| :---: | :--- | :--- |
| **`GPIO21`** | `EG800K RX` (`UART0 TX`) | Truyền dữ liệu xuống EG800K |
| **`GPIO20`** | `EG800K TX` (`UART0 RX`) | Nhận dữ liệu từ EG800K |
| **`GPIO2`** | `SIM Power ON/OFF` | Điều khiển nguồn EG800K (`HIGH` = ON, `LOW` = OFF) |
| **`GPIO0`** | `SIM DTR` | Chân DTR của EG800K (mirror từ `IO4`) |
| **`GPIO9`** | Nút nhấn `Boot / User` | **Nhấn ngắn:** bật/tắt USB Sniffer — **Giữ ≥ 2.5s:** in bảng trạng thái ra USB-C |
| **`GPIO10`** | Đèn LED onboard | **Tắt:** modem OFF · **Sáng đứng:** modem ON · **Chớp nhẹ:** có dữ liệu UART · **Chớp nhanh:** báo lỗi overflow |

---

## 3. Hướng dẫn đấu dây nhanh với ESP32-S3 (hoặc MCU 3.3V khác)

### Mức 1 — Tối thiểu 4 dây (Cắm vào là chạy ngay)
Phù hợp khi chỉ cần giao tiếp UART (AT commands, GPS, MQTT, HTTP, PPPoS) và để EG800K tự bật nguồn:

```text
TDM2421            ESP32-S3 / MCU ngoài
-------            --------------------
VCC   (5V-12V) <--- Nguồn ngoài 5V-12V / 2A
GND            <--> GND
IO7 (MODEM_TX) ---> UART RX (VD: GPIO18)
IO6 (MODEM_RX) <--- UART TX (VD: GPIO17)
```

### Mức 2 — Chuẩn 5 dây (Thêm điều khiển bật/tắt nguồn)
Dùng 1 sợi cáp bẹ 5 pin liền nhau (`VCC - GND - IO7 - IO6 - IO5`):
- Nối thêm **`IO5 (PWRKEY)`** ← GPIO bất kỳ của ESP32-S3.

### Mức 3 — Đầy đủ 8 dây (Giống 100% module EG800K rời)
Bỏ trống `IO8`, nối thêm cụm 3 chân cuối:
- **`IO4 (DTR)`** ← GPIO của MCU ngoài (dùng khi cần chế độ ngủ tiết kiệm điện).
- **`IO3 (RESET_N)`** ← GPIO của MCU ngoài (reset cứng modem khi treo mạng).
- **`IO1 (STATUS)`** → GPIO của MCU ngoài (kiểm tra modem đang ON hay OFF).

> **Lưu ý điện áp:** Toàn bộ chân GPIO của TDM2421 hoạt động ở mức logic **3.3V** (nối trực tiếp với ESP32-S3/ESP32/STM32). Nếu dùng MCU 5V (như Arduino Uno/Mega), cần mạch chia áp hoặc level shifter 5V↔3.3V.

---

## 4. Thông số UART & Chế độ nâng cao

- **Tốc độ Baud mặc định:** **`460800 bps`**, `8N1`, không flow control (cả phía MCU ngoài lẫn EG800K).
- **Tự động nâng baud EG800K khi khởi động (`BRIDGE_AUTO_SYNC_MODEM_BAUD = 1`):**
  - Vì tốc độ xuất xưởng của Quectel EG800K là `115200`, nên mỗi khi TDM2421 khởi động hoặc bật nguồn/reset EG800K, ESP32-C3 sẽ tự dò EG800K: nếu đang ở `115200` thì C3 tự gửi `AT+IPR=460800` và xác nhận `OK` ở `460800` trước khi mở cầu nối (không để lọt byte rác sang MCU ngoài).
  - Nhờ vậy, mọi board TDM2421 mới bóc hộp đều dùng được ngay ở **`460800 bps`** mà không cần cấu hình tay từng board.
- **Auto-Baud (`AT+IPR=<baud>`):** Bật sẵn mặc định. Khi MCU ngoài gửi lệnh đổi baud khác (ví dụ lên `921600` hoặc hạ về `115200`) và EG800K phản hồi `OK`, bridge tự động đổi tốc độ của cả 2 cổng UART theo sau khi chuyển xong gói `OK` cho MCU ngoài. Khi modem tắt nguồn/reset, cầu nối tự quay về mặc định `460800` và đồng bộ lại với EG800K.
- **Chuyển chế độ chân nguồn `IO5`:** Mở [include/bridge_config.h](include/bridge_config.h) và đổi dòng `#define BRIDGE_PWR_MODE`:
  - `PWR_MODE_DIRECT` *(mặc định)*: `HIGH`/để hở = bật nguồn, `LOW` = tắt nguồn.
  - `PWR_MODE_PWRKEY_EMU`: Giả lập xung `PWRKEY` chuẩn Quectel (kéo `LOW` ≥ 500ms rồi thả để bật, ≥ 650ms rồi thả để tắt).

---

## 5. Debug & Test nhanh bằng cổng USB-C (Live Sniffer)

Cổng **USB Type-C** trên TDM2421 hoàn toàn độc lập với 2 cổng UART. Cắm cáp USB-C vào máy tính và mở Serial Monitor ở **`115200`** để:
- Theo dõi trực tiếp mọi gói tin qua lại giữa MCU ngoài và EG800K:
  - `[H->M]` — Dữ liệu từ MCU ngoài gửi xuống EG800K
  - `[M->H]` — Phản hồi từ EG800K gửi về MCU ngoài
- Nhập lệnh chẩn đoán trực tiếp trên Serial Monitor:

| Lệnh | Tác dụng |
| :--- | :--- |
| `!help` | Hiện danh sách lệnh |
| `!status` | Xem trạng thái nguồn, DTR, baudrate, số byte TX/RX, số lỗi overflow |
| `!sniff on` / `!sniff off` | Bật / tắt in luồng dữ liệu lên USB-C (hoặc bấm nhanh nút `IO9` trên mạch) |
| `!pwr on` / `!pwr off` / `!pwr reset` | Điều khiển bật / tắt / reset cứng EG800K từ máy tính |
| `!sync` | Chạy lại quá trình dò & tự nâng baud EG800K lên mặc định (`460800`) |
| `!baud <rate>` | Đổi baudrate thủ công (`9600`..`921600`) |
| `AT`, `ATI`, `AT+CSQ`... | Gửi trực tiếp lệnh AT xuống EG800K để test độc lập khi chưa nối MCU ngoài |

---

## 6. Biên dịch & Nạp firmware (PlatformIO)

```bash
# Biên dịch
pio run

# Nạp firmware qua cổng USB-C của TDM2421
pio run -t upload

# Mở Serial Monitor (USB-C Sniffer)
pio device monitor -b 115200
```
