#ifndef W25Q128_FLASH_H
#define W25Q128_FLASH_H

#include <SPI.h>
#include <stddef.h>
#include "config_types.h"

static_assert(sizeof(BlackboxLogRecord_t) <= 64, "BlackboxLogRecord_t must fit in 64-byte slot");
static_assert(sizeof(CrashEventMeta_t) <= CRASH_SYNC_FLAG_OFFSET, "CrashEventMeta_t must not overlap sync byte");
static_assert(sizeof(OfflineTelemetrySlot_t) <= TELEM_SLOT_SIZE, "OfflineTelemetrySlot_t must fit in 64-byte slot");

class W25Q128_Flash {
private:
    uint8_t csPin   = W25Q_CS_PIN;
    uint8_t sckPin  = W25Q_SCK_PIN;
    uint8_t misoPin = W25Q_MISO_PIN;
    uint8_t mosiPin = W25Q_MOSI_PIN;

    SemaphoreHandle_t spiMutex = NULL;

    uint32_t nextCrashEventId  = 1;
    uint8_t  nextCrashSlot     = 0;
    uint8_t  latestCrashSlot   = 0;
    bool     hasSavedCrash     = false;

    uint32_t nextTelemSeqId    = 1;
    uint16_t nextTelemSlot     = 0;

    inline void csLow()  { digitalWrite(csPin, LOW); }
    inline void csHigh() { digitalWrite(csPin, HIGH); }

    bool lockBus(uint32_t timeoutMs = 1500) {
        if (spiMutex == NULL) return true;
        return (xSemaphoreTake(spiMutex, pdMS_TO_TICKS(timeoutMs)) == pdTRUE);
    }

    void unlockBus() {
        if (spiMutex != NULL) xSemaphoreGive(spiMutex);
    }

    void waitBusyUnlocked() {
        csLow();
        SPI.transfer(0x05);
        uint32_t t0 = millis();
        while ((SPI.transfer(0x00) & 0x01) && (millis() - t0 < 2000)) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
        csHigh();
    }

    void writeEnableUnlocked() {
        csLow();
        SPI.transfer(0x06);
        csHigh();
    }

    void readBytesUnlocked(uint32_t addr, uint8_t *buf, uint16_t len) {
        waitBusyUnlocked();
        csLow();
        SPI.transfer(0x03);
        SPI.transfer((addr >> 16) & 0xFF);
        SPI.transfer((addr >> 8) & 0xFF);
        SPI.transfer(addr & 0xFF);
        for (uint16_t i = 0; i < len; i++) buf[i] = SPI.transfer(0x00);
        csHigh();
    }

    // Ghi dữ liệu trong phạm vi 1 Page (<= 256 bytes, không vượt ranh giới 256-byte page)
    void writePageUnlocked(uint32_t addr, const uint8_t *buf, uint16_t len) {
        waitBusyUnlocked();
        writeEnableUnlocked();
        csLow();
        SPI.transfer(0x02);
        SPI.transfer((addr >> 16) & 0xFF);
        SPI.transfer((addr >> 8) & 0xFF);
        SPI.transfer(addr & 0xFF);
        for (uint16_t i = 0; i < len; i++) SPI.transfer(buf[i]);
        csHigh();
        waitBusyUnlocked();
    }

    void eraseSectorUnlocked(uint32_t addr) {
        waitBusyUnlocked();
        writeEnableUnlocked();
        csLow();
        SPI.transfer(0x20);
        SPI.transfer((addr >> 16) & 0xFF);
        SPI.transfer((addr >> 8) & 0xFF);
        SPI.transfer(addr & 0xFF);
        csHigh();
        waitBusyUnlocked();
    }

    bool probeChipUnlocked(uint8_t sck, uint8_t miso, uint8_t mosi, uint8_t &mfId, uint8_t &memId, uint8_t &capId) {
        SPI.end();
        SPI.begin(sck, miso, mosi, csPin);
        delay(10);

        csLow();
        SPI.transfer(0xAB); // Release Power-down
        csHigh();
        delay(5);

        csLow();
        SPI.transfer(0x9F); // Read JEDEC ID
        mfId  = SPI.transfer(0x00);
        memId = SPI.transfer(0x00);
        capId = SPI.transfer(0x00);
        csHigh();

        return (mfId == 0xEF && capId != 0x00 && capId != 0xFF);
    }

