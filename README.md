# 🏍️ Hộp Đen Xe Máy Thông Minh — Embedded Real-Time + IoT Cloud (HCMUTE)

Đồ án Hệ Thống Nhúng & IoT — **Trường Đại học Sư Phạm Kỹ Thuật TP.HCM (HCMUTE)**

![STM32](https://img.shields.io/badge/Realtime_MCU-STM32F401CCU6-blue.svg)
![ESP32](https://img.shields.io/badge/IoT_Gateway-ESP32--S3_N16R8-00979D.svg)
![IMU](https://img.shields.io/badge/IMU-TDK_ICM42688-orange.svg)
![Flash](https://img.shields.io/badge/Store_%26_Forward-W25Q128_16MB-purple.svg)
![IoT](https://img.shields.io/badge/Cloud-MQTT_%7C_WebSocket_%7C_Telegram_SOS-success.svg)

Hệ thống **Hộp đen xe máy thông minh kết hợp IoT** sử dụng kiến trúc **Dual-MCU (`STM32F401` + `ESP32-S3`)**:
1. **Tầng Nhúng Thời Gian Thực (`STM32_board/`):** Đọc cảm biến quán tính 6 trục **ICM-42688** ở tốc độ `100Hz`, lọc rung động cơ bằng phần cứng kép (`AAF ~42Hz` + `UI DLPF`), ước lượng góc nghiêng chính xác bằng **Adaptive Kalman Filter (AKF)** chống lực ly tâm khi ôm cua, nhận diện va chạm/ngã xe và truyền khung nhị phân `45-byte` bảo vệ bằng `CRC16-CCITT` qua **Zero-Copy UART DMA**.
2. **Tầng IoT Edge Gateway (`Esp32_board/sketch_oct21a/`):** Giải mã tọa độ & thời gian thực UTC từ **GPS u-blox M10**, lưu trữ đa vùng **Store-and-Forward** chống mất dữ liệu khi rớt mạng trên chip **SPI NOR Flash W25Q128 (16MB)**, kết nối **Cloud MQTT hai chiều** qua Wi-Fi / 4G Mobile Hotspot (hoặc **BLE-to-Cloud Bridge** qua điện thoại, giải quyết triệt để rào cản khóa SIM 4G trên modem tại Việt Nam), cảnh báo **Telegram SOS + SMS dự phòng**, chống trộm **Geofencing** và nạp code không dây **OTA**.
3. **Tầng Cloud Backend & Web Dashboard 3D (`IoT_System/`):** Tích hợp sẵn **Local MQTT Broker (`port 1883`) + Cầu nối EMQX Cloud**, giao diện Web thời gian thực gồm **Bản đồ GPS & Geofence**, **Mô phỏng góc nghiêng xe 3D**, **Điểm an toàn lái xe (Driving Score)**, **Trình phục dựng hiện trường tai nạn 15 giây (`T-10s` → `T=0s` → `T+5s`)** xuất file CSV và **Telegram SOS Bot**.

---

## 🏗️ Kiến Trúc Tổng Thể (End-to-End Embedded + IoT Architecture)

```text
[ICM-42688 IMU] --(SPI 10.5MHz)--> [STM32F401CCU6: AAF/DLPF + Adaptive Kalman + Crash FSM]
                                                     │
                                      (UART DMA 100Hz | 45-byte CRC16)
                                                     ▼
[GPS u-blox M10] --(UART2 115200)--> [ESP32-S3 N16R8: FreeRTOS Multi-Task IoT Gateway] <--(SPI)--> [W25Q128 16MB Flash]
                                                     │                                       (32 Hồ sơ Tai nạn 15s +
          ┌──────────────────────────────────────────┼────────────────────────────────────┐   4096 Điểm Lộ trình Offline)
          ▼ (Kênh 1: Wi-Fi / 4G Hotspot)             ▼ (Kênh 2: Web Bluetooth Bridge)     ▼ (Kênh 3: Dự phòng Offline)
  [MQTT 2 Chiều + OTA]                      [Điện thoại làm BLE->4G Gateway]       [Tự động Store-and-Forward khi có mạng]
          │                                          │                                    │
          └──────────────────────► [IoT Backend + MQTT Broker (LAN :1883 & EMQX Cloud)] ◄─┘
                                             │                         │
                                             ▼                         ▼
                           [Web Dashboard 3D + Map + Replay 15s]   [Telegram SOS Bot + Google Maps Pin]
```

---

## 📂 Cấu Trúc Thư Mục Repository

```text
Hethongnhungfinal_hcmute/
├── STM32_board/                        # Tầng Nhúng Thời Gian Thực (STM32F401CCU6 + ICM-42688)
│   ├── icm42688.c / .h / _defs.h       # Driver SPI Mode 3, lọc phần cứng AAF 42Hz & Burst Read 14-byte
│   ├── adaptive_kalman.c / .h          # Thuật toán lọc Kalman thích ứng chống nhiễu lực ly tâm
│   ├── dwt_stm32.h                     # Định thời vi mô Microsecond bằng thanh ghi DWT Cortex-M4
│   ├── telemetry_protocol.h            # Khung truyền nhị phân 45-byte + CRC16-CCITT
│   └── main.c                          # Vòng lặp điều khiển 100Hz, Crash FSM & UART1 DMA TX
│
├── Esp32_board/sketch_oct21a/          # Tầng IoT Edge Gateway (ESP32-S3 N16R8)
│   ├── sketch_oct21a.ino               # Điều phối FreeRTOS đa nhiệm (Core 1: 100Hz RX, Core 0: Blackbox + IoT + SOS)
│   ├── config_types.h                  # Sơ đồ chân, cấu trúc Flash đa vùng & cấu hình IoT/Geofence
│   ├── gps_m10_parser.h                # Giải mã NMEA $GNRMC/$GNGGA lấy Tọa độ, Tốc độ & Unix Timestamp UTC
│   ├── w25q128_flash.h                 # Quản lý SPI Flash 16MB có Mutex: 32 slot tai nạn 15s + Queue Store-and-Forward
│   ├── iot_cloud_manager.h             # Kết nối Wi-Fi/Hotspot, MQTT 2 chiều, Auto-Sync Flash, OTA & Telegram HTTPS
│   ├── ble_app_config.h                # BLE Nordic UART Server, tập lệnh cấu hình động & stream BLE Gateway
│   └── sim_a7680c.h                    # Driver phát tin nhắn SMS khẩn cấp dự phòng qua SIM A7682S/A7680C
│
└── IoT_System/                         # Tầng Cloud Server, MQTT Broker, Web Dashboard & Simulator
    ├── server/
    │   ├── index.js                    # Express API + WebSocket + Local MQTT Broker (:1883) + EMQX Cloud Bridge
    │   ├── storage.js                  # Lưu trữ bền vững Hành trình, Hồ sơ tai nạn 15s & Chấm điểm Driving Score
    │   ├── telegram_bot.js             # Gửi báo động SOS + ghim bản đồ Google Maps + tóm tắt 15s qua Telegram
    │   └── public/                     # Giao diện Web Dashboard (Leaflet Map, 3D Bike Attitude, Crash Replay 15s)
    ├── simulator/
    │   ├── esp32_simulator.js          # Bộ giả lập xe chạy thực tế quanh khu vực ĐH SPKT TP.HCM (HCMUTE)
    │   └── e2e_verify.js               # Kịch bản kiểm thử tự động End-to-End toàn hệ thống
    ├── START_IOT_SERVER.bat            # Chạy nhanh IoT Server & tự mở Web Dashboard trên Windows
    └── START_DEMO_SIMULATOR.bat        # Chạy nhanh bộ giả lập hành trình & tai nạn để Demo ngay trên máy tính
```

---

## 🚀 Hướng Dẫn Chạy Nhanh Hệ Thống IoT & Web Dashboard

### Bước 1: Khởi động IoT Cloud Server & Mở giao diện Web
Yêu cầu máy tính đã cài **Node.js (>= 18)**. Tại thư mục `IoT_System`:
- **Cách 1 (Click đúp nhanh trên Windows):** Chạy file `IoT_System\START_IOT_SERVER.bat`.
- **Cách 2 (Dùng Terminal):**
  ```bash
  cd IoT_System
  npm install
  npm start
  ```
- Mở trình duyệt truy cập: **http://localhost:3000** (hoặc mở trên điện thoại qua địa chỉ IP LAN in trên màn hình console).

### Bước 2: Trải nghiệm ngay bằng Bộ giả lập hành trình HCMUTE (chưa cần cắm mạch)
Để kiểm tra toàn bộ bản đồ, mô hình góc nghiêng 3D, chống trộm Geofence và phục dựng tai nạn 15 giây ngay trên laptop:
- Click đúp `IoT_System\START_DEMO_SIMULATOR.bat` *(hoặc chạy `npm run simulate` trong thư mục `IoT_System`)*.

---

## 🔧 Hướng Dẫn Nạp & Cấu Hình Mạch ESP32-S3 Không Cần Sửa Code Cứng

### 1. Thiết lập trên Arduino IDE khi nạp cho `ESP32-S3 N16R8`
Do firmware tích hợp đồng thời **BLE + Wi-Fi + MQTT + HTTPS TLS + OTA**, khi nạp trong Arduino IDE bạn chọn:
- **Board:** `ESP32S3 Dev Module`
- **Partition Scheme:** `Huge APP (3MB No OTA/1MB SPIFFS)` *(hoặc `16M Flash (3MB APP/9.9MB FATFS)`)*
- **Thư viện duy nhất cần có:** `PubSubClient` *(các thư viện còn lại đều có sẵn trong gói ESP32 Arduino Core)*.

### 2. Tập lệnh cấu hình không dây (Gõ qua Serial Monitor, App Bluetooth BLE hoặc Web Dashboard)
Mọi cấu hình đều được lưu bền vững vào bộ nhớ **NVS** của ESP32-S3 (tắt nguồn bật lại vẫn giữ nguyên):

| Lệnh điều khiển | Chức năng | Ví dụ thực tế |
| :--- | :--- | :--- |
| `WIFI:TenWifi,MatKhau` | Đổi mạng Wi-Fi hoặc 4G Hotspot điện thoại | `WIFI:iPhone_Hotspot,12345678` |
| `MQTT:Host,Port` | Trỏ về MQTT trên Laptop (LAN) hoặc Cloud EMQX | `MQTT:192.168.1.247,1883` hoặc `MQTT:broker.emqx.io,1883` |
| `TG:BotToken,ChatID` | Cài Telegram SOS Bot bắn trực tiếp từ ESP32-S3 | `TG:712345:AAHxyz...,987654321` |
| `ARM` / `DISARM` | Bật / Tắt khóa chống trộm & chốt tâm Geofence | `ARM` |
| `GEOFENCE:SoMet` | Đặt bán kính cảnh báo dắt xe trái phép (mét) | `GEOFENCE:50` |
| `SDT:SoDienThoai` | Cập nhật số điện thoại người thân nhận SOS | `SDT:0342018857` |
| `ZERO` | Hiệu chuẩn góc đặt hộp đen hiện tại về `0.0°` | `ZERO` |
| `SYNC` | Ép đồng bộ ngay dữ liệu từ Flash `W25Q128` lên Cloud | `SYNC` |
| `TEST` | Kích hoạt giả lập tai nạn để test trọn quy trình 15s + SOS | `TEST` |
| `INFO` / `LOG` / `CLEAR` | Xem trạng thái mạng, đọc bảng 15s tai nạn, xóa Flash | `INFO` |

> **Chế độ không cần bật Wi-Fi Hotspot (Web Bluetooth Gateway):** Mở trang Web Dashboard bằng trình duyệt **Chrome/Edge** trên điện thoại hoặc laptop $\rightarrow$ bấm nút **`📲 BLE Gateway`** ở góc phải trên cùng $\rightarrow$ chọn thiết bị `HOP_DEN_XE_MAY`. Điện thoại sẽ nhận trực tiếp luồng dữ liệu qua BLE và chuyển tiếp lên Cloud bằng chính 4G của điện thoại!

---

## 🎯 4 Kịch Bản Demo Bảo Vệ Đồ Án Trước Hội Đồng

1. **Demo 1 — Giám sát 3D & Bản đồ GPS thời gian thực:** Bật Hotspot điện thoại cho mạch ESP32-S3 kết nối. Cầm mô hình xe nghiêng trái/phải $\rightarrow$ mô hình xe 3D và đồ thị Kalman trên máy chiếu nghiêng theo mượt mà, không dây hoàn toàn.
2. **Demo 2 — Phát hiện tai nạn, SOS Telegram tức thời & Phục dựng 15 giây:** Lắc mạnh mạch (`> 3.5G`) hoặc đặt nghiêng `> 55°` trong `1.5s` (hoặc bấm `🚨 Giả Lập Tai Nạn SOS` trên Web) $\rightarrow$ Web bật còi báo động đỏ ngay ở `T=0s`, điện thoại nhận tin nhắn **Telegram SOS kèm ghim bản đồ Google Maps**; đúng 5 giây sau hồ sơ **15 giây (`T-10s` đến `T+5s`)** tự động hiện lên trình Replay trên Web để bấm **Play** tua lại từng giây và xuất file CSV.
3. **Demo 3 — Mất mạng trong hầm vẫn không mất dữ liệu (W25Q128 Store-and-Forward):** Tắt Hotspot điện thoại để mạch rơi vào trạng thái `OFFLINE_FLASH` $\rightarrow$ gây va chạm trên mạch $\rightarrow$ dữ liệu 15s được lưu vào chip Flash `W25Q128` kèm cờ `PENDING`. Bật lại Hotspot $\rightarrow$ mạch tự nhận mạng và **đồng bộ bù** toàn bộ hồ sơ vụ tai nạn vừa xảy ra lên Web Dashboard!
4. **Demo 4 — Chống trộm thông minh & Geofencing hai chiều:** Bấm nút **`🔒 Khóa Chống Trộm (ARM)`** trên Web $\rightarrow$ vòng tròn Geofence xuất hiện quanh vị trí xe đỗ trên bản đồ; hễ dựng thẳng/rung lắc xe hoặc dắt xe vượt bán kính cho phép là Web & Telegram lập tức báo động trộm.
