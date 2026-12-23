#ifndef IOT_CLOUD_MANAGER_H
#define IOT_CLOUD_MANAGER_H

#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiClientSecure.h>
#include <HTTPClient.h>
#include <ArduinoOTA.h>
#include <Preferences.h>
#include <PubSubClient.h>
#include <time.h>
#include <math.h>
#include "config_types.h"
#include "w25q128_flash.h"

extern IoTSystemConfig_t          iotConfig;
extern Preferences                nvsPrefs;
extern W25Q128_Flash              flashMemory;
extern String                     sosPhoneNumber;
extern volatile TelemetryPacket_t latestIMU;
extern volatile GPSData_t         latestGPS;
extern volatile float             peakImpactG;
extern volatile float             latestTotalG;
extern volatile bool              theftAlertActive;
extern volatile bool              forceSyncRequested;

// Hàm xử lý lệnh điều khiển hợp nhất (dùng chung cho Serial, BLE và MQTT Cloud)
void Process_Command_Input(String rawCmd);
void BLE_SendToPhone(String text);

/* ============================================================================
 * TIỆN ÍCH THỜI GIAN THỰC (ƯU TIÊN GPS UTC -> FALLBACK NTP SYSTEM CLOCK)
 * ============================================================================ */
inline uint32_t Get_Current_Unix_Time() {
    if (latestGPS.unix_time > 1700000000UL) {
        return latestGPS.unix_time;
    }
    time_t nowSec = time(nullptr);
    if (nowSec > 1700000000L) {
        return (uint32_t)nowSec;
    }
    return millis() / 1000UL;
}

/* ============================================================================
 * TÍNH KHOẢNG CÁCH HAVERSINE (MÉT) PHỤC VỤ HÀNG RÀO ĐỊA LÝ (GEOFENCING)
 * ============================================================================ */
inline float Calculate_Haversine_Meters(double lat1, double lon1, double lat2, double lon2) {
    if (lat1 == 0.0 || lon1 == 0.0 || lat2 == 0.0 || lon2 == 0.0) return 0.0f;
    const double R = 6371000.0;
    double dLat = (lat2 - lat1) * M_PI / 180.0;
    double dLon = (lon2 - lon1) * M_PI / 180.0;
    double a = sin(dLat * 0.5) * sin(dLat * 0.5) +
               cos(lat1 * M_PI / 180.0) * cos(lat2 * M_PI / 180.0) *
               sin(dLon * 0.5) * sin(dLon * 0.5);
    double c = 2.0 * atan2(sqrt(a), sqrt(1.0 - a));
    return (float)(R * c);
}

/* ============================================================================
 * QUẢN LÝ LƯU / ĐỌC CẤU HÌNH IOT TRONG NVS FLASH
 * ============================================================================ */
inline void IoT_Load_Config() {
    nvsPrefs.begin("blackbox", true);
    String devId    = nvsPrefs.getString("dev_id",    "HCMUTE-BB-01");
    String ssid     = nvsPrefs.getString("wifi_ssid", "HOP_DEN_HOTSPOT");
    String pass     = nvsPrefs.getString("wifi_pass", "12345678");
    String mHost    = nvsPrefs.getString("mqtt_host", "broker.emqx.io");
    uint16_t mPort  = nvsPrefs.getUShort("mqtt_port", 1883);
    String tgToken  = nvsPrefs.getString("tg_token",  "");
    String tgChat   = nvsPrefs.getString("tg_chat",   "");

    iotConfig.armed             = nvsPrefs.getBool("armed", false);
    iotConfig.parked_lat        = nvsPrefs.getDouble("park_lat", 0.0);
    iotConfig.parked_lon        = nvsPrefs.getDouble("park_lon", 0.0);
    iotConfig.geofence_radius_m = nvsPrefs.getFloat("geo_rad", 50.0f);
    sosPhoneNumber              = nvsPrefs.getString("sos_phone", "0342018857");
    nvsPrefs.end();

    strncpy(iotConfig.device_id,    devId.c_str(),   sizeof(iotConfig.device_id) - 1);
    strncpy(iotConfig.wifi_ssid,    ssid.c_str(),    sizeof(iotConfig.wifi_ssid) - 1);
    strncpy(iotConfig.wifi_pass,    pass.c_str(),    sizeof(iotConfig.wifi_pass) - 1);
    strncpy(iotConfig.mqtt_host,    mHost.c_str(),   sizeof(iotConfig.mqtt_host) - 1);
    iotConfig.mqtt_port = mPort;
    strncpy(iotConfig.tg_bot_token, tgToken.c_str(), sizeof(iotConfig.tg_bot_token) - 1);
    strncpy(iotConfig.tg_chat_id,   tgChat.c_str(),  sizeof(iotConfig.tg_chat_id) - 1);
}

