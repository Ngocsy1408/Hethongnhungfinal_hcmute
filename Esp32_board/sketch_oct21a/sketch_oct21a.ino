#include <Arduino.h>
#include <Preferences.h>
#include "config_types.h"
#include "w25q128_flash.h"
#include "gps_m10_parser.h"
#include "sim_a7680c.h"
#include "iot_cloud_manager.h"
#include "ble_app_config.h"

/* 2 Bộ Hardware UART độc lập cho STM32 + SIM Backup & GPS u-blox M10 */
HardwareSerial STM32_UART(1); // RX = GPIO 17 (Nhận STM32 100Hz), TX = GPIO 5/4 (Phát SMS dự phòng sang SIM)
HardwareSerial GPS_UART(2);   // RX = GPIO 18 (Nhận GPS M10), TX = GPIO 8 (115200 baud)

W25Q128_Flash     flashMemory;
GPS_M10           gpsParser;
SIM_A7680C        simModem(&STM32_UART);
Preferences       nvsPrefs;
IoTSystemConfig_t iotConfig;
IoTCloudManager   iotCloud;

/* Biến toàn cục trạng thái hệ thống */
String                     sosPhoneNumber     = "0342018857";
volatile TelemetryPacket_t latestIMU;
volatile GPSData_t         latestGPS          = {false, 0.0, 0.0, 0.0f, 0.0f, 0, 0};
volatile bool              sosTriggered       = false;
volatile bool              sosHandled         = false;
volatile bool              theftAlertActive   = false;
volatile bool              forceSyncRequested = false;
volatile float             peakImpactG        = 1.0f;
volatile float             secMaxG            = 1.0f;
volatile float             latestTotalG       = 1.0f;

bool     isZeroCalibrated = false;
float    offsetRoll       = 0.0f;
float    offsetPitch      = 0.0f;
float    armedBaseRoll    = 0.0f;
float    armedBasePitch   = 0.0f;

uint8_t  rxBuffer[sizeof(TelemetryPacket_t)];
uint16_t rxIndex           = 0;
uint32_t rxByteCount       = 0;
volatile uint32_t gpsByteCount = 0;
volatile uint32_t gpsNmeaCount = 0;

BlackboxLogRecord_t preCrashRing[10];
uint8_t             preRingIdx = 0;
BlackboxLogRecord_t fullCrashWindow[BLACKBOX_WINDOW_LEN];

/* Cấu trúc gói lệnh cho Task phát SOS bất đồng bộ (không làm trễ bộ thu hộp đen 1Hz) */
typedef struct {
    bool      pending;
    float     roll;
    float     pitch;
    float     maxG;
    uint8_t   crashType;
    GPSData_t gps;
} PendingSosDispatch_t;

volatile PendingSosDispatch_t pendingSos = {false, 0.0f, 0.0f, 1.0f, 2, {false, 0, 0, 0, 0, 0, 0}};

