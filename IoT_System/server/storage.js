const fs = require('fs');
const path = require('path');

const DATA_DIR = path.join(__dirname, 'data');
const DB_FILE = process.env.BLACKBOX_DB_FILE || path.join(DATA_DIR, 'blackbox_db.json');

function haversineKm(lat1, lon1, lat2, lon2) {
  if (!lat1 || !lon1 || !lat2 || !lon2) return 0;
  const R = 6371.0;
  const toRad = (deg) => (deg * Math.PI) / 180.0;
  const dLat = toRad(lat2 - lat1);
  const dLon = toRad(lon2 - lon1);
  const a =
    Math.sin(dLat / 2) ** 2 +
    Math.cos(toRad(lat1)) * Math.cos(toRad(lat2)) * Math.sin(dLon / 2) ** 2;
  return R * 2 * Math.atan2(Math.sqrt(a), Math.sqrt(1 - a));
}

class BlackboxStorage {
  constructor() {
    if (!fs.existsSync(DATA_DIR)) {
      fs.mkdirSync(DATA_DIR, { recursive: true });
    }
    this.state = {
      devices: {},
      telemetryHistory: [],
      crashes: [],
      alerts: [],
      settings: {
        telegramBotToken: process.env.TELEGRAM_BOT_TOKEN || '',
        telegramChatId: process.env.TELEGRAM_CHAT_ID || '',
        telegramEnabled: Boolean(process.env.TELEGRAM_BOT_TOKEN && process.env.TELEGRAM_CHAT_ID),
        cloudMqttUrl: process.env.CLOUD_MQTT_URL || 'mqtt://broker.emqx.io:1883',
      },
    };
    this._saveTimer = null;
    this._edgeState = {};
    this.load();
  }

  load() {
    try {
      if (fs.existsSync(DB_FILE)) {
        const raw = JSON.parse(fs.readFileSync(DB_FILE, 'utf8'));
        this.state = {
          ...this.state,
          ...raw,
          settings: { ...this.state.settings, ...(raw.settings || {}) },
        };
      }
    } catch (err) {
      console.warn('[STORAGE] Khởi tạo DB mới do file cũ chưa hợp lệ:', err.message);
    }
  }

  scheduleSave() {
    if (this._saveTimer) return;
    this._saveTimer = setTimeout(() => {
      this._saveTimer = null;
      this.saveNow();
    }, 800);
  }

  saveNow() {
    try {
      const tmpFile = `${DB_FILE}.tmp`;
      fs.writeFileSync(tmpFile, JSON.stringify(this.state, null, 2), 'utf8');
      fs.renameSync(tmpFile, DB_FILE);
    } catch (err) {
      console.error('[STORAGE] Lỗi ghi file DB:', err.message);
    }
  }

  ensureDevice(deviceId) {
    const id = deviceId || 'HCMUTE-BB-01';
    if (!this.state.devices[id]) {
      this.state.devices[id] = {
        device_id: id,
        online: false,
        last_seen_ms: 0,
        ip: '-',
        rssi: -100,
        armed: false,
        theft_alert: false,
        geofence_m: 50,
        parked_lat: 0,
        parked_lon: 0,
        sos_phone: '0342018857',
        pending_crashes: 0,
        pending_telem: 0,
        latest_telemetry: null,
        analytics: {
          total_distance_km: 0,
          max_speed_kmh: 0,
          max_g_recorded: 1.0,
          max_lean_deg: 0,
          hard_brake_count: 0,
          sharp_corner_count: 0,
          overspeed_count: 0,
          crash_count: 0,
          driving_score: 100,
        },
      };
    }
    if (!this._edgeState[id]) {
      this._edgeState[id] = {
        wasHardBrake: false,
        wasSharpCorner: false,
        wasOverspeed: false,
        lastValidLat: 0,
        lastValidLon: 0,
        lastSeq: -1,
      };
    }
    return this.state.devices[id];
  }

  recalcDrivingScore(analytics) {
    const penalty =
      analytics.hard_brake_count * 3 +
      analytics.sharp_corner_count * 2 +
      analytics.overspeed_count * 4 +
      analytics.crash_count * 20;
    analytics.driving_score = Math.max(0, Math.min(100, Math.round(100 - penalty)));
  }

  updateDeviceStatus(payload) {
    const dev = this.ensureDevice(payload.device_id);
    dev.online = Boolean(payload.online);
    dev.last_seen_ms = Date.now();
    if (payload.ip) dev.ip = payload.ip;
    if (typeof payload.rssi === 'number') dev.rssi = payload.rssi;
    if (typeof payload.armed === 'boolean') dev.armed = payload.armed;
    if (typeof payload.geofence_m === 'number') dev.geofence_m = payload.geofence_m;
    if (typeof payload.parked_lat === 'number') dev.parked_lat = payload.parked_lat;
    if (typeof payload.parked_lon === 'number') dev.parked_lon = payload.parked_lon;
    if (payload.sos_phone) dev.sos_phone = payload.sos_phone;
    if (typeof payload.pending_crashes === 'number') dev.pending_crashes = payload.pending_crashes;
    if (typeof payload.pending_telem === 'number') dev.pending_telem = payload.pending_telem;
    this.scheduleSave();
    return dev;
  }