inline void IoT_Save_Config() {
    nvsPrefs.begin("blackbox", false);
    nvsPrefs.putString("dev_id",    iotConfig.device_id);
    nvsPrefs.putString("wifi_ssid", iotConfig.wifi_ssid);
    nvsPrefs.putString("wifi_pass", iotConfig.wifi_pass);
    nvsPrefs.putString("mqtt_host", iotConfig.mqtt_host);
    nvsPrefs.putUShort("mqtt_port", iotConfig.mqtt_port);
    nvsPrefs.putString("tg_token",  iotConfig.tg_bot_token);
    nvsPrefs.putString("tg_chat",   iotConfig.tg_chat_id);
    nvsPrefs.putBool("armed",       iotConfig.armed);
    nvsPrefs.putDouble("park_lat",  iotConfig.parked_lat);
    nvsPrefs.putDouble("park_lon",  iotConfig.parked_lon);
    nvsPrefs.putFloat("geo_rad",    iotConfig.geofence_radius_m);
    nvsPrefs.putString("sos_phone", sosPhoneNumber);
    nvsPrefs.end();
}

/* ============================================================================
 * LỚP QUẢN LÝ KẾT NỐI CLOUD IOT (WI-FI + MQTT + OTA + STORE&FORWARD + TELEGRAM)
 * ============================================================================ */
class IoTCloudManager {
private:
    WiFiClient   wifiClient;
    PubSubClient mqttClient;
    bool         otaStarted      = false;
    bool         ntpConfigured   = false;
    uint32_t     lastWifiTryMs   = 0;
    uint32_t     lastMqttTryMs   = 0;
    uint32_t     lastTelemPubMs  = 0;
    uint32_t     lastOfflineLogMs= 0;
    uint32_t     lastSyncCheckMs = 0;

    String topicTelemetry() const { return "blackbox/" + String(iotConfig.device_id) + "/telemetry"; }
    String topicCrash()     const { return "blackbox/" + String(iotConfig.device_id) + "/crash"; }
    String topicSync()      const { return "blackbox/" + String(iotConfig.device_id) + "/sync_telemetry"; }
    String topicAlert()     const { return "blackbox/" + String(iotConfig.device_id) + "/alert"; }
    String topicStatus()    const { return "blackbox/" + String(iotConfig.device_id) + "/status"; }
    String topicCmd()       const { return "blackbox/" + String(iotConfig.device_id) + "/cmd"; }