// Khởi động & khóa baudrate 115200 cho GPS u-blox M10
void wakeUpGpsM10() {
    const uint8_t ubxEnableNMEA[] = {
        0xB5, 0x62, 0x06, 0x00, 0x14, 0x00, 0x01, 0x00, 0x00, 0x00,
        0xD0, 0x08, 0x00, 0x00, 0x00, 0xC2, 0x01, 0x00, 0x07, 0x00,
        0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0xC0, 0x7E
    };

    long bauds[] = {115200, 38400, 9600, 57600, 230400};
    for (int i = 0; i < 5; i++) {
        GPS_UART.end();
        GPS_UART.setRxBufferSize(2048);
        GPS_UART.begin(bauds[i], SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
        GPS_UART.write(ubxEnableNMEA, sizeof(ubxEnableNMEA));
        delay(150);
    }

    GPS_UART.end();
    GPS_UART.setRxBufferSize(2048);
    GPS_UART.begin(115200, SERIAL_8N1, GPS_RX_PIN, GPS_TX_PIN);
    Serial.println("✅ [GPS M10] Đã kích hoạt & khóa cố định ở 115200 baud!");
}

uint16_t Calculate_CRC16(const uint8_t *data, uint16_t length) {
    uint16_t crc = 0xFFFF;
    for (uint16_t i = 0; i < length; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (uint8_t j = 0; j < 8; j++) {
            if (crc & 0x8000) crc = (crc << 1) ^ 0x1021;
            else crc <<= 1;
        }
    }
    return crc;
}

const char* getCrashStateText(uint8_t state) {
    switch (state) {
        case 0:  return "BINH THUONG";
        case 1:  return "PHANH GAP!";
        case 2:  return "⚠️ NGA XE!";
        case 3:  return "💥 VA CHAM!";
        case 99: return "LOI CAM BIEN IMU!";
        default: return "UNKNOWN";
    }
}

BlackboxLogRecord_t takeCurrentSnapshot(int8_t relSec, float g_val) {
    BlackboxLogRecord_t rec;
    rec.magic       = LOG_RECORD_MAGIC;
    rec.unix_time   = Get_Current_Unix_Time();
    rec.rel_sec     = relSec;
    rec.crash_state = latestIMU.crash_state;
    rec.roll        = latestIMU.roll;
    rec.pitch       = latestIMU.pitch;
    rec.max_g       = g_val;
    rec.latitude    = (float)latestGPS.latitude;
    rec.longitude   = (float)latestGPS.longitude;
    rec.speed_kmh   = latestGPS.speed_kmh;
    return rec;
}

/* ============================================================================
 * TASK 1 (CORE 0): GỬI CẢNH BÁO SOS BẤT ĐỒNG BỘ (TELEGRAM HTTPS + SMS DỰ PHÒNG)
 * Tách riêng để không bao giờ gây trễ chu kỳ lấy mẫu 1.000s của Hộp Đen!
 * ============================================================================ */
void Task_SOS_Dispatcher(void *pvParameters) {
    for (;;) {
        if (pendingSos.pending) {
            PendingSosDispatch_t job;
            memcpy(&job, (const void*)&pendingSos, sizeof(PendingSosDispatch_t));
            pendingSos.pending = false;

            String title = (job.crashType == 3) ? "VA CHẠM MẠNH!" : "NGÃ XE BẤT ĐỘNG!";
            iotCloud.sendTelegramSOSDirect(title, job.roll, job.pitch, job.maxG, job.gps);

            simModem.sendEmergencySOS(
                sosPhoneNumber,
                job.roll,
                job.pitch,
                job.maxG,
                job.gps,
                job.crashType
            );
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

/* ============================================================================
 * TASK 2 (CORE 0): QUẢN LÝ KẾT NỐI IOT CLOUD, MQTT, OTA & STORE-AND-FORWARD
 * ============================================================================ */
void Task_IoT_Cloud_Worker(void *pvParameters) {
    for (;;) {
        iotCloud.loop();
        vTaskDelay(pdMS_TO_TICKS(25));
    }
}

/* ============================================================================
 * TASK 3 (CORE 0): QUẢN LÝ HỘP ĐEN 15S, CHỐNG TRỘM & HÀNG RÀO ĐỊA LÝ GEOFENCE
 * ============================================================================ */
void Task_Blackbox_Manager(void *pvParameters) {
    uint32_t lastPrintMs      = 0;
    uint32_t lastOneSecMs     = millis();
    uint32_t lastTheftAlertMs = 0;
    bool     recordingPost    = false;
    uint8_t  postSecCount     = 0;
    float    capturedPeakG    = 1.0f;

    for (;;) {
        if (Serial.available()) {
            Process_Command_Input(Serial.readStringUntil('\n'));
        }

        uint32_t now = millis();

        // Chu kỳ đúng 1.000 giây: Thu mẫu Hộp đen & Giám sát Chống trộm / Geofence
        if (now - lastOneSecMs >= 1000) {
            lastOneSecMs = now;
            float g_this_sec = secMaxG;
            secMaxG = 1.0f;

            // 1. Thu thập Ring-Buffer 10s trước tai nạn hoặc 5s sau tai nạn
            if (!recordingPost) {
                preCrashRing[preRingIdx] = takeCurrentSnapshot(0, g_this_sec);
                preRingIdx = (preRingIdx + 1) % 10;
            } else {
                postSecCount++;
                fullCrashWindow[10 + postSecCount] = takeCurrentSnapshot((int8_t)postSecCount, g_this_sec);
                Serial.printf("⏳ [HỘP ĐEN] Đang thu diễn biến SAU tai nạn: Giây T+%ds / +5s...\n", postSecCount);

                if (postSecCount >= 5) {
                    recordingPost = false;
                    CrashEventMeta_t savedMeta;
                    uint8_t savedSlot = 0;
                    bool flashOk = flashMemory.saveCrashEvent(fullCrashWindow, capturedPeakG, &savedMeta, &savedSlot);
                    Serial.print(flashMemory.getCrashHistorySummary());

                    // Đẩy ngay toàn bộ gói 15s lên Cloud MQTT (nếu mất mạng thì Flash giữ cờ 0xFF chờ Sync bù!)
                    if (iotCloud.isCloudConnected()) {
                        if (iotCloud.publishCrashWindow(savedMeta, fullCrashWindow, false)) {
                            if (flashOk) flashMemory.markCrashSynced(savedSlot);
                        }
                    }

                    BLE_SendToPhone("💾 Da luu 15s Hop Den (#" + String(savedMeta.event_id) + ") & dong bo Cloud!\n");
                }
            }

            // 2. Giám sát Chống trộm (Rung lắc / Dựng xe) & Hàng rào địa lý (Geofencing)
            if (iotConfig.armed && (now - lastTheftAlertMs >= 15000)) {
                float dRoll  = fabsf(latestIMU.roll - armedBaseRoll);
                float dPitch = fabsf(latestIMU.pitch - armedBasePitch);
                bool motionTamper = (dRoll > 15.0f || dPitch > 15.0f || g_this_sec > 1.38f);

                float distMoved = 0.0f;
                bool geofenceBreach = false;
                if (latestGPS.is_valid && iotConfig.parked_lat != 0.0 && iotConfig.parked_lon != 0.0) {
                    distMoved = Calculate_Haversine_Meters(
                        iotConfig.parked_lat, iotConfig.parked_lon,
                        latestGPS.latitude, latestGPS.longitude
                    );
                    if (distMoved > iotConfig.geofence_radius_m) {
                        geofenceBreach = true;
                    }
                }

                if (geofenceBreach || motionTamper) {
                    theftAlertActive = true;
                    lastTheftAlertMs = now;
                    GPSData_t gpsSnap;
                    memcpy(&gpsSnap, (const void*)&latestGPS, sizeof(GPSData_t));

                    if (geofenceBreach) {
                        String msg = "CẢNH BÁO TRỘM XE: Xe bị di chuyển " + String(distMoved, 1) +
                                     "m vượt khỏi vùng khóa Geofence (" + String(iotConfig.geofence_radius_m, 0) + "m)!";
                        Serial.println("🚨 " + msg);
                        iotCloud.publishAlert("GEOFENCE_BREACH", msg, gpsSnap.latitude, gpsSnap.longitude, distMoved);
                        iotCloud.sendTelegramSOSDirect(msg, latestIMU.roll, latestIMU.pitch, g_this_sec, gpsSnap);
                        BLE_SendToPhone("🚨 " + msg + "\n");
                    } else {
                        String msg = "CẢNH BÁO RUNG LẮC/DỰNG XE TRÁI PHÉP (ΔRoll=" + String(dRoll, 1) +
                                     "°, Lực=" + String(g_this_sec, 2) + "G)!";
                        Serial.println("🚨 " + msg);
                        iotCloud.publishAlert("THEFT_MOTION", msg, gpsSnap.latitude, gpsSnap.longitude, g_this_sec);
                        iotCloud.sendTelegramSOSDirect(msg, latestIMU.roll, latestIMU.pitch, g_this_sec, gpsSnap);
                        BLE_SendToPhone("🚨 " + msg + "\n");
                    }
                }
            }
        }

        // Phát hiện khoảnh khắc Tai nạn T=0s
        if (sosTriggered && !sosHandled) {
            sosHandled    = true;
            recordingPost = true;
            postSecCount  = 0;
            capturedPeakG = peakImpactG;
            uint32_t t0   = Get_Current_Unix_Time();

            Serial.println("\n🚨 [PHÁT HIỆN TAI NẠN @ T=0s] Đóng băng 10s quá khứ, phát SOS Cloud & thu tiếp 5s sau va chạm!");
            for (int i = 0; i < 10; i++) {
                int ringPos = (preRingIdx + i) % 10;
                fullCrashWindow[i] = preCrashRing[ringPos];
                fullCrashWindow[i].rel_sec = (int8_t)(i - 10);
                if (fullCrashWindow[i].unix_time == 0 && t0 > 10) {
                    fullCrashWindow[i].unix_time = t0 - (uint32_t)(10 - i);
                }
            }
            fullCrashWindow[10] = takeCurrentSnapshot(0, capturedPeakG);
            if (fullCrashWindow[10].crash_state < 2) fullCrashWindow[10].crash_state = 2;

            GPSData_t gpsSnap;
            memcpy(&gpsSnap, (const void*)&latestGPS, sizeof(GPSData_t));

            // 1. Báo động tức thời lên Cloud MQTT ở ngay giây T=0s
            String sosTypeStr = (fullCrashWindow[10].crash_state == 3) ? "VA CHẠM MẠNH" : "NGÃ XE BẤT ĐỘNG";
            iotCloud.publishAlert(
                "SOS_TRIGGERED",
                "PHÁT HIỆN TAI NẠN (" + sosTypeStr + " | " + String(capturedPeakG, 2) + "G) - Đang thu 5s hậu va chạm...",
                gpsSnap.latitude,
                gpsSnap.longitude,
                capturedPeakG
            );

            // 2. Báo động sang điện thoại qua BLE
            BLE_SendToPhone("🚨 TAI NAN (" + sosTypeStr + " | " + String(capturedPeakG, 1) + "G)! Dang gui SOS Cloud & SMS...\n");

            // 3. Chuyển tác vụ bắn Telegram HTTPS + SMS 4G sang Task_SOS_Dispatcher (0ms blocking)
            pendingSos.roll      = latestIMU.roll;
            pendingSos.pitch     = latestIMU.pitch;
            pendingSos.maxG      = capturedPeakG;
            pendingSos.crashType = fullCrashWindow[10].crash_state;
            memcpy((void*)&pendingSos.gps, &gpsSnap, sizeof(GPSData_t));
            pendingSos.pending   = true;

            lastOneSecMs = millis();
        }

        if (latestIMU.crash_state == 0 && sosHandled && !recordingPost) {
            sosTriggered = false;
            sosHandled   = false;
            peakImpactG  = 1.0f;
        }

        if (now - lastPrintMs >= 500) {
            lastPrintMs = now;
            Serial.printf("[#%6lu] R:%6.2f° P:%6.2f° G:%.2f | %s || GPS Fix:%d Sat:%2d %.5f,%.5f (%.1fkm/h) || IoT:%s %s\n",
                          (unsigned long)latestIMU.seq_num,
                          latestIMU.roll,
                          latestIMU.pitch,
                          latestTotalG,
                          getCrashStateText(latestIMU.crash_state),
                          latestGPS.is_valid,
                          latestGPS.satellites,
                          latestGPS.latitude,
                          latestGPS.longitude,
                          latestGPS.speed_kmh,
                          iotCloud.isCloudConnected() ? "CLOUD_OK" : (iotCloud.isWiFiConnected() ? "WIFI_ONLY" : "OFFLINE_FLASH"),
                          iotConfig.armed ? "[LOCKED]" : "");
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void setup() {
    Serial.begin(115200);
    delay(500);

    Serial.println("\n==============================================================");
    Serial.println("   HỘP ĐEN XE MÁY IOT HCMUTE (STM32 + ESP32-S3 + CLOUD MQTT)  ");
    Serial.println("==============================================================");

    // 1. Tải cấu hình IoT (Wi-Fi, MQTT, Geofence, Telegram, SĐT) từ NVS
    IoT_Load_Config();
    Serial.printf("⚙️ [CONFIG] DeviceID=%s | WiFi='%s' | MQTT=%s:%u | Armed=%d\n",
                  iotConfig.device_id, iotConfig.wifi_ssid,
                  iotConfig.mqtt_host, iotConfig.mqtt_port, iotConfig.armed ? 1 : 0);

    // 2. Khởi tạo Flash W25Q128 (Multi-Slot Store-and-Forward) & Bluetooth BLE
    flashMemory.begin(W25Q_CS_PIN, W25Q_SCK_PIN, W25Q_MISO_PIN, W25Q_MOSI_PIN);
    BLE_Init_Server();

    // 3. Đánh thức & khóa cố định GPS u-blox M10 trên UART2 (RX=18, TX=8 @ 115200)
    wakeUpGpsM10();

    // 4. Mở UART1 nhận gói Kalman 100Hz từ STM32 (RX=17) & phát SMS dự phòng (TX=5/4)
    int simTxPin = simModem.detectSimTxPin();
    STM32_UART.setRxBufferSize(2048);
    STM32_UART.begin(115200, SERIAL_8N1, STM32_RX_PIN, simTxPin);
    simModem.initModem();
    while (STM32_UART.available()) STM32_UART.read();

    // 5. Khởi chạy các tiến trình FreeRTOS chuyên biệt trên Core 0
    xTaskCreatePinnedToCore(Task_Blackbox_Manager, "BlackboxMgr",  8192, NULL, 3, NULL, 0);
    xTaskCreatePinnedToCore(Task_IoT_Cloud_Worker, "IoTCloudMgr",  8192, NULL, 2, NULL, 0);
    xTaskCreatePinnedToCore(Task_SOS_Dispatcher,   "SosDispatch",  8192, NULL, 1, NULL, 0);
}

void loop() {
    static uint32_t tiltStartMs = 0;

    // 1. Giải mã gói tin nhị phân Kalman 100Hz từ STM32F401 trên UART1 (Core 1 Real-time)
    while (STM32_UART.available()) {
        uint8_t b = STM32_UART.read();
        rxByteCount++;

        if (rxIndex == 0 && b != SYNC_BYTE_1) continue;
        if (rxIndex == 1 && b != SYNC_BYTE_2) {
            rxIndex = (b == SYNC_BYTE_1) ? 1 : 0;
            continue;
        }

        rxBuffer[rxIndex++] = b;

        if (rxIndex == sizeof(TelemetryPacket_t)) {
            rxIndex = 0;
            uint16_t calc_crc = Calculate_CRC16(rxBuffer, sizeof(TelemetryPacket_t) - 2);
            TelemetryPacket_t tempPkt;
            memcpy(&tempPkt, rxBuffer, sizeof(TelemetryPacket_t));

            if (calc_crc == tempPkt.crc16) {
                if (!isZeroCalibrated) {
                    offsetRoll  = tempPkt.roll;
                    offsetPitch = tempPkt.pitch;
                    armedBaseRoll  = 0.0f;
                    armedBasePitch = 0.0f;
                    isZeroCalibrated = true;
                }

                float relRoll = tempPkt.roll - offsetRoll;
                while (relRoll > 180.0f)  relRoll -= 360.0f;
                while (relRoll < -180.0f) relRoll += 360.0f;

                float relPitch = tempPkt.pitch - offsetPitch;
                while (relPitch > 180.0f)  relPitch -= 360.0f;
                while (relPitch < -180.0f) relPitch += 360.0f;

                tempPkt.roll  = relRoll;
                tempPkt.pitch = relPitch;

                float g_total = sqrtf(tempPkt.accel[0]*tempPkt.accel[0] +
                                      tempPkt.accel[1]*tempPkt.accel[1] +
                                      tempPkt.accel[2]*tempPkt.accel[2]);
                latestTotalG = g_total;
                if (g_total > peakImpactG) peakImpactG = g_total;
                if (g_total > secMaxG)     secMaxG     = g_total;

                if (g_total > 3.5f) {
                    tempPkt.crash_state = 3; // Va chạm mạnh
                } else if (fabsf(relRoll) > 55.0f || fabsf(relPitch) > 55.0f) {
                    if (tiltStartMs == 0) tiltStartMs = millis();
                    else if (millis() - tiltStartMs >= 1500) tempPkt.crash_state = 2; // Ngã xe bất động > 1.5s
                    else tempPkt.crash_state = 0;
                } else {
                    tiltStartMs = 0;
                    // Giữ trạng thái Phanh gấp (1) từ STM32 hoặc phát hiện gia tốc hãm lớn (>1.65G mà chưa va chạm)
                    if (tempPkt.crash_state != 1 && g_total > 1.75f && fabsf(relRoll) < 35.0f) {
                        tempPkt.crash_state = 1;
                    } else if (tempPkt.crash_state != 1) {
                        tempPkt.crash_state = 0;
                    }
                }

                memcpy((void*)&latestIMU, &tempPkt, sizeof(TelemetryPacket_t));

                if ((tempPkt.crash_state == 2 || tempPkt.crash_state == 3) && !sosTriggered) {
                    sosTriggered = true;
                }
            }
        }
    }

    // 2. Đọc liên tục bản tin NMEA từ GPS u-blox M10 trên UART2
    while (GPS_UART.available()) {
        uint8_t c = GPS_UART.read();
        if (c != 0x00) {
            gpsByteCount++;
            gpsParser.feed((char)c, &latestGPS);
        }
    }

    delay(1);
}
