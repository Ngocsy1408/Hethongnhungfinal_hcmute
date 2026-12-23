#ifndef BLE_APP_CONFIG_H
#define BLE_APP_CONFIG_H

#include <Arduino.h>
#include <Preferences.h>
#include <WiFi.h>
#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include "config_types.h"
#include "w25q128_flash.h"
#include "iot_cloud_manager.h"

#define SERVICE_UUID           "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"
#define CHARACTERISTIC_UUID_RX "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"
#define CHARACTERISTIC_UUID_TX "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"

extern String                     sosPhoneNumber;
extern IoTSystemConfig_t          iotConfig;
extern IoTCloudManager            iotCloud;
extern Preferences                nvsPrefs;
extern W25Q128_Flash              flashMemory;
extern volatile TelemetryPacket_t latestIMU;
extern volatile GPSData_t         latestGPS;
extern volatile bool              sosTriggered;
extern volatile bool              sosHandled;
extern volatile bool              theftAlertActive;
extern volatile bool              forceSyncRequested;
extern bool                       isZeroCalibrated;
extern float                      armedBaseRoll;
extern float                      armedBasePitch;

BLECharacteristic *pTxCharacteristic = NULL;
volatile bool      deviceConnected   = false;
volatile bool      bleGatewayStream  = false; // Chế độ điện thoại làm BLE-to-Cloud Bridge
SemaphoreHandle_t  bleTxMutex        = NULL;

// Hàng đợi lệnh BLE an toàn ngoài ngữ cảnh ngắt BTC_TASK
static char        bleRxCmdBuf[160];
volatile bool      hasPendingBleCmd  = false;

/* ============================================================================
 * HÀM GỬI DỮ LIỆU QUA BLE (CHIA NHỎ CHUNK 20-BYTE & BẢO VỆ MUTEX)
 * ============================================================================ */
void BLE_SendToPhone(String text) {
    if (!deviceConnected || pTxCharacteristic == NULL || text.length() == 0) {
        return;
    }

    if (bleTxMutex != NULL) {
        if (xSemaphoreTake(bleTxMutex, pdMS_TO_TICKS(1500)) != pdTRUE) return;
    }

    const char *raw = text.c_str();
    size_t totalLen = text.length();
    const size_t CHUNK_SIZE = 20;

    for (size_t offset = 0; offset < totalLen; offset += CHUNK_SIZE) {
        if (!deviceConnected) break;

        size_t chunkLen = (totalLen - offset > CHUNK_SIZE) ? CHUNK_SIZE : (totalLen - offset);
        pTxCharacteristic->setValue((uint8_t*)(raw + offset), chunkLen);
        pTxCharacteristic->notify();

        vTaskDelay(pdMS_TO_TICKS(12));
    }

    if (bleTxMutex != NULL) {
        xSemaphoreGive(bleTxMutex);
    }
}

/* ============================================================================
 * BỘ XỬ LÝ LỆNH HỢP NHẤT (TỪ SERIAL MONITOR, BLUETOOTH BLE VÀ CLOUD MQTT)
 * ============================================================================ */