    static String escapeJson(const String &s) {
        String out = "";
        out.reserve(s.length() + 8);
        for (size_t i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c == '"' || c == '\\') { out += '\\'; out += c; }
            else if (c == '\n') out += "\\n";
            else if (c == '\r') out += "";
            else out += c;
        }
        return out;
    }

    static void onMqttMessage(char *topic, byte *payload, unsigned int length) {
        String msg = "";
        msg.reserve(length + 1);
        for (unsigned int i = 0; i < length; i++) {
            msg += (char)payload[i];
        }
        msg.trim();
        if (msg.length() == 0) return;

        Serial.printf("\n☁️ [MQTT CMD RECEIVED] %s -> %s\n", topic, msg.c_str());

        // Hỗ trợ nhận cả lệnh thuần ("ARM", "ZERO", "SDT:...") lẫn JSON {"cmd":"ARM"}
        if (msg.startsWith("{")) {
            int keyIdx = msg.indexOf("\"cmd\"");
            if (keyIdx != -1) {
                int colon = msg.indexOf(':', keyIdx);
                int q1    = msg.indexOf('"', colon + 1);
                int q2    = msg.indexOf('"', q1 + 1);
                if (q1 != -1 && q2 != -1) {
                    String extracted = msg.substring(q1 + 1, q2);
                    Process_Command_Input(extracted);
                    return;
                }
            }
        }
        Process_Command_Input(msg);
    }

    void setupOTA() {
        if (otaStarted) return;
        ArduinoOTA.setHostname(iotConfig.device_id);
        ArduinoOTA.onStart([]() {
            Serial.println("\n🔄 [OTA] Bắt đầu cập nhật Firmware không dây...");
        });
        ArduinoOTA.onEnd([]() {
            Serial.println("\n✅ [OTA] Cập nhật hoàn tất! Khởi động lại...");
        });
        ArduinoOTA.onError([](ota_error_t error) {
            Serial.printf("\n❌ [OTA] Lỗi cập nhật (%u)\n", error);
        });
        ArduinoOTA.begin();
        otaStarted = true;
        Serial.printf("✅ [OTA] Sẵn sàng nạp code không dây tại %s.local (%s)\n",
                      iotConfig.device_id, WiFi.localIP().toString().c_str());
    }

    void ensureWiFi() {
        if (WiFi.status() == WL_CONNECTED) {
            if (!ntpConfigured) {
                configTime(0, 0, "pool.ntp.org", "time.google.com");
                ntpConfigured = true;
            }
            if (!otaStarted) {
                setupOTA();
            }
            return;
        }

        if (strlen(iotConfig.wifi_ssid) == 0) return;

        uint32_t now = millis();
        if (lastWifiTryMs == 0 || (now - lastWifiTryMs >= 10000)) {
            lastWifiTryMs = now;
            Serial.printf("📶 [WI-FI] Đang kết nối tới '%s'...\n", iotConfig.wifi_ssid);
            WiFi.mode(WIFI_STA);
            WiFi.setAutoReconnect(true);
            WiFi.begin(iotConfig.wifi_ssid, iotConfig.wifi_pass);
        }
    }

    void ensureMQTT() {
        if (WiFi.status() != WL_CONNECTED) return;
        if (mqttClient.connected()) return;

        uint32_t now = millis();
        if (lastMqttTryMs != 0 && (now - lastMqttTryMs < 5000)) return;
        lastMqttTryMs = now;

        mqttClient.setServer(iotConfig.mqtt_host, iotConfig.mqtt_port);
        mqttClient.setCallback(IoTCloudManager::onMqttMessage);
        mqttClient.setBufferSize(4096); // Đủ chứa trọn gói JSON 16 bản ghi (15 giây hộp đen)
        mqttClient.setKeepAlive(30);

        String clientId = String(iotConfig.device_id) + "-" + String((uint32_t)ESP.getEfuseMac() & 0xFFFF, HEX);
        String lwtPayload = "{\"device_id\":\"" + String(iotConfig.device_id) + "\",\"online\":false}";

        Serial.printf("☁️ [MQTT] Đang kết nối Broker %s:%u (ClientID: %s)...\n",
                      iotConfig.mqtt_host, iotConfig.mqtt_port, clientId.c_str());

        if (mqttClient.connect(clientId.c_str(), NULL, NULL,
                               topicStatus().c_str(), 1, true, lwtPayload.c_str())) {
            Serial.println("✅ [MQTT] Đã kết nối Cloud Broker thành công!");
            mqttClient.subscribe(topicCmd().c_str(), 1);
            publishStatus(true);
            forceSyncRequested = true; // Vừa có mạng lại -> kích hoạt đồng bộ bù dữ liệu W25Q128 ngay!
        } else {
            Serial.printf("⚠️ [MQTT] Kết nối thất bại (rc=%d), sẽ thử lại sau 5s\n", mqttClient.state());
        }
    }

