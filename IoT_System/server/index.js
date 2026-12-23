const os = require('os');
const path = require('path');
const http = require('http');
const net = require('net');
const express = require('express');
const cors = require('cors');
const { WebSocketServer } = require('ws');
const aedesFactory = require('aedes');
const mqtt = require('mqtt');

const storage = require('./storage');
const telegram = require('./telegram_bot');

const HTTP_PORT = Number(process.env.PORT || 3000);
const LOCAL_MQTT_PORT = Number(process.env.MQTT_PORT || 1883);
const ENABLE_CLOUD_BRIDGE = process.env.DISABLE_CLOUD_BRIDGE !== '1';

const app = express();
app.use(cors());
app.use(express.json({ limit: '2mb' }));
app.use(express.static(path.join(__dirname, 'public')));

const httpServer = http.createServer(app);
const wss = new WebSocketServer({ server: httpServer, path: '/ws' });

/* ============================================================================
 * 1. WEBSOCKET REALTIME BROADCAST TỚI WEB DASHBOARD
 * ============================================================================ */
function broadcastWS(event, data) {
  const payload = JSON.stringify({ event, data, ts: Date.now() });
  for (const client of wss.clients) {
    if (client.readyState === 1) {
      client.send(payload);
    }
  }
}

wss.on('connection', (ws) => {
  ws.send(
    JSON.stringify({
      event: 'init',
      data: {
        devices: storage.state.devices,
        crashes: storage.state.crashes.slice(0, 30),
        alerts: storage.state.alerts.slice(0, 50),
        telemetry: storage.state.telemetryHistory.slice(-300),
        brokerInfo: getBrokerStatusSummary(),
      },
    })
  );
});

/* ============================================================================
 * 2. BỘ XỬ LÝ GÓI TIN HỢP NHẤT (TỪ LOCAL MQTT, CLOUD MQTT & WEB BLE GATEWAY)
 * ============================================================================ */
async function handleBlackboxTopicMessage(topic, rawString, transportSource = 'local_mqtt') {
  if (!topic || !topic.startsWith('blackbox/')) return;
  const parts = topic.split('/');
  if (parts.length < 3) return;

  const deviceId = parts[1];
  const channel = parts.slice(2).join('/');

  let payload;
  try {
    payload = JSON.parse(rawString);
  } catch {
    return;
  }
  if (!payload.device_id) payload.device_id = deviceId;

  if (channel === 'telemetry') {
    const pt = storage.recordTelemetry(payload, transportSource);
    if (pt) {
      broadcastWS('telemetry', {
        point: pt,
        device: storage.ensureDevice(deviceId),
      });
    }
  } else if (channel === 'status') {
    const dev = storage.updateDeviceStatus(payload);
    broadcastWS('device_status', dev);
  } else if (channel === 'crash') {
    const { crashRecord, isNew } = storage.recordCrashWindow(payload);
    const alert = storage.recordAlert({
      device_id: deviceId,
      ts: crashRecord.ts,
      type: 'CRASH_REPORT',
      message: `${crashRecord.crash_label} (#${crashRecord.event_id}) | Đỉnh ${crashRecord.peak_g.toFixed(2)}G | Đã nhận đủ 15 giây hộp đen${crashRecord.synced_from_flash ? ' (Đồng bộ bù từ W25Q128)' : ''}!`,
      lat: crashRecord.lat,
      lon: crashRecord.lon,
      value: crashRecord.peak_g,
    });

    broadcastWS('crash', {
      crash: crashRecord,
      isNew,
      device: storage.ensureDevice(deviceId),
    });
    if (alert) broadcastWS('alert', alert);

    if (isNew) {
      telegram.notifyCrash(storage.state.settings, crashRecord).catch(() => {});
    }
  } else if (channel === 'sync_telemetry') {
    const addedPoints = storage.recordSyncedTelemetryBatch(payload);
    if (addedPoints.length > 0) {
      const alert = storage.recordAlert({
        device_id: deviceId,
        type: 'FLASH_SYNC',
        message: `Đã đồng bộ bù ${addedPoints.length} điểm hành trình Offline từ bộ nhớ Flash W25Q128.`,
        value: addedPoints.length,
      });
      broadcastWS('sync_telemetry', {
        device_id: deviceId,
        points: addedPoints,
        device: storage.ensureDevice(deviceId),
      });
      if (alert) broadcastWS('alert', alert);
    }
  } else if (channel === 'alert') {
    const alert = storage.recordAlert(payload);
    if (alert) {
      broadcastWS('alert', alert);
      telegram.notifySecurityAlert(storage.state.settings, alert).catch(() => {});
    }
  }
}