void Process_Command_Input(String rawCmd) {
    rawCmd.trim();
    if (rawCmd.length() == 0) return;
    Serial.println("\n📥 [NHẬN LỆNH ĐIỀU KHIỂN]: " + rawCmd);

    String cmdUpper = rawCmd;
    cmdUpper.toUpperCase();

    // 1. Cấu hình Wi-Fi / Hotspot động: WIFI:TenWifi,MatKhau
    if (cmdUpper.startsWith("WIFI:")) {
        String args = rawCmd.substring(5);
        int comma = args.indexOf(',');
        if (comma > 0) {
            String newSsid = args.substring(0, comma);
            String newPass = args.substring(comma + 1);
            newSsid.trim();
            newPass.trim();
            memset(iotConfig.wifi_ssid, 0, sizeof(iotConfig.wifi_ssid));
            memset(iotConfig.wifi_pass, 0, sizeof(iotConfig.wifi_pass));
            strncpy(iotConfig.wifi_ssid, newSsid.c_str(), sizeof(iotConfig.wifi_ssid) - 1);
            strncpy(iotConfig.wifi_pass, newPass.c_str(), sizeof(iotConfig.wifi_pass) - 1);
            IoT_Save_Config();
            iotCloud.reconnectWithNewConfig();

            String reply = "✅ Đã lưu Wi-Fi mới: '" + newSsid + "' -> Đang kết nối lại...\n";
            Serial.print(reply);
            BLE_SendToPhone(reply);
        } else {
            BLE_SendToPhone("❌ Cú pháp đúng: WIFI:TenWifi,MatKhau\n");
        }
        return;
    }

    // 2. Cấu hình MQTT Broker động: MQTT:192.168.1.10,1883
    if (cmdUpper.startsWith("MQTT:")) {
        String args = rawCmd.substring(5);
        int comma = args.indexOf(',');
        String host = (comma > 0) ? args.substring(0, comma) : args;
        uint16_t port = (comma > 0) ? (uint16_t)args.substring(comma + 1).toInt() : 1883;
        host.trim();
        if (port == 0) port = 1883;

        if (host.length() > 0) {
            memset(iotConfig.mqtt_host, 0, sizeof(iotConfig.mqtt_host));
            strncpy(iotConfig.mqtt_host, host.c_str(), sizeof(iotConfig.mqtt_host) - 1);
            iotConfig.mqtt_port = port;
            IoT_Save_Config();
            iotCloud.reconnectWithNewConfig();

            String reply = "✅ Đã cập nhật MQTT Broker: " + host + ":" + String(port) + "\n";
            Serial.print(reply);
            BLE_SendToPhone(reply);
        }
        return;
    }

    // 3. Cấu hình Telegram Bot trực tiếp: TG:bot_token,chat_id
    if (cmdUpper.startsWith("TG:")) {
        String args = rawCmd.substring(3);
        int comma = args.indexOf(',');
        if (comma > 0) {
            String tok  = args.substring(0, comma);
            String chat = args.substring(comma + 1);
            tok.trim(); chat.trim();
            memset(iotConfig.tg_bot_token, 0, sizeof(iotConfig.tg_bot_token));
            memset(iotConfig.tg_chat_id,   0, sizeof(iotConfig.tg_chat_id));
            strncpy(iotConfig.tg_bot_token, tok.c_str(),  sizeof(iotConfig.tg_bot_token) - 1);
            strncpy(iotConfig.tg_chat_id,   chat.c_str(), sizeof(iotConfig.tg_chat_id) - 1);
            IoT_Save_Config();
            String reply = "✅ Đã lưu cấu hình Telegram SOS Bot (ChatID: " + chat + ")\n";
            Serial.print(reply);
            BLE_SendToPhone(reply);
        }
        return;
    }

    // 4. Đổi mã thiết bị: DEVID:HCMUTE-BB-01
    if (cmdUpper.startsWith("DEVID:")) {
        String id = rawCmd.substring(6);
        id.trim();
        if (id.length() >= 3 && id.length() < sizeof(iotConfig.device_id)) {
            memset(iotConfig.device_id, 0, sizeof(iotConfig.device_id));
            strncpy(iotConfig.device_id, id.c_str(), sizeof(iotConfig.device_id) - 1);
            IoT_Save_Config();
            iotCloud.reconnectWithNewConfig();
            String reply = "✅ Đã đổi Device ID: " + id + "\n";
            Serial.print(reply);
            BLE_SendToPhone(reply);
        }
        return;
    }

    // 5. Bật/Tắt stream JSON cho chế độ Web Bluetooth Gateway
    if (cmdUpper.startsWith("BLE_STREAM:")) {
        bleGatewayStream = (cmdUpper.indexOf("ON") != -1 || cmdUpper.indexOf("1") != -1);
        Serial.printf("📲 [BLE BRIDGE] Stream JSON qua BLE: %s\n", bleGatewayStream ? "BẬT" : "TẮT");
        return;
    }

    // 6. Bật/Tắt chế độ Khóa xe Chống trộm & Hàng rào địa lý (ARM / DISARM)
    if (cmdUpper == "DISARM" || cmdUpper.indexOf("UNLOCK") != -1) {
        iotConfig.armed  = false;
        theftAlertActive = false;
        IoT_Save_Config();
        String reply = "🔓 Đã TẮT chế độ khóa chống trộm!\n";
        Serial.print(reply);
        BLE_SendToPhone(reply);
        iotCloud.publishStatus(true);
        iotCloud.publishAlert("DISARMED", "Chủ xe đã mở khóa chế độ chống trộm từ xa.");
        return;
    }

    if (cmdUpper == "ARM" || cmdUpper.indexOf("LOCK") != -1) {
        iotConfig.armed      = true;
        theftAlertActive     = false;
        armedBaseRoll        = latestIMU.roll;
        armedBasePitch       = latestIMU.pitch;
        if (latestGPS.latitude != 0.0 && latestGPS.longitude != 0.0) {
            iotConfig.parked_lat = latestGPS.latitude;
            iotConfig.parked_lon = latestGPS.longitude;
        }
        IoT_Save_Config();
        String reply = "🔒 Đã BẬT khóa chống trộm & Geofence (" + String(iotConfig.geofence_radius_m, 0) + "m)!\n";
        Serial.print(reply);
        BLE_SendToPhone(reply);
        iotCloud.publishStatus(true);
        iotCloud.publishAlert("ARMED", "Đã kích hoạt khóa chống trộm & hàng rào địa lý " +
                              String(iotConfig.geofence_radius_m, 0) + "m",
                              iotConfig.parked_lat, iotConfig.parked_lon, iotConfig.geofence_radius_m);
        return;
    }

    // 7. Cài bán kính Geofence (mét): GEOFENCE:50
    if (cmdUpper.startsWith("GEOFENCE:")) {
        float rad = rawCmd.substring(9).toFloat();
        if (rad >= 10.0f && rad <= 5000.0f) {
            iotConfig.geofence_radius_m = rad;
            IoT_Save_Config();
            String reply = "✅ Đã đặt bán kính Geofence: " + String(rad, 0) + "m\n";
            Serial.print(reply);
            BLE_SendToPhone(reply);
            iotCloud.publishStatus(true);
        }
        return;
    }

    // 8. Đổi SĐT SOS: SDT:0889602028
    int sdtPos = cmdUpper.indexOf("SDT:");
    if (sdtPos != -1) {
        String rawPhone = rawCmd.substring(sdtPos + 4);
        String cleanPhone = "";
        for (unsigned int i = 0; i < rawPhone.length(); i++) {
            char c = rawPhone.charAt(i);
            if ((c >= '0' && c <= '9') || c == '+') cleanPhone += c;
        }
        if (cleanPhone.length() >= 9 && cleanPhone.length() <= 15) {
            sosPhoneNumber = cleanPhone;
            IoT_Save_Config();
            String reply = "✅ ĐÃ CẬP NHẬT SĐT SOS MỚI: " + sosPhoneNumber + "\n";
            Serial.print(reply);
            BLE_SendToPhone(reply);
            iotCloud.publishStatus(true);
            iotCloud.publishAlert("CONFIG", "Đã cập nhật SĐT khẩn cấp: " + sosPhoneNumber);
        } else {
            String err = "❌ Lỗi: SĐT không hợp lệ!\n";
            Serial.print(err);
            BLE_SendToPhone(err);
        }
        return;
    }

    // 9. Đặt lại mốc góc nghiêng 0.00°: ZERO
    if (cmdUpper.indexOf("ZERO") != -1) {
        isZeroCalibrated = false;
        Serial.println("✅ Đã đặt lại góc hiện tại làm mốc 0.00°!");
        BLE_SendToPhone("✅ Da dat lai goc 0.00 do!\n");
        iotCloud.publishAlert("CALIBRATED", "Đã hiệu chuẩn lại mốc góc nghiêng Roll/Pitch về 0.0°");
        return;
    }

    // 10. Ép đồng bộ dữ liệu Flash W25Q128 lên Cloud: SYNC
    if (cmdUpper.indexOf("SYNC") != -1) {
        forceSyncRequested = true;
        String reply = "🔄 Đang kích hoạt đồng bộ dữ liệu hộp đen W25Q128 lên Cloud...\n";
        Serial.print(reply);
        BLE_SendToPhone(reply);
        return;
    }

    // 11. Xem trạng thái tổng thể Embedded + IoT: INFO
    if (cmdUpper.indexOf("INFO") != -1) {
        uint8_t pendCrash = 0;
        uint16_t pendTelem = 0;
        flashMemory.getPendingSyncCounts(pendCrash, pendTelem);

        char infoBuf[440];
        snprintf(infoBuf, sizeof(infoBuf),
                 "\n--- TRANG THAI HOP DEN IOT (%s) ---\n"
                 "WiFi: %s (%s) | MQTT: %s (%s:%u)\n"
                 "Chong trom: %s (Geofence %.0fm)\n"
                 "SDT SOS: %s\n"
                 "Roll: %.1f° | Pitch: %.1f° | State: %u\n"
                 "GPS: Fix=%d Sat=%u Speed=%.1fkm/h (%.6f,%.6f)\n"
                 "W25Q128 Queue: %u tai nan, %u diem lo trinh cho Sync\n",
                 iotConfig.device_id,
                 iotCloud.isWiFiConnected() ? iotConfig.wifi_ssid : "DISCONNECTED",
                 WiFi.localIP().toString().c_str(),
                 iotCloud.isCloudConnected() ? "ONLINE" : "OFFLINE",
                 iotConfig.mqtt_host, iotConfig.mqtt_port,
                 iotConfig.armed ? "LOCKED" : "UNLOCKED", iotConfig.geofence_radius_m,
                 sosPhoneNumber.c_str(),
                 latestIMU.roll, latestIMU.pitch, latestIMU.crash_state,
                 latestGPS.is_valid ? 1 : 0, latestGPS.satellites, latestGPS.speed_kmh,
                 latestGPS.latitude, latestGPS.longitude,
                 pendCrash, pendTelem);
        Serial.print(infoBuf);
        BLE_SendToPhone(String(infoBuf));
        return;
    }

    // 12. Đọc lịch sử 15s từ W25Q128: LOG
    if (cmdUpper.indexOf("LOG") != -1) {
        String logStr = flashMemory.getCrashHistorySummary();
        Serial.print(logStr);
        BLE_SendToPhone(logStr);
        return;
    }

    // 13. Xóa lịch sử W25Q128: CLEAR
    if (cmdUpper.indexOf("CLEAR") != -1) {
        flashMemory.clearAllLogs();
        BLE_SendToPhone("✅ Da xoa trang lich su hop den W25Q128!\n");
        iotCloud.publishStatus(true);
        iotCloud.publishAlert("FLASH_CLEAR", "Đã xóa trắng toàn bộ bộ nhớ hộp đen W25Q128");
        return;
    }

    // 14. Kích hoạt thử nghiệm SOS 15s: TEST hoặc SOS
    if (cmdUpper.indexOf("TEST") != -1 || cmdUpper.indexOf("SOS") != -1) {
        sosHandled   = false;
        sosTriggered = true;
        Serial.println("🚨 Đang kích hoạt quy trình SOS khẩn cấp đa kênh (Cloud + Telegram + Flash + SMS)!");
        BLE_SendToPhone("🚨 Dang kich hoat thu nghiem SOS da kenh!\n");
        return;
    }
}

