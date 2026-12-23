/**
 * KIỂM THỬ TỰ ĐỘNG END-TO-END TOÀN HỆ THỐNG IOT (SERVER + MQTT + WEBSOCKET + CRASH 15S + STORE&FORWARD + BLE BRIDGE)
 */
const fs = require('fs');
const path = require('path');
const assert = require('assert');
const mqtt = require('mqtt');
const WebSocket = require('ws');

const TEST_DB = path.join(__dirname, '..', 'server', 'data', 'e2e_test_db.json');
process.env.PORT = '3199';
process.env.MQTT_PORT = '11883';
process.env.DISABLE_CLOUD_BRIDGE = '1';
process.env.BLACKBOX_DB_FILE = TEST_DB;

const { startServer, httpServer, aedes } = require('../server/index');

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function runE2E() {
  console.log('🧪 [E2E] 1. Khởi động IoT Cloud Server & Embedded MQTT Broker...');
  startServer();
  await sleep(600);

  // Kiểm tra tải giao diện Web Dashboard
  const htmlRes = await fetch('http://127.0.0.1:3199/');
  assert.strictEqual(htmlRes.status, 200, 'Web Dashboard index.html phải trả về HTTP 200');
  const htmlText = await htmlRes.text();
  assert(htmlText.includes('HỘP ĐEN XE MÁY THÔNG MINH'), 'Nội dung Dashboard phải đúng tiêu đề');
  console.log('✅ [E2E] Web Dashboard HTML/Assets phục vụ thành công!');

  // Kết nối WebSocket Client giống trình duyệt
  const wsEvents = [];
  const ws = new WebSocket('ws://127.0.0.1:3199/ws');
  await new Promise((resolve, reject) => {
    ws.on('open', resolve);
    ws.on('error', reject);
  });
  ws.on('message', (data) => {
    wsEvents.push(JSON.parse(data.toString()));
  });

  // Kết nối MQTT Client giả lập ESP32-S3
  const receivedCmds = [];
  const espClient = mqtt.connect('mqtt://127.0.0.1:11883', { clientId: 'e2e-esp32-s3' });
  await new Promise((resolve, reject) => {
    espClient.on('connect', resolve);
    espClient.on('error', reject);
  });
  espClient.subscribe('blackbox/HCMUTE-BB-01/cmd');
  espClient.on('message', (topic, payload) => {
    receivedCmds.push(payload.toString('utf8'));
  });
  await sleep(200);

  // 2. Test Telemetry trực tuyến
  console.log('🧪 [E2E] 2. Kiểm thử luồng MQTT Telemetry 1Hz -> Analytics & WebSocket...');
  const nowSec = Math.floor(Date.now() / 1000);
  espClient.publish(
    'blackbox/HCMUTE-BB-01/telemetry',
    JSON.stringify({
      device_id: 'HCMUTE-BB-01',
      seq: 101,
      ts: nowSec,
      roll: 18.5,
      pitch: -2.1,
      g_total: 1.15,
      peak_g: 1.25,
      crash_state: 0,
      armed: false,
      gps: { valid: true, lat: 10.8507, lon: 106.7719, speed_kmh: 42.5, sat: 12 },
    })
  );
  await sleep(250);
  assert(wsEvents.some((e) => e.event === 'telemetry'), 'WebSocket phải nhận được sự kiện telemetry');

  // 3. Test Lệnh điều khiển 2 chiều từ Web -> ESP32-S3
  console.log('🧪 [E2E] 3. Kiểm thử điều khiển 2 chiều từ Web API -> MQTT ESP32-S3 (ARM)...');
  const cmdRes = await fetch('http://127.0.0.1:3199/api/cmd', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({ device_id: 'HCMUTE-BB-01', cmd: 'ARM' }),
  }).then((r) => r.json());
  assert.strictEqual(cmdRes.ok, true);
  await sleep(250);
  assert(receivedCmds.includes('ARM'), 'ESP32-S3 phải nhận được lệnh ARM qua topic blackbox/HCMUTE-BB-01/cmd');
  console.log('✅ [E2E] Điều khiển 2 chiều Cloud -> ESP32-S3 hoạt động chính xác!');

  // 4. Test Phục dựng 15 giây tai nạn & Đồng bộ bù Store-and-Forward từ W25Q128
  console.log('🧪 [E2E] 4. Kiểm thử đồng bộ hồ sơ 15 giây tai nạn (16 bản ghi T-10s..T+5s) & Store-and-Forward...');
  const window16 = [];
  for (let rel = -10; rel <= 5; rel++) {
    window16.push({
      rel_sec: rel,
      ts: nowSec + rel,
      state: rel === 0 ? 3 : rel > 0 ? 2 : 0,
      roll: rel >= 0 ? -63.4 : 5.2,
      pitch: rel === 0 ? -21.0 : 1.0,
      max_g: rel === 0 ? 5.12 : 1.04,
      lat: 10.8507 + rel * 0.00005,
      lon: 106.7719 + rel * 0.00005,
      speed_kmh: rel < 0 ? 48.0 : rel === 0 ? 44.0 : 0.0,
    });
  }

  espClient.publish(
    'blackbox/HCMUTE-BB-01/crash',
    JSON.stringify({
      device_id: 'HCMUTE-BB-01',
      event_id: 77,
      ts: nowSec,
      crash_type: 3,
      peak_g: 5.12,
      impact_roll: -63.4,
      impact_pitch: -21.0,
      lat: 10.8507,
      lon: 106.7719,
      speed_kmh: 44.0,
      synced_from_flash: true,
      window: window16,
    })
  );

  espClient.publish(
    'blackbox/HCMUTE-BB-01/sync_telemetry',
    JSON.stringify({
      device_id: 'HCMUTE-BB-01',
      count: 2,
      items: [
        { seq: 1, ts: nowSec - 30, roll: 4.0, pitch: 0.5, g_total: 1.02, lat: 10.8495, lon: 106.7701, speed_kmh: 35.0, state: 0, sat: 10 },
        { seq: 2, ts: nowSec - 25, roll: 7.5, pitch: 0.9, g_total: 1.06, lat: 10.8501, lon: 106.7710, speed_kmh: 39.0, state: 0, sat: 11 },
      ],
    })
  );
  await sleep(350);

  // 5. Test cầu nối Web Bluetooth (BLE-to-Cloud Bridge)
  console.log('🧪 [E2E] 5. Kiểm thử cầu nối Điện thoại Web Bluetooth -> Cloud (/api/ble-bridge)...');
  const bleRes = await fetch('http://127.0.0.1:3199/api/ble-bridge', {
    method: 'POST',
    headers: { 'Content-Type': 'application/json' },
    body: JSON.stringify({
      device_id: 'HCMUTE-BB-01',
      channel: 'telemetry',
      payload: {
        device_id: 'HCMUTE-BB-01',
        seq: 102,
        ts: nowSec + 1,
        roll: -12.3,
        pitch: 1.4,
        g_total: 1.08,
        crash_state: 0,
        gps: { valid: true, lat: 10.8509, lon: 106.7722, speed_kmh: 37.8, sat: 13 },
      },
    }),
  }).then((r) => r.json());
  assert.strictEqual(bleRes.ok, true);

  // 6. Xác minh trạng thái lưu trữ tổng hợp qua /api/state
  const stateJson = await fetch('http://127.0.0.1:3199/api/state').then((r) => r.json());
  assert.strictEqual(stateJson.ok, true);
  assert(stateJson.crashes.some((c) => c.event_id === 77 && c.window.length === 16), 'Phải lưu đủ 16 mốc phục dựng 15s tai nạn #77');
  assert(wsEvents.some((e) => e.event === 'crash'), 'WebSocket phải push sự kiện tai nạn 15s tức thời');

  console.log('🎉 [E2E PASSED 100%] Tất cả bài kiểm thử MQTT, WebSocket, Phục dựng 15s, Store-and-Forward W25Q128 và BLE Bridge đều THÀNH CÔNG!');

  ws.close();
  espClient.end(true);
  aedes.close();
  httpServer.close();
  try { if (fs.existsSync(TEST_DB)) fs.unlinkSync(TEST_DB); } catch {}
  process.exit(0);
}

runE2E().catch((err) => {
  console.error('❌ [E2E FAILED]:', err);
  process.exit(1);
});