/* ============================================================================
 * 3. EMBEDDED LOCAL MQTT BROKER (AEDES PORT 1883) + CLOUD MQTT BRIDGE (EMQX)
 * ============================================================================ */
const aedes = aedesFactory();
let localBrokerActive = false;
let localMqttFallbackClient = null;
let cloudMqttClient = null;
let cloudBrokerConnected = false;

aedes.on('publish', (packet, client) => {
  if (!client) return; // Bỏ qua gói nội bộ do chính server phát
  if (packet.topic && packet.topic.startsWith('blackbox/')) {
    handleBlackboxTopicMessage(packet.topic, packet.payload.toString('utf8'), 'local_mqtt');
  }
});

const mqttTcpServer = net.createServer(aedes.handle);

mqttTcpServer.on('error', (err) => {
  if (err.code === 'EADDRINUSE') {
    console.log(`ℹ️ [MQTT LOCAL] Cổng ${LOCAL_MQTT_PORT} đã có Broker khác chạy -> Chuyển sang kết nối Client tới localhost:${LOCAL_MQTT_PORT}`);
    localMqttFallbackClient = mqtt.connect(`mqtt://127.0.0.1:${LOCAL_MQTT_PORT}`);
    localMqttFallbackClient.on('connect', () => {
      localBrokerActive = true;
      localMqttFallbackClient.subscribe('blackbox/+/+');
      broadcastWS('broker_info', getBrokerStatusSummary());
    });
    localMqttFallbackClient.on('message', (topic, buf) => {
      handleBlackboxTopicMessage(topic, buf.toString('utf8'), 'local_mqtt');
    });
  } else {
    console.error('[MQTT LOCAL ERROR]', err.message);
  }
});

function startCloudMqttBridge() {
  const url = storage.state.settings.cloudMqttUrl;
  if (!ENABLE_CLOUD_BRIDGE || !url) return;

  if (cloudMqttClient) {
    try {
      cloudMqttClient.end(true);
    } catch {}
  }

  cloudMqttClient = mqtt.connect(url, {
    clientId: `hcmute-dashboard-srv-${Math.random().toString(16).slice(2, 8)}`,
    reconnectPeriod: 5000,
    connectTimeout: 8000,
  });

  cloudMqttClient.on('connect', () => {
    cloudBrokerConnected = true;
    console.log(`☁️  [CLOUD MQTT BRIDGE] Đã nối thông với ${url} (ESP32 dùng 4G Hotspot khác mạng vẫn điều khiển được!)`);
    cloudMqttClient.subscribe([
      'blackbox/+/telemetry',
      'blackbox/+/status',
      'blackbox/+/crash',
      'blackbox/+/sync_telemetry',
      'blackbox/+/alert',
    ]);
    broadcastWS('broker_info', getBrokerStatusSummary());
  });

  cloudMqttClient.on('close', () => {
    cloudBrokerConnected = false;
    broadcastWS('broker_info', getBrokerStatusSummary());
  });

  cloudMqttClient.on('error', () => {
    cloudBrokerConnected = false;
  });

  cloudMqttClient.on('message', (topic, payloadBuf) => {
    handleBlackboxTopicMessage(topic, payloadBuf.toString('utf8'), 'cloud_mqtt');
  });
}

// Phát lệnh điều khiển xuống thiết bị qua cả Local Broker lẫn Cloud MQTT Bridge
function publishCommandToDevice(deviceId, commandString) {
  const topic = `blackbox/${deviceId}/cmd`;
  const payload = Buffer.from(String(commandString), 'utf8');

  if (localBrokerActive && !localMqttFallbackClient) {
    aedes.publish({ topic, payload, qos: 1, retain: false }, () => {});
  } else if (localMqttFallbackClient && localMqttFallbackClient.connected) {
    localMqttFallbackClient.publish(topic, payload, { qos: 1 });
  }

  if (cloudMqttClient && cloudBrokerConnected) {
    cloudMqttClient.publish(topic, payload, { qos: 1 });
  }
}

function getLocalIPv4List() {
  const nets = os.networkInterfaces();
  const ips = [];
  for (const list of Object.values(nets)) {
    for (const iface of list || []) {
      if (iface.family === 'IPv4' && !iface.internal) {
        ips.push(iface.address);
      }
    }
  }
  return ips;
}

function getBrokerStatusSummary() {
  return {
    localBrokerActive,
    localPort: LOCAL_MQTT_PORT,
    lanIps: getLocalIPv4List(),
    cloudMqttUrl: storage.state.settings.cloudMqttUrl,
    cloudBrokerConnected,
  };
}

/* ============================================================================
 * 4. REST API CHO WEB DASHBOARD & WEB BLUETOOTH GATEWAY
 * ============================================================================ */