/* ============================================================================
 * TASK XỬ LÝ LỆNH BLE & PHÁT STREAM GATEWAY CHO ĐIỆN THOẠI
 * ============================================================================ */
void Task_BLE_Command_Worker(void *pvParameters) {
    uint32_t lastStreamMs = 0;
    for (;;) {
        if (hasPendingBleCmd) {
            char localBuf[160];
            strncpy(localBuf, (const char*)bleRxCmdBuf, sizeof(localBuf) - 1);
            localBuf[sizeof(localBuf) - 1] = '\0';
            hasPendingBleCmd = false;

            Process_Command_Input(String(localBuf));
        }

        // Nếu Web Bluetooth Bridge đang bật, đẩy gói JSON Telemetry mỗi 1.5s qua BLE sang Điện thoại -> Cloud
        uint32_t now = millis();
        if (deviceConnected && bleGatewayStream && (now - lastStreamMs >= 1500)) {
            lastStreamMs = now;
            String frame = "@TELEM:" + iotCloud.buildLiveTelemetryJson() + "\n";
            BLE_SendToPhone(frame);
        }

        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

/* ============================================================================
 * CALLBACKS SỰ KIỆN KẾT NỐI VÀ NHẬN DỮ LIỆU BLE
 * ============================================================================ */
class MyServerCallbacks: public BLEServerCallbacks {
    void onConnect(BLEServer* pServer) {
        deviceConnected = true;
        Serial.println("📲 [BLUETOOTH] Đã kết nối với Điện thoại / Web Bluetooth Bridge!");
    }

    void onDisconnect(BLEServer* pServer) {
        deviceConnected  = false;
        bleGatewayStream = false;
        Serial.println("🔌 [BLUETOOTH] Đã ngắt kết nối, phát sóng BLE trở lại...");
        pServer->startAdvertising();
    }
};

class MyRxCallbacks: public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pCharacteristic) {
        String val = String(pCharacteristic->getValue().c_str());
        if (val.length() > 0) {
            size_t copyLen = (val.length() < sizeof(bleRxCmdBuf) - 1) ? val.length() : (sizeof(bleRxCmdBuf) - 1);
            memcpy(bleRxCmdBuf, val.c_str(), copyLen);
            bleRxCmdBuf[copyLen] = '\0';
            hasPendingBleCmd = true;
        }
    }
};

