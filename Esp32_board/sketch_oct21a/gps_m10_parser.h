#ifndef GPS_M10_PARSER_H
#define GPS_M10_PARSER_H

#include "config_types.h"

extern volatile uint32_t gpsNmeaCount;

class GPS_M10 {
private:
    String nmeaLine = "";

    double convertNMEAToDecimal(const String &val, const String &dir) {
        if (val.length() < 4) return 0.0;
        int dotIndex = val.indexOf('.');
        if (dotIndex < 2) return 0.0;
        int degLen = dotIndex - 2;
        double degrees = val.substring(0, degLen).toDouble();
        double minutes = val.substring(degLen).toDouble();
        double dec = degrees + (minutes / 60.0);
        if (dir == "S" || dir == "W") dec = -dec;
        return dec;
    }

    String getField(const String &data, char separator, int index) {
        int found = 0;
        int strIndex[] = { 0, -1 };
        int maxIndex = data.length() - 1;
        for (int i = 0; i <= maxIndex && found <= index; i++) {
            if (data.charAt(i) == separator || i == maxIndex) {
                found++;
                strIndex[0] = strIndex[1] + 1;
                strIndex[1] = (i == maxIndex) ? i + 1 : i;
            }
        }
        return found > index ? data.substring(strIndex[0], strIndex[1]) : "";
    }

    // Chuyển đổi ngày giờ UTC từ câu $GNRMC (hhmmss.ss + ddmmyy) sang Unix Timestamp
    uint32_t parseNmeaToUnixTime(const String &timeStr, const String &dateStr) {
        if (timeStr.length() < 6 || dateStr.length() < 6) return 0;

        int hour = timeStr.substring(0, 2).toInt();
        int min  = timeStr.substring(2, 4).toInt();
        int sec  = timeStr.substring(4, 6).toInt();

        int day  = dateStr.substring(0, 2).toInt();
        int mon  = dateStr.substring(2, 4).toInt();
        int year = 2000 + dateStr.substring(4, 6).toInt();

        if (year < 2024 || year > 2099 || mon < 1 || mon > 12 || day < 1 || day > 31) return 0;

        // Thuật toán Howard Hinnant đổi ngày dương lịch sang số ngày tính từ 1970-01-01
        int y = year - (mon <= 2 ? 1 : 0);
        int era = (y >= 0 ? y : y - 399) / 400;
        unsigned yoe = (unsigned)(y - era * 400);
        unsigned doy = (153 * (mon + (mon > 2 ? -3 : 9)) + 2) / 5 + day - 1;
        unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
        int32_t days = era * 146097 + (int32_t)doe - 719468;
        if (days < 0) return 0;

        return (uint32_t)days * 86400UL + (uint32_t)hour * 3600UL + (uint32_t)min * 60UL + (uint32_t)sec;
    }

    void parseLine(String line, volatile GPSData_t *gps) {
        line.trim();
        if (!line.startsWith("$G")) return;

        // Bỏ phần checksum *XX ở cuối câu NMEA để trường cuối không bị dính dấu '*'
        int starIdx = line.indexOf('*');
        if (starIdx > 0) {
            line = line.substring(0, starIdx);
        }

        gpsNmeaCount++;

        // 1. Giải mã $GNRMC / $GPRMC (Trạng thái Fix, Tọa độ, Vận tốc, Góc hướng, Thời gian UTC)
        if (line.startsWith("$GNRMC") || line.startsWith("$GPRMC")) {
            String timeField = getField(line, ',', 1);
            String status    = getField(line, ',', 2);
            String dateField = getField(line, ',', 9);

            uint32_t ts = parseNmeaToUnixTime(timeField, dateField);
            if (ts > 1700000000UL) {
                gps->unix_time = ts;
            }

            if (status == "A") {
                double lat = convertNMEAToDecimal(getField(line, ',', 3), getField(line, ',', 4));
                double lon = convertNMEAToDecimal(getField(line, ',', 5), getField(line, ',', 6));
                if (lat != 0.0 && lon != 0.0) {
                    gps->is_valid   = true;
                    gps->latitude   = lat;
                    gps->longitude  = lon;
                    gps->speed_kmh  = getField(line, ',', 7).toFloat() * 1.852f;
                    gps->course_deg = getField(line, ',', 8).toFloat();
                }
            }
        }
        // 2. Giải mã $GNGGA / $GPGGA (Tọa độ, Fix Quality và Số vệ tinh)
        else if (line.startsWith("$GNGGA") || line.startsWith("$GPGGA")) {
            int fixQual = getField(line, ',', 6).toInt();
            int usedSat = getField(line, ',', 7).toInt();
            if (usedSat >= 0) gps->satellites = (uint8_t)usedSat;

            if (fixQual > 0) {
                double lat = convertNMEAToDecimal(getField(line, ',', 2), getField(line, ',', 3));
                double lon = convertNMEAToDecimal(getField(line, ',', 4), getField(line, ',', 5));
                if (lat != 0.0 && lon != 0.0) {
                    gps->is_valid  = true;
                    gps->latitude  = lat;
                    gps->longitude = lon;
                }
            }
        }
        // 3. Giải mã $GNGLL / $GPGLL (Dự phòng tọa độ)
        else if (line.startsWith("$GNGLL") || line.startsWith("$GPGLL")) {
            String status = getField(line, ',', 6);
            if (status == "A") {
                double lat = convertNMEAToDecimal(getField(line, ',', 1), getField(line, ',', 2));
                double lon = convertNMEAToDecimal(getField(line, ',', 3), getField(line, ',', 4));
                if (lat != 0.0 && lon != 0.0) {
                    gps->is_valid  = true;
                    gps->latitude  = lat;
                    gps->longitude = lon;
                }
            }
        }
    }

public:
    void feed(char c, volatile GPSData_t *gps) {
        if (c == '$') {
            nmeaLine = "$";
        } else if (c == '\n' || c == '\r') {
            if (nmeaLine.startsWith("$G")) {
                parseLine(nmeaLine, gps);
            }
            nmeaLine = "";
        } else if (nmeaLine.length() > 0 && nmeaLine.length() < 120 && c >= 32 && c <= 126) {
            nmeaLine += c;
        }
    }
};

#endif