    // Quét các phân vùng để phục hồi con trỏ Ring-Buffer sau khi khởi động lại nguồn
    void scanStorageIndexUnlocked() {
        hasSavedCrash    = false;
        uint32_t maxEvId = 0;
        uint8_t  maxSlot = 0;

        for (uint8_t slot = 0; slot < CRASH_SLOT_COUNT; slot++) {
            uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)slot * FLASH_SECTOR_SIZE;
            CrashEventMeta_t meta;
            readBytesUnlocked(secAddr, (uint8_t*)&meta, sizeof(CrashEventMeta_t));
            if (meta.magic == CRASH_META_MAGIC && meta.event_id >= maxEvId) {
                hasSavedCrash = true;
                maxEvId       = meta.event_id;
                maxSlot       = slot;
            }
        }

        if (hasSavedCrash) {
            latestCrashSlot  = maxSlot;
            nextCrashSlot    = (maxSlot + 1) % CRASH_SLOT_COUNT;
            nextCrashEventId = maxEvId + 1;
        } else {
            latestCrashSlot  = 0;
            nextCrashSlot    = 0;
            nextCrashEventId = 1;
        }

        // Quét hàng đợi Offline Telemetry để tìm vị trí ghi tiếp theo
        uint32_t maxSeq = 0;
        uint16_t foundSlot = 0;
        bool hasAnyTelem = false;

        for (uint16_t s = 0; s < TELEM_TOTAL_SLOTS; s++) {
            uint32_t addr = TELEM_QUEUE_BASE_ADDR + (uint32_t)s * TELEM_SLOT_SIZE;
            uint32_t magic = 0, seq = 0;
            readBytesUnlocked(addr, (uint8_t*)&magic, 4);
            if (magic == OFFLINE_TELEM_MAGIC) {
                readBytesUnlocked(addr + 4, (uint8_t*)&seq, 4);
                if (!hasAnyTelem || seq >= maxSeq) {
                    hasAnyTelem = true;
                    maxSeq      = seq;
                    foundSlot   = s;
                }
            }
        }

        if (hasAnyTelem) {
            nextTelemSeqId = maxSeq + 1;
            nextTelemSlot  = (foundSlot + 1) % TELEM_TOTAL_SLOTS;
        } else {
            nextTelemSeqId = 1;
            nextTelemSlot  = 0;
        }
    }

