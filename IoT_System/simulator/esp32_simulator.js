/**
 * BỘ GIẢ LẬP PHẦN CỨNG ESP32-S3 + STM32F401 HỘP ĐEN XE MÁY HCMUTE
 * - Mô phỏng lộ trình thực tế dọc đường Võ Văn Ngân -> Ngã tư Thủ Đức -> Cổng HCMUTE
 * - Tương thích 100% tập lệnh điều khiển 2 chiều từ Web Dashboard (ARM, DISARM, ZERO, TEST, SYNC, SDT:...)
 * - Tự động tái hiện đầy đủ: Ôm cua nghiêng xe, Phanh gấp, Va chạm + Hộp đen 15s & Đồng bộ bù W25Q128
 */
const mqtt = require('mqtt');

const BROKER_URL = process.env.MQTT_URL || 'mqtt://127.0.0.1:1883';
const DEVICE_ID = process.env.DEVICE_ID || 'HCMUTE-BB-01';
const AUTO_DEMO_CRASH = process.argv.includes('--auto-crash');

// Lộ trình quanh Trường ĐH Sư Phạm Kỹ Thuật TP.HCM (Số 1 Võ Văn Ngân, Thủ Đức)
const WAYPOINTS = [
  [10.8489, 106.7662], // Ngã tư Thủ Đức
  [10.8494, 106.7681], // Võ Văn Ngân đoạn đầu
  [10.8500, 106.7702], // Gần Nhà thiếu nhi Thủ Đức
  [10.8507, 106.7719], // Cổng chính ĐH Sư Phạm Kỹ Thuật TP.HCM (HCMUTE)
  [10.8515, 106.7734], // Khuôn viên Lê Văn Chí / Khu E HCMUTE
  [10.8522, 106.7718], // Vòng quanh Hoàng Diệu 2
  [10.8508, 106.7695], // Quay về Võ Văn Ngân
];

let seq = 1;
let crashEventId = 1;
let armed = false;
let geofenceM = 50;
let parkedLat = WAYPOINTS[3][0];
let parkedLon = WAYPOINTS[3][1];
let sosPhone = '0342018857';

let routeT = 0;
const preRing = [];
let crashSim = null; // { step: 0..5, t0, impactSnap, preWindow }

function interpolateRoute(t) {
  const n = WAYPOINTS.length;
  const idx = Math.floor(t) % n;
  const next = (idx + 1) % n;
  const frac = t - Math.floor(t);
  return [
    WAYPOINTS[idx][0] + (WAYPOINTS[next][0] - WAYPOINTS[idx][0]) * frac,
    WAYPOINTS[idx][1] + (WAYPOINTS[next][1] - WAYPOINTS[idx][1]) * frac,
  ];
}

const client = mqtt.connect(BROKER_URL, {
  clientId: `sim-${DEVICE_ID}-${Math.random().toString(16).slice(2, 6)}`,
});

function pub(subTopic, obj, retain = false) {
  client.publish(`blackbox/${DEVICE_ID}/${subTopic}`, JSON.stringify(obj), { qos: 1, retain });
}

function publishStatus() {
  pub(
    'status',
    {
      device_id: DEVICE_ID,
      online: true,
      ts: Math.floor(Date.now() / 1000),
      ip: '192.168.137.45',
      rssi: -54,
      armed,
      geofence_m: geofenceM,
      parked_lat: parkedLat,
      parked_lon: parkedLon,
      sos_phone: sosPhone,
      pending_crashes: 0,
      pending_telem: 0,
    },
    true
  );
}

