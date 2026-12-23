#ifndef CONFIG_TYPES_H
#define CONFIG_TYPES_H

#include <Arduino.h>

/* ============================================================================
 * 1. ĐỊNH NGHĨA CHÂN KẾT NỐI TRÊN ESP32-S3 N16R8
 * ============================================================================ */
#define STM32_RX_PIN            17    // Nối với PA9 (TX) của STM32F401
#define STM32_TX_PIN            16    // Nối với PA10 (RX) của STM32F401
#define STM32_BAUD              115200

#define GPS_RX_PIN              18    // Nối với TX của GPS u-blox M10
#define GPS_TX_PIN              8     // Nối với RX của GPS u-blox M10
#define GPS_BAUD                115200

#define SIM_RX_PIN              4     // Nối với TXD của SIM A7682S-LANS (Dự phòng SMS)
#define SIM_TX_PIN              5     // Nối với RXD của SIM A7682S-LANS
#define SIM_BAUD                115200

#define W25Q_CS_PIN             10    // SPI2 CS cho W25Q128
#define W25Q_MOSI_PIN           11    // SPI2 MOSI (DI)
#define W25Q_SCK_PIN            12    // SPI2 SCK (CLK)
#define W25Q_MISO_PIN           13    // SPI2 MISO (DO)

/* ============================================================================
 * 2. HẰNG SỐ ĐỒNG BỘ & PHÂN VÙNG BỘ NHỚ FLASH W25Q128 (16MB)
 * ============================================================================ */
#define SYNC_BYTE_1             0xAA
#define SYNC_BYTE_2             0x55

#define LOG_RECORD_MAGIC        0xCAFEBABEUL
#define CRASH_META_MAGIC        0xB1AC8B0EUL
#define OFFLINE_TELEM_MAGIC     0xABCD1234UL

#define BLACKBOX_WINDOW_LEN     16    // 10s trước (-10..-1) + Lúc đâm (0) + 5s sau (+1..+5)

// Vùng 1: Lưu 32 vụ tai nạn (Mỗi vụ 1 Sector = 4KB = 0x1000, từ 0x010000 -> 0x02FFFF)
#define CRASH_SLOT_BASE_ADDR    0x010000UL
#define CRASH_SLOT_COUNT        32
#define FLASH_SECTOR_SIZE       0x1000UL
#define CRASH_SYNC_FLAG_OFFSET  0x00FEUL
#define CRASH_RECORDS_OFFSET    0x0100UL

// Vùng 2: Hàng đợi Store-and-Forward lộ trình Offline (64 Sector = 256KB = 4096 bản ghi)
#define TELEM_QUEUE_BASE_ADDR   0x030000UL
#define TELEM_QUEUE_SECTORS     64
#define TELEM_SLOT_SIZE         64
#define TELEM_SLOTS_PER_SECTOR  (FLASH_SECTOR_SIZE / TELEM_SLOT_SIZE)
#define TELEM_TOTAL_SLOTS       (TELEM_QUEUE_SECTORS * TELEM_SLOTS_PER_SECTOR)

/* ============================================================================
 * 3. CẤU TRÚC GÓI TIN NHỊ PHÂN 45 BYTES TỪ STM32F401 (GIỮ NGUYÊN 100% TƯƠNG THÍCH)
 * ============================================================================ */
#pragma pack(push, 1)
typedef struct {
    uint8_t  magic_1;        // 0xAA
    uint8_t  magic_2;        // 0x55
    uint32_t seq_num;        // Số thứ tự gói tin
    uint32_t timestamp_us;   // Thời gian (us)
    float    accel[3];       // Ax, Ay, Az (g)
    float    gyro[3];        // Gx, Gy, Gz (deg/s)
    float    roll;           // Góc Roll Kalman (Độ)
    float    pitch;          // Góc Pitch Kalman (Độ)
    uint8_t  crash_state;    // 0: Bình thường, 1: Phanh gấp, 2: Ngã xe, 3: Va chạm
    uint16_t crc16;          // Checksum CRC16-CCITT
} TelemetryPacket_t;