public:
    bool isConnected = false;

    bool begin(uint8_t cs, uint8_t sck, uint8_t miso, uint8_t mosi) {
        if (spiMutex == NULL) {
            spiMutex = xSemaphoreCreateMutex();
        }
        if (!lockBus()) return false;

        csPin = cs; sckPin = sck; misoPin = miso; mosiPin = mosi;
        pinMode(csPin, OUTPUT);
        csHigh();

        uint8_t mfId = 0, memId = 0, capId = 0;

        if (probeChipUnlocked(sckPin, misoPin, mosiPin, mfId, memId, capId)) {
            isConnected = true;
            Serial.printf("✅ [W25Q128] Kết nối Flash 16MB OK (DO=%d, DI=%d | JEDEC: %02X %02X %02X)\n",
                          misoPin, mosiPin, mfId, memId, capId);
        } else if (probeChipUnlocked(sckPin, mosiPin, misoPin, mfId, memId, capId)) {
            isConnected = true;
            uint8_t tmp = misoPin; misoPin = mosiPin; mosiPin = tmp;
            Serial.printf("✅ [W25Q128] Tự đảo chân & kết nối Flash 16MB OK (DO=%d, DI=%d | JEDEC: %02X %02X %02X)\n",
                          misoPin, mosiPin, mfId, memId, capId);
        } else {
            isConnected = false;
            Serial.printf("⚠️ [W25Q128] Chưa nhận được chip W25Q128 (ID: %02X %02X %02X)\n", mfId, memId, capId);
            unlockBus();
            return false;
        }

        scanStorageIndexUnlocked();
        Serial.printf("📦 [W25Q128 STORE&FORWARD] Lịch sử tai nạn: nextId=#%lu (slot %u/%u) | Queue lộ trình: slot %u/%u\n",
                      (unsigned long)nextCrashEventId, nextCrashSlot, CRASH_SLOT_COUNT,
                      nextTelemSlot, (unsigned)TELEM_TOTAL_SLOTS);
        unlockBus();
        return true;
    }

    // Lưu 1 vụ tai nạn 15 giây (T-10s..T+5s) vào Multi-Slot Ring Buffer kèm cờ chờ Sync Cloud (0xFF)
    bool saveCrashEvent(BlackboxLogRecord_t *windowRecords, float peakG, CrashEventMeta_t *outMeta = NULL, uint8_t *outSlot = NULL) {
        if (!isConnected) {
            if (!begin(csPin, sckPin, misoPin, mosiPin)) return false;
        }
        if (!lockBus()) return false;

        uint8_t slot = nextCrashSlot;
        uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)slot * FLASH_SECTOR_SIZE;

        eraseSectorUnlocked(secAddr);

        CrashEventMeta_t meta;
        memset(&meta, 0, sizeof(meta));
        meta.magic        = CRASH_META_MAGIC;
        meta.event_id     = nextCrashEventId++;
        meta.unix_time    = windowRecords[10].unix_time;
        meta.crash_type   = (windowRecords[10].crash_state >= 2) ? windowRecords[10].crash_state : 2;
        meta.peak_g       = peakG;
        meta.impact_roll  = windowRecords[10].roll;
        meta.impact_pitch = windowRecords[10].pitch;
        meta.latitude     = windowRecords[10].latitude;
        meta.longitude    = windowRecords[10].longitude;
        meta.speed_kmh    = windowRecords[10].speed_kmh;

        // Ghi Header ở đầu Sector (byte 0x0FE mặc định sau erase là 0xFF = Unsynced)
        writePageUnlocked(secAddr, (const uint8_t*)&meta, sizeof(CrashEventMeta_t));

        // Ghi 16 bản ghi (T-10s..T+5s) tại offset 0x100 + i*64 (không bao giờ cắt biên 256-byte page)
        for (uint8_t i = 0; i < BLACKBOX_WINDOW_LEN; i++) {
            windowRecords[i].magic = LOG_RECORD_MAGIC;
            writePageUnlocked(secAddr + CRASH_RECORDS_OFFSET + (uint32_t)i * 64UL,
                              (const uint8_t*)&windowRecords[i],
                              sizeof(BlackboxLogRecord_t));
        }

        latestCrashSlot = slot;
        nextCrashSlot   = (slot + 1) % CRASH_SLOT_COUNT;
        hasSavedCrash   = true;

        if (outMeta) *outMeta = meta;
        if (outSlot) *outSlot = slot;

        Serial.printf("\n💾 [W25Q128] ĐÃ LƯU VỤ TAI NẠN #%lu VÀO SLOT %u (Chờ đồng bộ Cloud)!\n",
                      (unsigned long)meta.event_id, slot);
        unlockBus();
        return true;
    }

    // Hàm tương thích ngược với code cũ
    bool save15SecCrashWindow(BlackboxLogRecord_t *windowRecords) {
        float maxG = 1.0f;
        for (uint8_t i = 0; i < BLACKBOX_WINDOW_LEN; i++) {
            if (windowRecords[i].max_g > maxG) maxG = windowRecords[i].max_g;
        }
        return saveCrashEvent(windowRecords, maxG, NULL, NULL);
    }

    // Tìm vụ tai nạn chưa được đồng bộ lên Cloud (synced_marker == 0xFF)
    bool findNextUnsyncedCrash(uint8_t &outSlot, CrashEventMeta_t &outMeta, BlackboxLogRecord_t *outRecords) {
        if (!isConnected || !lockBus()) return false;

        for (uint8_t slot = 0; slot < CRASH_SLOT_COUNT; slot++) {
            uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)slot * FLASH_SECTOR_SIZE;
            CrashEventMeta_t meta;
            readBytesUnlocked(secAddr, (uint8_t*)&meta, sizeof(CrashEventMeta_t));
            if (meta.magic == CRASH_META_MAGIC) {
                uint8_t syncFlag = 0x00;
                readBytesUnlocked(secAddr + CRASH_SYNC_FLAG_OFFSET, &syncFlag, 1);
                if (syncFlag == 0xFF) {
                    outSlot = slot;
                    outMeta = meta;
                    for (uint8_t i = 0; i < BLACKBOX_WINDOW_LEN; i++) {
                        readBytesUnlocked(secAddr + CRASH_RECORDS_OFFSET + (uint32_t)i * 64UL,
                                          (uint8_t*)&outRecords[i],
                                          sizeof(BlackboxLogRecord_t));
                    }
                    unlockBus();
                    return true;
                }
            }
        }
        unlockBus();
        return false;
    }

    // Đánh dấu vụ tai nạn tại slot đã đồng bộ Cloud thành công (hạ bit 0xFF -> 0x00 trực tiếp trên NOR Flash)
    bool markCrashSynced(uint8_t slot) {
        if (!isConnected || slot >= CRASH_SLOT_COUNT || !lockBus()) return false;
        uint32_t flagAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)slot * FLASH_SECTOR_SIZE + CRASH_SYNC_FLAG_OFFSET;
        uint8_t zero = 0x00;
        writePageUnlocked(flagAddr, &zero, 1);
        unlockBus();
        return true;
    }

    // Ghi 1 điểm hành trình vào hàng đợi Store-and-Forward khi đang mất kết nối mạng
    bool pushOfflineTelemetry(uint32_t unixTime, float roll, float pitch, float gTotal,
                              const GPSData_t &gps, uint8_t crashState, bool armed) {
        if (!isConnected) return false;
        if (!lockBus()) return false;

        uint32_t slotAddr = TELEM_QUEUE_BASE_ADDR + (uint32_t)nextTelemSlot * TELEM_SLOT_SIZE;

        // Nếu bước vào đầu một Sector 4KB mới thì xóa Sector đó để ghi vòng tròn
        if ((nextTelemSlot % TELEM_SLOTS_PER_SECTOR) == 0) {
            eraseSectorUnlocked(slotAddr);
        }

        OfflineTelemetrySlot_t item;
        memset(&item, 0xFF, sizeof(item));
        item.magic       = OFFLINE_TELEM_MAGIC;
        item.seq_id      = nextTelemSeqId++;
        item.unix_time   = unixTime;
        item.roll        = roll;
        item.pitch       = pitch;
        item.g_total     = gTotal;
        item.latitude    = gps.latitude;
        item.longitude   = gps.longitude;
        item.speed_kmh   = gps.speed_kmh;
        item.crash_state = crashState;
        item.satellites  = gps.satellites;
        item.armed       = armed ? 1 : 0;
        item.synced_flag = 0xFF; // 0xFF = Chờ đồng bộ

        writePageUnlocked(slotAddr, (const uint8_t*)&item, sizeof(OfflineTelemetrySlot_t));
        nextTelemSlot = (nextTelemSlot + 1) % TELEM_TOTAL_SLOTS;

        unlockBus();
        return true;
    }

    // Đọc tối đa maxItems điểm hành trình Offline chưa đồng bộ Cloud
    uint8_t fetchUnsyncedTelemetryBatch(OfflineTelemetrySlot_t *outItems, uint16_t *outSlotIndices, uint8_t maxItems) {
        if (!isConnected || maxItems == 0 || !lockBus()) return 0;

        uint8_t count = 0;
        for (uint16_t s = 0; s < TELEM_TOTAL_SLOTS && count < maxItems; s++) {
            uint32_t addr = TELEM_QUEUE_BASE_ADDR + (uint32_t)s * TELEM_SLOT_SIZE;
            uint32_t magic = 0;
            readBytesUnlocked(addr, (uint8_t*)&magic, 4);
            if (magic == OFFLINE_TELEM_MAGIC) {
                uint8_t syncFlag = 0x00;
                readBytesUnlocked(addr + offsetof(OfflineTelemetrySlot_t, synced_flag), &syncFlag, 1);
                if (syncFlag == 0xFF) {
                    readBytesUnlocked(addr, (uint8_t*)&outItems[count], sizeof(OfflineTelemetrySlot_t));
                    outSlotIndices[count] = s;
                    count++;
                }
            }
        }
        unlockBus();
        return count;
    }

    // Đánh dấu các điểm hành trình Offline đã đẩy Cloud thành công
    void markTelemetryBatchSynced(const uint16_t *slotIndices, uint8_t count) {
        if (!isConnected || count == 0 || !lockBus()) return;
        uint8_t zero = 0x00;
        for (uint8_t i = 0; i < count; i++) {
            if (slotIndices[i] < TELEM_TOTAL_SLOTS) {
                uint32_t flagAddr = TELEM_QUEUE_BASE_ADDR +
                                    (uint32_t)slotIndices[i] * TELEM_SLOT_SIZE +
                                    offsetof(OfflineTelemetrySlot_t, synced_flag);
                writePageUnlocked(flagAddr, &zero, 1);
            }
        }
        unlockBus();
    }

    // Đếm số bản ghi tai nạn và lộ trình đang chờ đồng bộ trong W25Q128
    void getPendingSyncCounts(uint8_t &pendingCrashes, uint16_t &pendingTelemetry) {
        pendingCrashes   = 0;
        pendingTelemetry = 0;
        if (!isConnected || !lockBus()) return;

        for (uint8_t slot = 0; slot < CRASH_SLOT_COUNT; slot++) {
            uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)slot * FLASH_SECTOR_SIZE;
            uint32_t magic = 0;
            readBytesUnlocked(secAddr, (uint8_t*)&magic, 4);
            if (magic == CRASH_META_MAGIC) {
                uint8_t syncFlag = 0;
                readBytesUnlocked(secAddr + CRASH_SYNC_FLAG_OFFSET, &syncFlag, 1);
                if (syncFlag == 0xFF) pendingCrashes++;
            }
        }

        for (uint16_t s = 0; s < TELEM_TOTAL_SLOTS; s++) {
            uint32_t addr = TELEM_QUEUE_BASE_ADDR + (uint32_t)s * TELEM_SLOT_SIZE;
            uint32_t magic = 0;
            readBytesUnlocked(addr, (uint8_t*)&magic, 4);
            if (magic == OFFLINE_TELEM_MAGIC) {
                uint8_t syncFlag = 0;
                readBytesUnlocked(addr + offsetof(OfflineTelemetrySlot_t, synced_flag), &syncFlag, 1);
                if (syncFlag == 0xFF) pendingTelemetry++;
            }
        }
        unlockBus();
    }

    // Đánh dấu tất cả các vụ tai nạn trong Flash là "chưa sync" để ép đẩy lại lên Cloud khi cần (Lệnh SYNC)
    String getCrashHistorySummary() {
        if (!isConnected) {
            begin(csPin, sckPin, misoPin, mosiPin);
            if (!isConnected) return "❌ Loi: Chua ket noi duoc chip W25Q128! Kiem tra day SPI.\n";
        }
        if (!hasSavedCrash) {
            return "✅ [W25Q128 OK] Bộ nhớ 16MB sẵn sàng! Hiện chưa có vụ tai nạn nào được ghi.\n";
        }
        if (!lockBus()) return "⚠️ SPI Flash dang ban, thu lai sau!\n";

        uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)latestCrashSlot * FLASH_SECTOR_SIZE;
        CrashEventMeta_t meta;
        readBytesUnlocked(secAddr, (uint8_t*)&meta, sizeof(CrashEventMeta_t));
        uint8_t syncFlag = 0;
        readBytesUnlocked(secAddr + CRASH_SYNC_FLAG_OFFSET, &syncFlag, 1);

        char headerBuf[160];
        snprintf(headerBuf, sizeof(headerBuf),
                 "\n=== PHUC DUNG 15s TAI NAN #%lu (Slot %u | Peak %.1fG | Cloud:%s) ===\n",
                 (unsigned long)meta.event_id,
                 latestCrashSlot,
                 meta.peak_g,
                 (syncFlag == 0x00) ? "SYNCED" : "PENDING");
        String out = String(headerBuf);

        BlackboxLogRecord_t rec;
        for (uint8_t i = 0; i < BLACKBOX_WINDOW_LEN; i++) {
            readBytesUnlocked(secAddr + CRASH_RECORDS_OFFSET + (uint32_t)i * 64UL,
                              (uint8_t*)&rec, sizeof(BlackboxLogRecord_t));
            if (rec.magic == LOG_RECORD_MAGIC) {
                char lineBuf[160];
                const char *tag = (rec.rel_sec == 0) ? "💥 DAM!" : ((rec.crash_state >= 2) ? "⚠️ NGA" : "OK");
                snprintf(lineBuf, sizeof(lineBuf),
                         "[T%+3ds] Roll:%5.1f° Pitch:%5.1f° | %4.1fG | GPS:%.5f,%.5f (%4.1fkm/h) | %s\n",
                         rec.rel_sec, rec.roll, rec.pitch, rec.max_g,
                         rec.latitude, rec.longitude, rec.speed_kmh, tag);
                out += String(lineBuf);
            }
        }
        out += "===================================================================\n";
        unlockBus();
        return out;
    }

    // Đọc vụ tai nạn mới nhất phục vụ đồng bộ lại theo yêu cầu (Lệnh SYNC)
    bool readLatestCrash(CrashEventMeta_t &outMeta, BlackboxLogRecord_t *outRecords) {
        if (!isConnected || !hasSavedCrash || !lockBus()) return false;
        uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)latestCrashSlot * FLASH_SECTOR_SIZE;
        readBytesUnlocked(secAddr, (uint8_t*)&outMeta, sizeof(CrashEventMeta_t));
        if (outMeta.magic != CRASH_META_MAGIC) {
            unlockBus();
            return false;
        }
        for (uint8_t i = 0; i < BLACKBOX_WINDOW_LEN; i++) {
            readBytesUnlocked(secAddr + CRASH_RECORDS_OFFSET + (uint32_t)i * 64UL,
                              (uint8_t*)&outRecords[i], sizeof(BlackboxLogRecord_t));
        }
        unlockBus();
        return true;
    }

    void clearAllLogs() {
        if (!isConnected) begin(csPin, sckPin, misoPin, mosiPin);
        if (!isConnected || !lockBus()) return;

        for (uint8_t slot = 0; slot < CRASH_SLOT_COUNT; slot++) {
            uint32_t secAddr = CRASH_SLOT_BASE_ADDR + (uint32_t)slot * FLASH_SECTOR_SIZE;
            uint32_t magic = 0;
            readBytesUnlocked(secAddr, (uint8_t*)&magic, 4);
            if (magic == CRASH_META_MAGIC) {
                eraseSectorUnlocked(secAddr);
            }
        }

        for (uint16_t sec = 0; sec < TELEM_QUEUE_SECTORS; sec++) {
            uint32_t secAddr = TELEM_QUEUE_BASE_ADDR + (uint32_t)sec * FLASH_SECTOR_SIZE;
            uint32_t magic = 0;
            readBytesUnlocked(secAddr, (uint8_t*)&magic, 4);
            if (magic == OFFLINE_TELEM_MAGIC) {
                eraseSectorUnlocked(secAddr);
            }
        }

        hasSavedCrash    = false;
        latestCrashSlot  = 0;
        nextCrashSlot    = 0;
        nextCrashEventId = 1;
        nextTelemSlot    = 0;
        nextTelemSeqId   = 1;

        unlockBus();
        Serial.println("✅ [W25Q128] Đã xóa sạch toàn bộ lịch sử tai nạn & hàng đợi Offline!");
    }
};

#endif