function triggerSimulatedCrash(crashType = 3) {
  if (crashSim) return;
  const nowSec = Math.floor(Date.now() / 1000);
  const [lat, lon] = interpolateRoute(routeT);
  const peakG = crashType === 3 ? 4.85 : 2.65;
  const impactRoll = crashType === 3 ? -64.5 : 68.2;
  const impactPitch = crashType === 3 ? -24.0 : 12.5;
  const impactSpeed = 46.8;

  const pre = [];
  for (let i = 0; i < 10; i++) {
    const hist = preRing[preRing.length - 10 + i] || {
      ts: nowSec - (10 - i),
      state: i >= 8 ? 1 : 0,
      roll: (i - 5) * 3.5,
      pitch: i >= 8 ? -9.5 : 1.2,
      max_g: i >= 8 ? 1.85 : 1.05,
      lat: lat - (10 - i) * 0.00008,
      lon: lon - (10 - i) * 0.00008,
      speed_kmh: Math.max(25, 54 - (i >= 8 ? (i - 7) * 5 : 0)),
    };
    pre.push({ ...hist, rel_sec: i - 10 });
  }

  const t0Snap = {
    rel_sec: 0,
    ts: nowSec,
    state: crashType,
    roll: impactRoll,
    pitch: impactPitch,
    max_g: peakG,
    lat,
    lon,
    speed_kmh: impactSpeed,
  };

  crashSim = {
    step: 0,
    eventId: crashEventId++,
    crashType,
    t0: nowSec,
    peakG,
    impactRoll,
    impactPitch,
    lat,
    lon,
    speed_kmh: impactSpeed,
    window: [...pre, t0Snap],
  };

  console.log(`🚨 [SIMULATOR] Phát hiện tai nạn #${crashSim.eventId} @ T=0s (${peakG}G)! Đang thu 5s hậu va chạm...`);
  pub('alert', {
    device_id: DEVICE_ID,
    ts: nowSec,
    type: 'SOS_TRIGGERED',
    message: `PHÁT HIỆN TAI NẠN (${crashType === 3 ? 'VA CHẠM MẠNH' : 'NGÃ XE BẤT ĐỘNG'} | ${peakG}G) - Đang thu 5s hậu va chạm...`,
    lat,
    lon,
    value: peakG,
  });
}

client.on('connect', () => {
  console.log(`✅ [SIMULATOR] Đã kết nối MQTT Broker (${BROKER_URL}) dưới tên thiết bị: ${DEVICE_ID}`);
  client.subscribe(`blackbox/${DEVICE_ID}/cmd`);
  publishStatus();

  if (AUTO_DEMO_CRASH) {
    setTimeout(() => triggerSimulatedCrash(3), 4000);
  }
});

client.on('message', (topic, buf) => {
  const raw = buf.toString('utf8').trim();
  const upper = raw.toUpperCase();
  console.log(`📥 [SIMULATOR NHẬN LỆNH TỪ WEB]: ${raw}`);

  if (upper === 'ARM') {
    armed = true;
    const [lat, lon] = interpolateRoute(routeT);
    parkedLat = lat;
    parkedLon = lon;
    publishStatus();
    pub('alert', {
      device_id: DEVICE_ID,
      ts: Math.floor(Date.now() / 1000),
      type: 'ARMED',
      message: `Đã bật khóa chống trộm & hàng rào địa lý Geofence (${geofenceM}m)`,
      lat: parkedLat,
      lon: parkedLon,
      value: geofenceM,
    });
  } else if (upper === 'DISARM') {
    armed = false;
    publishStatus();
    pub('alert', {
      device_id: DEVICE_ID,
      ts: Math.floor(Date.now() / 1000),
      type: 'DISARMED',
      message: 'Chủ xe đã tắt khóa chống trộm từ xa.',
    });
  } else if (upper.startsWith('GEOFENCE:')) {
    geofenceM = Number(raw.slice(9)) || 50;
    publishStatus();
  } else if (upper.startsWith('SDT:')) {
    sosPhone = raw.slice(4).trim();
    publishStatus();
    pub('alert', {
      device_id: DEVICE_ID,
      ts: Math.floor(Date.now() / 1000),
      type: 'CONFIG',
      message: `Đã cập nhật SĐT khẩn cấp mới: ${sosPhone}`,
    });
  } else if (upper.includes('ZERO')) {
    pub('alert', {
      device_id: DEVICE_ID,
      ts: Math.floor(Date.now() / 1000),
      type: 'CALIBRATED',
      message: 'Đã đặt lại mốc góc nghiêng Roll/Pitch về 0.0°',
    });
  } else if (upper.includes('SYNC')) {
    const nowSec = Math.floor(Date.now() / 1000);
    const [lat, lon] = interpolateRoute(routeT);
    pub('sync_telemetry', {
      device_id: DEVICE_ID,
      count: 3,
      items: [
        { seq: 1, ts: nowSec - 15, roll: 8.2, pitch: 1.1, g_total: 1.04, lat: lat - 0.0003, lon: lon - 0.0003, speed_kmh: 36.5, state: 0, sat: 11 },
        { seq: 2, ts: nowSec - 10, roll: 14.5, pitch: 0.8, g_total: 1.12, lat: lat - 0.0002, lon: lon - 0.0002, speed_kmh: 38.0, state: 0, sat: 11 },
        { seq: 3, ts: nowSec - 5, roll: 4.1, pitch: -1.5, g_total: 1.02, lat: lat - 0.0001, lon: lon - 0.0001, speed_kmh: 34.2, state: 0, sat: 12 },
      ],
    });
  } else if (upper.includes('TEST') || upper.includes('SOS')) {
    triggerSimulatedCrash(3);
  }
});