  recordTelemetry(payload, source = 'mqtt') {
    const id = payload.device_id || 'HCMUTE-BB-01';
    const dev = this.ensureDevice(id);
    const edge = this._edgeState[id];

    // Chống trùng lặp gói khi cả Local Broker và Cloud Bridge cùng nhận 1 gói
    if (typeof payload.seq === 'number' && payload.seq > 0 && payload.seq === edge.lastSeq) {
      return null;
    }
    if (typeof payload.seq === 'number') edge.lastSeq = payload.seq;

    const nowSec = Math.floor(Date.now() / 1000);
    const ts = payload.ts && payload.ts > 1700000000 ? payload.ts : nowSec;
    const gps = payload.gps || {
      valid: Boolean(payload.lat && payload.lon),
      lat: payload.lat || 0,
      lon: payload.lon || 0,
      speed_kmh: payload.speed_kmh || 0,
      sat: payload.sat || 0,
    };

    const point = {
      device_id: id,
      seq: payload.seq || 0,
      ts,
      received_at: Date.now(),
      source,
      synced_from_flash: Boolean(payload.synced_from_flash),
      roll: Number(payload.roll || 0),
      pitch: Number(payload.pitch || 0),
      g_total: Number(payload.g_total || 1.0),
      peak_g: Number(payload.peak_g || payload.g_total || 1.0),
      accel: Array.isArray(payload.accel) ? payload.accel : [0, 0, 1],
      gyro: Array.isArray(payload.gyro) ? payload.gyro : [0, 0, 0],
      crash_state: Number(payload.crash_state ?? payload.state ?? 0),
      armed: typeof payload.armed === 'boolean' ? payload.armed : dev.armed,
      theft_alert: Boolean(payload.theft_alert),
      gps: {
        valid: Boolean(gps.valid),
        lat: Number(gps.lat || 0),
        lon: Number(gps.lon || 0),
        speed_kmh: Number(gps.speed_kmh || 0),
        sat: Number(gps.sat || 0),
      },
    };

    dev.online = true;
    dev.last_seen_ms = Date.now();
    dev.armed = point.armed;
    dev.theft_alert = point.theft_alert;
    if (payload.net && typeof payload.net.rssi === 'number') {
      dev.rssi = payload.net.rssi;
    }
    dev.latest_telemetry = point;

    // Cập nhật phân tích hành vi lái xe (Driving Score Analytics)
    const a = dev.analytics;
    const absLean = Math.abs(point.roll);
    if (point.gps.speed_kmh > a.max_speed_kmh) a.max_speed_kmh = Number(point.gps.speed_kmh.toFixed(1));
    if (point.g_total > a.max_g_recorded) a.max_g_recorded = Number(point.g_total.toFixed(2));
    if (absLean > a.max_lean_deg && point.crash_state === 0) a.max_lean_deg = Number(absLean.toFixed(1));

    if (point.gps.valid && point.gps.lat !== 0 && point.gps.lon !== 0) {
      if (edge.lastValidLat !== 0 && edge.lastValidLon !== 0) {
        const dist = haversineKm(edge.lastValidLat, edge.lastValidLon, point.gps.lat, point.gps.lon);
        if (dist > 0.001 && dist < 2.0) {
          a.total_distance_km = Number((a.total_distance_km + dist).toFixed(3));
        }
      }
      edge.lastValidLat = point.gps.lat;
      edge.lastValidLon = point.gps.lon;
    }

    const isHardBrake = point.crash_state === 1;
    if (isHardBrake && !edge.wasHardBrake) a.hard_brake_count++;
    edge.wasHardBrake = isHardBrake;

    const isSharpCorner = point.crash_state === 0 && absLean >= 38;
    if (isSharpCorner && !edge.wasSharpCorner) a.sharp_corner_count++;
    edge.wasSharpCorner = isSharpCorner;

    const isOverspeed = point.gps.speed_kmh > 60;
    if (isOverspeed && !edge.wasOverspeed) a.overspeed_count++;
    edge.wasOverspeed = isOverspeed;

    this.recalcDrivingScore(a);

    this.state.telemetryHistory.push(point);
    if (this.state.telemetryHistory.length > 2000) {
      this.state.telemetryHistory.splice(0, this.state.telemetryHistory.length - 2000);
    }

    this.scheduleSave();
    return point;
  }