app.get('/api/state', (req, res) => {
  res.json({
    ok: true,
    devices: storage.state.devices,
    crashes: storage.state.crashes,
    alerts: storage.state.alerts.slice(0, 80),
    telemetry: storage.state.telemetryHistory.slice(-400),
    brokerInfo: getBrokerStatusSummary(),
    telegram: {
      enabled: storage.state.settings.telegramEnabled,
      chatId: storage.state.settings.telegramChatId,
      hasToken: Boolean(storage.state.settings.telegramBotToken),
    },
  });
});

app.get('/api/crashes', (req, res) => {
  res.json({ ok: true, crashes: storage.state.crashes });
});

app.get('/api/crashes/:id', (req, res) => {
  const item = storage.state.crashes.find((c) => c.id === req.params.id);
  if (!item) return res.status(404).json({ ok: false, error: 'Not found' });
  res.json({ ok: true, crash: item });
});

app.post('/api/cmd', (req, res) => {
  const deviceId = (req.body.device_id || 'HCMUTE-BB-01').trim();
  const cmd = (req.body.cmd || '').trim();
  if (!cmd) return res.status(400).json({ ok: false, error: 'Thiếu lệnh điều khiển (cmd)' });

  publishCommandToDevice(deviceId, cmd);

  const alert = storage.recordAlert({
    device_id: deviceId,
    type: 'REMOTE_CMD',
    message: `Đã gửi lệnh điều khiển từ xa qua MQTT: "${cmd}"`,
  });
  if (alert) broadcastWS('alert', alert);

  res.json({ ok: true, device_id: deviceId, cmd });
});

// Endpoint nhận dữ liệu trung chuyển từ Điện thoại qua Web Bluetooth (BLE-to-Cloud Gateway)
app.post('/api/ble-bridge', async (req, res) => {
  const { channel = 'telemetry', device_id = 'HCMUTE-BB-01', payload } = req.body || {};
  if (!payload || typeof payload !== 'object') {
    return res.status(400).json({ ok: false, error: 'Payload không hợp lệ' });
  }
  await handleBlackboxTopicMessage(
    `blackbox/${device_id}/${channel}`,
    JSON.stringify(payload),
    'ble_gateway'
  );
  res.json({ ok: true });
});

app.post('/api/settings/telegram', async (req, res) => {
  const { botToken, chatId, enabled, sendTest } = req.body || {};
  const updated = storage.updateTelegramSettings({
    botToken: botToken || storage.state.settings.telegramBotToken,
    chatId,
    enabled,
  });

  let testResult = null;
  if (sendTest) {
    testResult = await telegram.sendText(
      updated.telegramBotToken,
      updated.telegramChatId,
      '✅ [HỘP ĐEN XE MÁY IOT HCMUTE] Kết nối Telegram SOS Bot thành công! Hệ thống sẵn sàng báo động tai nạn & chống trộm 24/7.'
    );
  }

  res.json({
    ok: true,
    telegram: {
      enabled: updated.telegramEnabled,
      chatId: updated.telegramChatId,
      hasToken: Boolean(updated.telegramBotToken),
    },
    testResult,
  });
});

app.post('/api/history/clear', (req, res) => {
  storage.clearHistory();
  broadcastWS('cleared', {});
  res.json({ ok: true });
});

/* ============================================================================
 * 5. KHỞI ĐỘNG SERVER
 * ============================================================================ */
function startServer() {
  mqttTcpServer.listen(LOCAL_MQTT_PORT, '0.0.0.0', () => {
    localBrokerActive = true;
    console.log(`📡 [LOCAL MQTT BROKER] Đang lắng nghe tại tcp://0.0.0.0:${LOCAL_MQTT_PORT}`);
    broadcastWS('broker_info', getBrokerStatusSummary());
  });

  startCloudMqttBridge();

  httpServer.listen(HTTP_PORT, '0.0.0.0', () => {
    const ips = getLocalIPv4List();
    console.log('====================================================================');
    console.log(' 🏍️  HCMUTE MOTORCYCLE BLACKBOX - IOT CLOUD & WEB DASHBOARD READY! ');
    console.log(` 🌐 Web Dashboard Local : http://localhost:${HTTP_PORT}`);
    for (const ip of ips) {
      console.log(` 📱 Mở trên Điện thoại  : http://${ip}:${HTTP_PORT}`);
      console.log(` 🔧 Lệnh trỏ ESP32 LAN  : MQTT:${ip},${LOCAL_MQTT_PORT}`);
    }
    console.log('====================================================================');
  });
}

if (require.main === module) {
  startServer();
}

module.exports = { app, httpServer, aedes, startServer, handleBlackboxTopicMessage };