// Vòng lặp 1Hz phát Telemetry giống hệt ESP32-S3
setInterval(() => {
  if (!client.connected) return;
  const nowSec = Math.floor(Date.now() / 1000);

  if (!armed && !crashSim) {
    routeT += 0.07;
  } else if (armed && !crashSim) {
    // Nếu đang khóa xe, thỉnh thoảng giả lập xe bị dắt dịch chuyển nhẹ
    routeT += 0.03;
  }

  const [lat, lon] = interpolateRoute(routeT);
  let roll = Math.sin(seq * 0.35) * 22;
  let pitch = Math.cos(seq * 0.25) * 4.5;
  let gTotal = 1.0 + Math.abs(Math.sin(seq * 0.35)) * 0.22;
  let speed = armed ? 4.2 : 36 + Math.sin(seq * 0.2) * 12;
  let crashState = 0;

  // Mỗi 28 gói giả lập 1 nhịp phanh gấp nhẹ
  if (!crashSim && !armed && seq % 28 === 0) {
    crashState = 1;
    pitch = -11.5;
    gTotal = 1.88;
    speed = 22.0;
  }

  // Nếu đang trong 5 giây hậu va chạm (T+1s .. T+5s)
  if (crashSim) {
    crashSim.step++;
    roll = crashSim.impactRoll > 0 ? 66.5 : -66.5;
    pitch = 4.2;
    gTotal = crashSim.step === 1 ? 1.95 : 1.01;
    speed = crashSim.step === 1 ? 12.4 : 0.0;
    crashState = 2; // Xe đã đổ nằm bất động

    crashSim.window.push({
      rel_sec: crashSim.step,
      ts: nowSec,
      state: 2,
      roll,
      pitch,
      max_g: gTotal,
      lat: crashSim.lat + crashSim.step * 0.00001,
      lon: crashSim.lon + crashSim.step * 0.00001,
      speed_kmh: speed,
    });

    if (crashSim.step >= 5) {
      console.log(`💾☁️ [SIMULATOR] Đã thu đủ 15s (16 mốc T-10s..T+5s) -> Đẩy hồ sơ #${crashSim.eventId} lên Cloud!`);
      pub('crash', {
        device_id: DEVICE_ID,
        event_id: crashSim.eventId,
        ts: crashSim.t0,
        crash_type: crashSim.crashType,
        peak_g: crashSim.peakG,
        impact_roll: crashSim.impactRoll,
        impact_pitch: crashSim.impactPitch,
        lat: crashSim.lat,
        lon: crashSim.lon,
        speed_kmh: crashSim.speed_kmh,
        synced_from_flash: false,
        window: crashSim.window,
      });
      crashSim = null;
    }
  } else {
    preRing.push({
      ts: nowSec,
      state: crashState,
      roll: Number(roll.toFixed(2)),
      pitch: Number(pitch.toFixed(2)),
      max_g: Number(gTotal.toFixed(2)),
      lat,
      lon,
      speed_kmh: Number(speed.toFixed(1)),
    });
    if (preRing.length > 15) preRing.shift();
  }

  // Kiểm tra giả lập chống trộm Geofence khi xe đang khóa
  if (armed && seq % 8 === 0) {
    const dLat = (lat - parkedLat) * 111320;
    const dLon = (lon - parkedLon) * 111320 * Math.cos((lat * Math.PI) / 180);
    const movedM = Math.sqrt(dLat * dLat + dLon * dLon);
    if (movedM > geofenceM) {
      pub('alert', {
        device_id: DEVICE_ID,
        ts: nowSec,
        type: 'GEOFENCE_BREACH',
        message: `CẢNH BÁO TRỘM XE: Xe bị dắt ${movedM.toFixed(1)}m vượt khỏi vùng khóa Geofence (${geofenceM}m)!`,
        lat,
        lon,
        value: Number(movedM.toFixed(1)),
      });
    }
  }

  pub('telemetry', {
    device_id: DEVICE_ID,
    seq: seq++,
    ts: nowSec,
    roll: Number(roll.toFixed(2)),
    pitch: Number(pitch.toFixed(2)),
    g_total: Number(gTotal.toFixed(2)),
    peak_g: crashState >= 2 ? 4.85 : Number(gTotal.toFixed(2)),
    accel: [0.12, Number((Math.sin((roll * Math.PI) / 180)).toFixed(2)), Number(gTotal.toFixed(2))],
    gyro: [1.5, -0.8, 4.2],
    crash_state: crashState,
    armed,
    theft_alert: false,
    gps: {
      valid: true,
      lat,
      lon,
      speed_kmh: Number(speed.toFixed(1)),
      sat: 14,
    },
    net: {
      wifi: true,
      rssi: -52,
    },
  });
}, 1000);