  recordSyncedTelemetryBatch(payload) {
    const id = payload.device_id || 'HCMUTE-BB-01';
    const items = Array.isArray(payload.items) ? payload.items : [];
    const added = [];
    for (const raw of items) {
      const pt = this.recordTelemetry(
        {
          device_id: id,
          seq: raw.seq ? 1000000 + Number(raw.seq) : 0,
          ts: raw.ts,
          roll: raw.roll,
          pitch: raw.pitch,
          g_total: raw.g_total,
          crash_state: raw.state,
          synced_from_flash: true,
          gps: {
            valid: Boolean(raw.lat && raw.lon),
            lat: raw.lat,
            lon: raw.lon,
            speed_kmh: raw.speed_kmh,
            sat: raw.sat || 0,
          },
        },
        'flash_sync'
      );
      if (pt) added.push(pt);
    }
    this.scheduleSave();
    return added;
  }

  recordCrashWindow(payload) {
    const id = payload.device_id || 'HCMUTE-BB-01';
    const dev = this.ensureDevice(id);
    const nowSec = Math.floor(Date.now() / 1000);
    const ts = payload.ts && payload.ts > 1700000000 ? payload.ts : nowSec;
    const eventId = Number(payload.event_id || this.state.crashes.length + 1);

    const existingIdx = this.state.crashes.findIndex(
      (c) => c.device_id === id && c.event_id === eventId && Math.abs(c.ts - ts) < 120
    );

    const crashRecord = {
      id: `${id}-CRASH-${eventId}-${ts}`,
      device_id: id,
      event_id: eventId,
      ts,
      received_at: Date.now(),
      crash_type: Number(payload.crash_type || 2),
      crash_label: Number(payload.crash_type) === 3 ? 'VA CHẠM MẠNH' : 'NGÃ XE BẤT ĐỘNG',
      peak_g: Number(payload.peak_g || 1.0),
      impact_roll: Number(payload.impact_roll || 0),
      impact_pitch: Number(payload.impact_pitch || 0),
      lat: Number(payload.lat || 0),
      lon: Number(payload.lon || 0),
      speed_kmh: Number(payload.speed_kmh || 0),
      synced_from_flash: Boolean(payload.synced_from_flash),
      window: Array.isArray(payload.window) ? payload.window : [],
    };

    let isNew = false;
    if (existingIdx >= 0) {
      this.state.crashes[existingIdx] = crashRecord;
    } else {
      isNew = true;
      this.state.crashes.unshift(crashRecord);
      if (this.state.crashes.length > 100) this.state.crashes.length = 100;
      dev.analytics.crash_count = this.state.crashes.filter((c) => c.device_id === id).length;
      if (crashRecord.peak_g > dev.analytics.max_g_recorded) {
        dev.analytics.max_g_recorded = Number(crashRecord.peak_g.toFixed(2));
      }
      this.recalcDrivingScore(dev.analytics);
    }

    this.saveNow();
    return { crashRecord, isNew };
  }

  recordAlert(payload) {
    const id = payload.device_id || 'HCMUTE-BB-01';
    this.ensureDevice(id);
    const nowSec = Math.floor(Date.now() / 1000);
    const ts = payload.ts && payload.ts > 1700000000 ? payload.ts : nowSec;

    // Chống nhân bản alert giống hệt nhau trong 2 giây
    const dup = this.state.alerts.find(
      (a) =>
        a.device_id === id &&
        a.type === payload.type &&
        a.message === payload.message &&
        Math.abs(Date.now() - a.received_at) < 2000
    );
    if (dup) return null;

    const alert = {
      id: `ALT-${Date.now()}-${Math.random().toString(36).slice(2, 6)}`,
      device_id: id,
      ts,
      received_at: Date.now(),
      type: payload.type || 'INFO',
      message: payload.message || '',
      lat: Number(payload.lat || 0),
      lon: Number(payload.lon || 0),
      value: Number(payload.value || 0),
    };

    this.state.alerts.unshift(alert);
    if (this.state.alerts.length > 200) this.state.alerts.length = 200;
    this.scheduleSave();
    return alert;
  }

  updateTelegramSettings({ botToken, chatId, enabled }) {
    if (typeof botToken === 'string') this.state.settings.telegramBotToken = botToken.trim();
    if (typeof chatId === 'string') this.state.settings.telegramChatId = chatId.trim();
    if (typeof enabled === 'boolean') this.state.settings.telegramEnabled = enabled;
    this.saveNow();
    return this.state.settings;
  }

  clearHistory() {
    this.state.telemetryHistory = [];
    this.state.crashes = [];
    this.state.alerts = [];
    for (const dev of Object.values(this.state.devices)) {
      dev.analytics = {
        total_distance_km: 0,
        max_speed_kmh: 0,
        max_g_recorded: 1.0,
        max_lean_deg: 0,
        hard_brake_count: 0,
        sharp_corner_count: 0,
        overspeed_count: 0,
        crash_count: 0,
        driving_score: 100,
      };
    }
    this.saveNow();
  }
}

module.exports = new BlackboxStorage();