/* ============================================================================
 * KHỞI TẠO SERVER BLE NORDIC UART (NUS)
 * ============================================================================ */
void BLE_Init_Server() {
    if (bleTxMutex == NULL) {
        bleTxMutex = xSemaphoreCreateMutex();
    }

    BLEDevice::init("HOP_DEN_XE_MAY");
    BLEServer *pServer = BLEDevice::createServer();
    pServer->setCallbacks(new MyServerCallbacks());
    BLEService *pService = pServer->createService(SERVICE_UUID);

    pTxCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_UUID_TX,
        BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR
    );
    pTxCharacteristic->addDescriptor(new BLE2902());
    pTxCharacteristic->setCallbacks(new MyRxCallbacks());

    BLECharacteristic *pRxCharacteristic = pService->createCharacteristic(
        CHARACTERISTIC_UUID_RX,
        BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR
    );
    pRxCharacteristic->setCallbacks(new MyRxCallbacks());

    pService->start();

    BLEAdvertising *pAdvertising = pServer->getAdvertising();
    pAdvertising->addServiceUUID(SERVICE_UUID);
    pAdvertising->setScanResponse(true);
    pAdvertising->start();

    xTaskCreatePinnedToCore(Task_BLE_Command_Worker, "BleCmdWorker", 8192, NULL, 1, NULL, 0);

    Serial.println("✅ [BLUETOOTH] Đã phát sóng BLE: 'HOP_DEN_XE_MAY'");
}

#endif