public:
    IoTCloudManager() : mqttClient(wifiClient) {}

    bool isWiFiConnected() { return WiFi.status() == WL_CONNECTED; }
    bool isCloudConnected() { return WiFi.status() == WL_CONNECTED && mqttClient.connected(); }

    void reconnectWithNewConfig() {
        if (mqttClient.connected()) mqttClient.disconnect();
        WiFi.disconnect();
        lastWifiTryMs = 0;
        lastMqttTryMs = 0;
    }

    void publishStatus(bool online) {
        if (!mqttClient.connected()) return;
        uint8_t pendCrash = 0;
        uint16_t pendTelem = 0;
        flashMemory.getPendingSyncCounts(pendCrash, pendTelem);

        char buf[384];
        snprintf(buf, sizeof(buf),
                 "{\"device_id\":\"%s\",\"online\":%s,\"ts\":%lu,\"ip\":\"%s\",\"rssi\":%d,"
                 "\"armed\":%s,\"geofence_m\":%.1f,\"parked_lat\":%.6f,\"parked_lon\":%.6f,"
                 "\"sos_phone\":\"%s\",\"pending_crashes\":%u,\"pending_telem\":%u}",
                 iotConfig.device_id,
                 online ? "true" : "false",
                 (unsigned long)Get_Current_Unix_Time(),
                 WiFi.localIP().toString().c_str(),
                 WiFi.RSSI(),
                 iotConfig.armed ? "true" : "false",
                 iotConfig.geofence_radius_m,
                 iotConfig.parked_lat,
                 iotConfig.parked_lon,
                 sosPhoneNumber.c_str(),
                 pendCrash,
                 pendTelem);
        mqttClient.publish(topicStatus().c_str(), buf, true);
    }

    String buildLiveTelemetryJson() {
        TelemetryPacket_t imuSnap;
        GPSData_t gpsSnap;
        memcpy(&imuSnap, (const void*)&latestIMU, sizeof(TelemetryPacket_t));
        memcpy(&gpsSnap, (const void*)&latestGPS, sizeof(GPSData_t));

        char buf[560];
        snprintf(buf, sizeof(buf),
                 "{\"device_id\":\"%s\",\"seq\":%lu,\"ts\":%lu,"
                 "\"roll\":%.2f,\"pitch\":%.2f,\"g_total\":%.2f,\"peak_g\":%.2f,"
                 "\"accel\":[%.2f,%.2f,%.2f],\"gyro\":[%.1f,%.1f,%.1f],"
                 "\"crash_state\":%u,\"armed\":%s,\"theft_alert\":%s,"
                 "\"gps\":{\"valid\":%s,\"lat\":%.6f,\"lon\":%.6f,\"speed_kmh\":%.1f,\"sat\":%u},"
                 "\"net\":{\"wifi\":%s,\"rssi\":%d}}",
                 iotConfig.device_id,
                 (unsigned long)imuSnap.seq_num,
                 (unsigned long)Get_Current_Unix_Time(),
                 imuSnap.roll, imuSnap.pitch, latestTotalG, peakImpactG,
                 imuSnap.accel[0], imuSnap.accel[1], imuSnap.accel[2],
                 imuSnap.gyro[0], imuSnap.gyro[1], imuSnap.gyro[2],
                 imuSnap.crash_state,
                 iotConfig.armed ? "true" : "false",
                 theftAlertActive ? "true" : "false",
                 gpsSnap.is_valid ? "true" : "false",
                 gpsSnap.latitude, gpsSnap.longitude, gpsSnap.speed_kmh, gpsSnap.satellites,
                 isWiFiConnected() ? "true" : "false",
                 isWiFiConnected() ? WiFi.RSSI() : -100);
        return String(buf);
    }

    // Đóng gói & đẩy toàn bộ cửa sổ 15 giây tai nạn (16 bản ghi T-10s..T+5s) lên Cloud MQTT
    bool publishCrashWindow(const CrashEventMeta_t &meta, const BlackboxLogRecord_t *records, bool isOfflineSync) {
        if (!mqttClient.connected()) return false;

        String json = "";
        json.reserve(2400);

        char head[340];
        snprintf(head, sizeof(head),
                 "{\"device_id\":\"%s\",\"event_id\":%lu,\"ts\":%lu,\"crash_type\":%u,"
                 "\"peak_g\":%.2f,\"impact_roll\":%.2f,\"impact_pitch\":%.2f,"
                 "\"lat\":%.6f,\"lon\":%.6f,\"speed_kmh\":%.1f,\"synced_from_flash\":%s,\"window\":[",
                 iotConfig.device_id,
                 (unsigned long)meta.event_id,
                 (unsigned long)meta.unix_time,
                 meta.crash_type,
                 meta.peak_g,
                 meta.impact_roll,
                 meta.impact_pitch,
                 meta.latitude,
                 meta.longitude,
                 meta.speed_kmh,
                 isOfflineSync ? "true" : "false");
        json += head;

        for (uint8_t i = 0; i < BLACKBOX_WINDOW_LEN; i++) {
            if (i > 0) json += ",";
            char row[140];
            snprintf(row, sizeof(row),
                     "{\"rel_sec\":%d,\"ts\":%lu,\"state\":%u,\"roll\":%.2f,\"pitch\":%.2f,"
                     "\"max_g\":%.2f,\"lat\":%.6f,\"lon\":%.6f,\"speed_kmh\":%.1f}",
                     records[i].rel_sec,
                     (unsigned long)records[i].unix_time,
                     records[i].crash_state,
                     records[i].roll,
                     records[i].pitch,
                     records[i].max_g,
                     records[i].latitude,
                     records[i].longitude,
                     records[i].speed_kmh);
            json += row;
        }
        json += "]}";

        bool ok = mqttClient.publish(topicCrash().c_str(), json.c_str(), false);
        if (ok) {
            Serial.printf("☁️ [MQTT CRASH] Đã đẩy hồ sơ 15s tai nạn #%lu lên Cloud (%u bytes, offlineSync=%d)!\n",
                          (unsigned long)meta.event_id, (unsigned)json.length(), isOfflineSync ? 1 : 0);
        }
        return ok;
    }

    void publishAlert(const char *alertType, const String &message, double lat = 0.0, double lon = 0.0, float extraVal = 0.0f) {
        if (!mqttClient.connected()) return;
        String safeMsg = escapeJson(message);
        char buf[512];
        snprintf(buf, sizeof(buf),
                 "{\"device_id\":\"%s\",\"ts\":%lu,\"type\":\"%s\",\"message\":\"%s\","
                 "\"lat\":%.6f,\"lon\":%.6f,\"value\":%.2f}",
                 iotConfig.device_id,
                 (unsigned long)Get_Current_Unix_Time(),
                 alertType,
                 safeMsg.c_str(),
                 lat, lon, extraVal);
        mqttClient.publish(topicAlert().c_str(), buf, false);
    }

    // Bắn thông báo SOS khẩn cấp + ghim bản đồ trực tiếp sang Telegram Bot (khi đã cấu hình Token)
    bool sendTelegramSOSDirect(const String &title, float roll, float pitch, float maxG, const GPSData_t &gps) {
        if (!isWiFiConnected()) return false;
        if (strlen(iotConfig.tg_bot_token) < 10 || strlen(iotConfig.tg_chat_id) < 2) return false;

        WiFiClientSecure secureClient;
        secureClient.setInsecure(); // Cho phép gọi nhanh API api.telegram.org trên ESP32
        HTTPClient https;

        String mapUrl = (gps.latitude != 0.0)
            ? ("https://maps.google.com/?q=" + String(gps.latitude, 6) + "," + String(gps.longitude, 6))
            : String("Chua Fix GPS");

        String text = "🚨 [" + String(iotConfig.device_id) + "] " + title + "\n"
                    + "• Lực tác động: " + String(maxG, 2) + " G\n"
                    + "• Góc xe: Roll " + String(roll, 1) + "° | Pitch " + String(pitch, 1) + "°\n"
                    + "• Tốc độ: " + String(gps.speed_kmh, 1) + " km/h\n"
                    + "• Bản đồ: " + mapUrl;

        String apiMsgUrl = "https://api.telegram.org/bot" + String(iotConfig.tg_bot_token) + "/sendMessage";
        if (https.begin(secureClient, apiMsgUrl)) {
            https.addHeader("Content-Type", "application/json");
            String body = "{\"chat_id\":\"" + String(iotConfig.tg_chat_id) + "\",\"text\":\"" + escapeJson(text) + "\"}";
            int code = https.POST(body);
            https.end();
            Serial.printf("📨 [TELEGRAM SOS] Gửi cảnh báo trực tiếp HTTP %d\n", code);
        }

        if (gps.latitude != 0.0 && gps.longitude != 0.0) {
            String apiLocUrl = "https://api.telegram.org/bot" + String(iotConfig.tg_bot_token) + "/sendLocation";
            if (https.begin(secureClient, apiLocUrl)) {
                https.addHeader("Content-Type", "application/json");
                String locBody = "{\"chat_id\":\"" + String(iotConfig.tg_chat_id) + "\","
                               + "\"latitude\":" + String(gps.latitude, 6) + ","
                               + "\"longitude\":" + String(gps.longitude, 6) + "}";
                https.POST(locBody);
                https.end();
            }
        }
        return true;
    }

    // Đồng bộ bù (Store-and-Forward) toàn bộ dữ liệu Tai nạn & Lộ trình bị kẹt trong W25Q128 lúc mất mạng
    void processStoreAndForwardSync() {
        if (!isCloudConnected()) return;

        // 1. Ưu tiên đẩy các hồ sơ Tai nạn 15s chưa sync trước
        uint8_t crashSlot = 0;
        CrashEventMeta_t meta;
        BlackboxLogRecord_t records[BLACKBOX_WINDOW_LEN];
        if (flashMemory.findNextUnsyncedCrash(crashSlot, meta, records)) {
            if (publishCrashWindow(meta, records, true)) {
                flashMemory.markCrashSynced(crashSlot);
                publishAlert("FLASH_SYNC", "Đã đồng bộ bù hồ sơ tai nạn 15s #" + String(meta.event_id) + " từ Flash W25Q128!",
                             meta.latitude, meta.longitude, meta.peak_g);
                publishStatus(true);
            }
            return;
        }

        // 2. Đẩy theo lô (Batch 10 điểm/lần) dữ liệu hành trình Offline
        OfflineTelemetrySlot_t batch[10];
        uint16_t slotIndices[10];
        uint8_t count = flashMemory.fetchUnsyncedTelemetryBatch(batch, slotIndices, 10);
        if (count > 0) {
            String json = "{\"device_id\":\"" + String(iotConfig.device_id) + "\",\"count\":" + String(count) + ",\"items\":[";
            for (uint8_t i = 0; i < count; i++) {
                if (i > 0) json += ",";
                char itemBuf[180];
                snprintf(itemBuf, sizeof(itemBuf),
                         "{\"seq\":%lu,\"ts\":%lu,\"roll\":%.2f,\"pitch\":%.2f,\"g_total\":%.2f,"
                         "\"lat\":%.6f,\"lon\":%.6f,\"speed_kmh\":%.1f,\"state\":%u,\"sat\":%u}",
                         (unsigned long)batch[i].seq_id,
                         (unsigned long)batch[i].unix_time,
                         batch[i].roll, batch[i].pitch, batch[i].g_total,
                         batch[i].latitude, batch[i].longitude,
                         batch[i].speed_kmh, batch[i].crash_state, batch[i].satellites);
                json += itemBuf;
            }
            json += "]}";

            if (mqttClient.publish(topicSync().c_str(), json.c_str(), false)) {
                flashMemory.markTelemetryBatchSynced(slotIndices, count);
                Serial.printf("🔄 [STORE & FORWARD] Đã đẩy bù %u điểm lộ trình Offline từ W25Q128 lên Cloud!\n", count);
                publishStatus(true);
            }
        }
    }

    // Vòng lặp chính của Task IoT chạy độc lập trên Core 0
    void loop() {
        ensureWiFi();
        if (isWiFiConnected() && otaStarted) {
            ArduinoOTA.handle();
        }
        ensureMQTT();

        uint32_t now = millis();

        if (isCloudConnected()) {
            mqttClient.loop();

            // Đẩy gói Telemetry trực tuyến mỗi 1 giây
            if (now - lastTelemPubMs >= 1000) {
                lastTelemPubMs = now;
                String payload = buildLiveTelemetryJson();
                mqttClient.publish(topicTelemetry().c_str(), payload.c_str(), false);
            }

            // Kiểm tra & đẩy bù dữ liệu Offline từ W25Q128 mỗi 2.5 giây (hoặc ngay khi có cờ forceSyncRequested)
            if (forceSyncRequested || (now - lastSyncCheckMs >= 2500)) {
                lastSyncCheckMs = now;
                if (forceSyncRequested) {
                    forceSyncRequested = false;
                    // Nếu người dùng bấm lệnh SYNC thủ công, gửi lại cả vụ tai nạn gần nhất nếu không còn slot pending
                    CrashEventMeta_t latestMeta;
                    BlackboxLogRecord_t latestRecs[BLACKBOX_WINDOW_LEN];
                    uint8_t pendC = 0; uint16_t pendT = 0;
                    flashMemory.getPendingSyncCounts(pendC, pendT);
                    if (pendC == 0 && flashMemory.readLatestCrash(latestMeta, latestRecs)) {
                        publishCrashWindow(latestMeta, latestRecs, true);
                    }
                }
                processStoreAndForwardSync();
            }
        } else {
            // Đang mất mạng Wi-Fi/MQTT -> Tự động ghi hành trình vào hàng đợi Store-and-Forward trên W25Q128 mỗi 5s
            if (now - lastOfflineLogMs >= 5000) {
                lastOfflineLogMs = now;
                TelemetryPacket_t imuSnap;
                GPSData_t gpsSnap;
                memcpy(&imuSnap, (const void*)&latestIMU, sizeof(TelemetryPacket_t));
                memcpy(&gpsSnap, (const void*)&latestGPS, sizeof(GPSData_t));

                if (imuSnap.seq_num > 0 || gpsSnap.is_valid) {
                    flashMemory.pushOfflineTelemetry(
                        Get_Current_Unix_Time(),
                        imuSnap.roll,
                        imuSnap.pitch,
                        latestTotalG,
                        gpsSnap,
                        imuSnap.crash_state,
                        iotConfig.armed
                    );
                }
            }
        }
    }
};

#endif