/* 4. BẢN GHI TỪNG GIÂY TRONG CỬA SỔ 15S HỘP ĐEN (34 BYTES <= 64 BYTES SLOT) */
typedef struct {
    uint32_t magic;          // 0xCAFEBABE
    uint32_t unix_time;      // Thời gian thực UTC (Epoch seconds)
    int8_t   rel_sec;        // Mốc thời gian: từ -10s đến +5s (0s là lúc đâm)
    uint8_t  crash_state;    // Trạng thái tại giây đó
    float    roll;           // Góc Roll (Độ)
    float    pitch;          // Góc Pitch (Độ)
    float    max_g;          // Gia tốc đỉnh G trong giây đó
    float    latitude;       // Vĩ độ GPS
    float    longitude;      // Kinh độ GPS
    float    speed_kmh;      // Vận tốc (km/h)
} BlackboxLogRecord_t;

/* 5. HEADER METADATA CỦA MỖI VỤ TAI NẠN LƯU TRÊN W25Q128 */
typedef struct {
    uint32_t magic;          // 0xB1AC8B0E
    uint32_t event_id;       // Mã tăng dần của vụ tai nạn
    uint32_t unix_time;      // Thời điểm va chạm T=0s (UTC Epoch)
    uint8_t  crash_type;     // 2: Ngã xe bất động, 3: Va chạm mạnh
    float    peak_g;         // Lực va chạm cực đại (G)
    float    impact_roll;    // Góc Roll lúc T=0s
    float    impact_pitch;   // Góc Pitch lúc T=0s
    float    latitude;       // Vĩ độ lúc va chạm
    float    longitude;      // Kinh độ lúc va chạm
    float    speed_kmh;      // Tốc độ lúc va chạm
} CrashEventMeta_t;

/* 6. BẢN GHI HÀNH TRÌNH OFFLINE (STORE-AND-FORWARD QUEUE - ĐÚNG 64 BYTES) */
typedef struct {
    uint32_t magic;          // 0xABCD1234
    uint32_t seq_id;         // Số thứ tự điểm hành trình
    uint32_t unix_time;      // Thời gian thực UTC
    float    roll;           // Góc Roll
    float    pitch;          // Góc Pitch
    float    g_total;        // Tổng hợp lực G
    double   latitude;       // Vĩ độ GPS
    double   longitude;      // Kinh độ GPS
    float    speed_kmh;      // Vận tốc km/h
    uint8_t  crash_state;    // Trạng thái xe
    uint8_t  satellites;     // Số vệ tinh
    uint8_t  armed;          // Chế độ khóa chống trộm
    uint8_t  reserved[8];    // Đệm tròn byte
    uint8_t  synced_flag;    // 0xFF = Chưa đồng bộ Cloud, 0x00 = Đã đẩy lên Cloud
} OfflineTelemetrySlot_t;
#pragma pack(pop)

/* 7. DỮ LIỆU ĐỊNH VỊ & THỜI GIAN THỰC GPS U-BLOX M10 */
typedef struct {
    bool     is_valid;
    double   latitude;
    double   longitude;
    float    speed_kmh;
    float    course_deg;
    uint8_t  satellites;
    uint32_t unix_time;      // UTC Timestamp giải mã trực tiếp từ $GNRMC
} GPSData_t;

/* 8. CẤU HÌNH HỆ THỐNG IOT & CHỐNG TRỘM (LƯU TRONG NVS FLASH) */
typedef struct {
    char     device_id[24];
    char     wifi_ssid[36];
    char     wifi_pass[64];
    char     mqtt_host[64];
    uint16_t mqtt_port;
    char     tg_bot_token[64];
    char     tg_chat_id[24];
    bool     armed;              // Bật/Tắt chế độ khóa xe chống trộm
    double   parked_lat;         // Tọa độ tâm Geofence lúc khóa xe
    double   parked_lon;
    float    geofence_radius_m;  // Bán kính cảnh báo dắt xe (mặc định 50m)
} IoTSystemConfig_t;

#endif
