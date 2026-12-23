(() => {
  const DEFAULT_CENTER = [10.8507, 106.7719]; // ĐH Sư Phạm Kỹ Thuật TP.HCM (HCMUTE)

  const state = {
    selectedDeviceId: 'HCMUTE-BB-01',
    devices: {},
    crashes: [],
    alerts: [],
    telemetry: [],
    followMap: true,
    activeCrash: null,
    replayIdx: 10,
    replayTimer: null,
    isReplaying: false,
    liveAttitude: { roll: 0, pitch: 0, g: 1.0 },
    ble: {
      connected: false,
      device: null,
      rxChar: null,
      buffer: '',
    },
  };

  /* ==========================================================================
   * 1. ÂM BÁO KHẨN CẤP (WEB AUDIO API) & BANNER SOS
   * ========================================================================== */
  function playAlertTone(isCrash = true) {
    try {
      const Ctx = window.AudioContext || window.webkitAudioContext;
      if (!Ctx) return;
      const ctx = new Ctx();
      const osc = ctx.createOscillator();
      const gain = ctx.createGain();
      osc.type = isCrash ? 'sawtooth' : 'triangle';
      osc.frequency.setValueAtTime(isCrash ? 880 : 640, ctx.currentTime);
      osc.frequency.setValueAtTime(isCrash ? 1180 : 520, ctx.currentTime + 0.16);
      gain.gain.setValueAtTime(0.08, ctx.currentTime);
      gain.gain.exponentialRampToValueAtTime(0.001, ctx.currentTime + 0.42);
      osc.connect(gain);
      gain.connect(ctx.destination);
      osc.start();
      osc.stop(ctx.currentTime + 0.43);
    } catch {}
  }

  function showEmergencyBanner(title, detail) {
    const banner = document.getElementById('emergencyBanner');
    document.getElementById('emergencyTitle').textContent = title;
    document.getElementById('emergencyDetail').textContent = detail;
    banner.classList.remove('hidden');
    playAlertTone(true);
  }

  document.getElementById('dismissEmergencyBtn').addEventListener('click', () => {
    document.getElementById('emergencyBanner').classList.add('hidden');
  });

  /* ==========================================================================
   * 2. BẢN ĐỒ HÀNH TRÌNH GPS & GEOFENCING (LEAFLET)
   * ========================================================================== */
  let map = null;
  let bikeMarker = null;
  let replayMarker = null;
  let routePolyline = null;
  let geofenceCircle = null;
  const crashMarkersLayer = window.L ? L.layerGroup() : null;

  function initMap() {
    if (!window.L) return;
    map = L.map('mapContainer').setView(DEFAULT_CENTER, 16);
    L.tileLayer('https://{s}.tile.openstreetmap.org/{z}/{x}/{y}.png', {
      maxZoom: 19,
      attribution: '© OpenStreetMap • HCMUTE Blackbox',
    }).addTo(map);

    const bikeIcon = L.divIcon({
      html: '<div style="font-size:24px;filter:drop-shadow(0 2px 4px rgba(0,0,0,0.8));">🏍️</div>',
      className: 'bike-div-icon',
      iconSize: [30, 30],
      iconAnchor: [15, 15],
    });

    const replayIcon = L.divIcon({
      html: '<div style="font-size:22px;filter:drop-shadow(0 0 6px #ef4444);">🎯</div>',
      className: 'replay-div-icon',
      iconSize: [28, 28],
      iconAnchor: [14, 14],
    });

    bikeMarker = L.marker(DEFAULT_CENTER, { icon: bikeIcon }).addTo(map).bindPopup('Vị trí xe hiện tại');
    replayMarker = L.marker(DEFAULT_CENTER, { icon: replayIcon, opacity: 0 }).addTo(map);
    routePolyline = L.polyline([], { color: '#06b6d4', weight: 4, opacity: 0.85 }).addTo(map);
    crashMarkersLayer.addTo(map);
  }

  function updateMapFromTelemetry(point, dev) {
    if (!map || !point) return;
    const { lat, lon } = point.gps || {};
    if (lat && lon && Math.abs(lat) > 0.01 && Math.abs(lon) > 0.01) {
      const pos = [lat, lon];
      bikeMarker.setLatLng(pos);
      document.getElementById('gpsCoordText').textContent = `${lat.toFixed(6)}, ${lon.toFixed(6)}`;

      const coords = state.telemetry
        .filter((p) => p.device_id === state.selectedDeviceId && p.gps && p.gps.lat && p.gps.lon)
        .map((p) => [p.gps.lat, p.gps.lon]);
      routePolyline.setLatLngs(coords);

      if (state.followMap && !state.isReplaying) {
        map.panTo(pos, { animate: true });
      }
    }

    updateGeofenceOverlay(dev);
  }

  function updateGeofenceOverlay(dev) {
    if (!map || !dev) return;
    if (dev.armed && dev.parked_lat && dev.parked_lon) {
      const center = [dev.parked_lat, dev.parked_lon];
      const radius = dev.geofence_m || 50;
      if (!geofenceCircle) {
        geofenceCircle = L.circle(center, {
          radius,
          color: '#f59e0b',
          fillColor: '#f59e0b',
          fillOpacity: 0.16,
          dashArray: '6,6',
        }).addTo(map);
      } else {
        geofenceCircle.setLatLng(center);
        geofenceCircle.setRadius(radius);
      }
    } else if (geofenceCircle) {
      map.removeLayer(geofenceCircle);
      geofenceCircle = null;
    }
  }

  function renderCrashPinsOnMap() {
    if (!map || !crashMarkersLayer) return;
    crashMarkersLayer.clearLayers();
    for (const c of state.crashes) {
      if (c.lat && c.lon) {
        const pin = L.circleMarker([c.lat, c.lon], {
          radius: 8,
          color: '#fff',
          weight: 2,
          fillColor: '#ef4444',
          fillOpacity: 0.95,
        });
        pin.bindPopup(
          `<b>💥 ${c.crash_label} (#${c.event_id})</b><br/>Lực đỉnh: ${c.peak_g.toFixed(2)}G<br/>Tốc độ: ${c.speed_kmh.toFixed(1)} km/h`
        );
        pin.on('click', () => selectCrashById(c.id));
        crashMarkersLayer.addLayer(pin);
      }
    }
  }

  document.getElementById('followMapBtn').addEventListener('click', (e) => {
    state.followMap = !state.followMap;
    e.currentTarget.classList.toggle('btn-active', state.followMap);
  });

  /* ==========================================================================
   * 3. MÔ PHỎNG 3D GÓC NGHIÊNG XE MÁY & CHÂN TRỜI NHÂN TẠO (60FPS CANVAS)
   * ========================================================================== */
  const attCanvas = document.getElementById('attitudeCanvas');
  const attCtx = attCanvas.getContext('2d');

  function drawMotorcycleAttitude(rollDeg, pitchDeg, gVal, isReplayMode = false) {
    const w = attCanvas.width;
    const h = attCanvas.height;
    const cx = w / 2;
    const cy = h / 2 + 8;
    const radius = 118;

    attCtx.clearRect(0, 0, w, h);

    // 1. Khung tròn Artificial Horizon (Bầu trời & Mặt đất nghiêng theo Roll/Pitch)
    attCtx.save();
    attCtx.beginPath();
    attCtx.arc(cx, cy, radius, 0, Math.PI * 2);
    attCtx.clip();

    const rollRad = (rollDeg * Math.PI) / 180;
    const pitchOffset = Math.max(-65, Math.min(65, pitchDeg * 1.4));

    attCtx.translate(cx, cy);
    attCtx.rotate(rollRad);

    // Bầu trời
    const skyGrad = attCtx.createLinearGradient(0, -radius, 0, pitchOffset);
    skyGrad.addColorStop(0, '#0c4a6e');
    skyGrad.addColorStop(1, '#0284c7');
    attCtx.fillStyle = skyGrad;
    attCtx.fillRect(-radius * 1.5, -radius * 1.5, radius * 3, radius * 1.5 + pitchOffset);

    // Mặt đường
    const groundGrad = attCtx.createLinearGradient(0, pitchOffset, 0, radius);
    groundGrad.addColorStop(0, '#334155');
    groundGrad.addColorStop(1, '#0f172a');
    attCtx.fillStyle = groundGrad;
    attCtx.fillRect(-radius * 1.5, pitchOffset, radius * 3, radius * 2);

    // Đường chân trời & vạch chia Pitch
    attCtx.strokeStyle = 'rgba(255,255,255,0.65)';
    attCtx.lineWidth = 2;
    attCtx.beginPath();
    attCtx.moveTo(-radius * 1.4, pitchOffset);
    attCtx.lineTo(radius * 1.4, pitchOffset);
    attCtx.stroke();

    attCtx.strokeStyle = 'rgba(255,255,255,0.3)';
    attCtx.lineWidth = 1;
    for (const p of [-30, -15, 15, 30]) {
      const py = pitchOffset - p * 1.4;
      attCtx.beginPath();
      attCtx.moveTo(-28, py);
      attCtx.lineTo(28, py);
      attCtx.stroke();
    }

    // Vẽ mô hình Xe Máy 3D nhìn từ phía sau nghiêng theo góc Roll
    const isDanger = Math.abs(rollDeg) >= 55 || Math.abs(pitchDeg) >= 55 || gVal >= 3.5;
    const bodyColor = isDanger ? '#ef4444' : '#22d3ee';

    // Bánh xe sau (3D Tire)
    attCtx.fillStyle = '#090d16';
    attCtx.strokeStyle = '#94a3b8';
    attCtx.lineWidth = 2;
    attCtx.beginPath();
    attCtx.roundRect(-13, 18, 26, 56, 12);
    attCtx.fill();
    attCtx.stroke();

    // Ống xả đôi & Gắp sau
    attCtx.fillStyle = '#475569';
    attCtx.beginPath();
    attCtx.arc(20, 40, 6, 0, Math.PI * 2);
    attCtx.fill();

    // Thân xe & Đuôi thể thao
    attCtx.fillStyle = '#1e293b';
    attCtx.strokeStyle = bodyColor;
    attCtx.lineWidth = 2.5;
    attCtx.beginPath();
    attCtx.moveTo(-24, 18);
    attCtx.lineTo(-18, -22);
    attCtx.lineTo(18, -22);
    attCtx.lineTo(24, 18);
    attCtx.closePath();
    attCtx.fill();
    attCtx.stroke();

    // Đèn hậu LED đỏ
    attCtx.fillStyle = isDanger ? '#ff2222' : '#ef4444';
    attCtx.shadowColor = '#ef4444';
    attCtx.shadowBlur = isDanger ? 16 : 8;
    attCtx.fillRect(-11, -14, 22, 7);
    attCtx.shadowBlur = 0;

    // Ghi-đông tay lái & Gương chiếu hậu
    attCtx.strokeStyle = '#e2e8f0';
    attCtx.lineWidth = 3.5;
    attCtx.beginPath();
    attCtx.moveTo(-46, -28);
    attCtx.lineTo(46, -28);
    attCtx.stroke();

    // Nón bảo hiểm người lái (3D Helmet Silhouette)
    attCtx.fillStyle = bodyColor;
    attCtx.beginPath();
    attCtx.arc(0, -48, 16, 0, Math.PI * 2);
    attCtx.fill();
    attCtx.fillStyle = '#0f172a';
    attCtx.fillRect(-10, -52, 20, 7);

    attCtx.restore();

    // 2. Vành chia độ góc nghiêng & Ngưỡng ngã xe 55°
    attCtx.strokeStyle = '#334155';
    attCtx.lineWidth = 3;
    attCtx.beginPath();
    attCtx.arc(cx, cy, radius, 0, Math.PI * 2);
    attCtx.stroke();

    for (let deg = -90; deg <= 90; deg += 15) {
      const a = ((deg - 90) * Math.PI) / 180;
      const r1 = radius + 2;
      const r2 = deg % 30 === 0 ? radius + 11 : radius + 6;
      attCtx.strokeStyle = Math.abs(deg) >= 55 ? '#ef4444' : '#64748b';
      attCtx.lineWidth = deg % 30 === 0 ? 2 : 1;
      attCtx.beginPath();
      attCtx.moveTo(cx + Math.cos(a) * r1, cy + Math.sin(a) * r1);
      attCtx.lineTo(cx + Math.cos(a) * r2, cy + Math.sin(a) * r2);
      attCtx.stroke();
    }

    // Nhãn cảnh báo ngưỡng đổ xe ±55°
    attCtx.fillStyle = isReplayMode ? '#fbbf24' : '#94a3b8';
    attCtx.font = 'bold 11px Segoe UI, sans-serif';
    attCtx.textAlign = 'center';
    attCtx.fillText(
      isReplayMode ? 'CHẾ ĐỘ REPLAY HỘP ĐEN 15S' : 'NGƯỠNG ĐỔ XE FSM: ±55°',
      cx,
      18
    );

    document.getElementById('attRollText').textContent = `${rollDeg.toFixed(1)}°`;
    document.getElementById('attPitchText').textContent = `${pitchDeg.toFixed(1)}°`;
    document.getElementById('attGText').textContent = `${gVal.toFixed(2)} G`;
    document.getElementById('attitudeModeTag').textContent = isReplayMode ? 'REPLAY 15S' : 'LIVE STREAM';
  }

  /* ==========================================================================
   * 4. ĐỒ THỊ THỜI GIAN THỰC & ĐỒ THỊ PHỤC DỰNG TAI NẠN 15 GIÂY (CHART.JS)
   * ========================================================================== */
  let liveChart = null;
  let crashChart = null;

  function initCharts() {
    if (!window.Chart) return;

    const liveCtx = document.getElementById('liveTelemetryChart').getContext('2d');
    liveChart = new Chart(liveCtx, {
      type: 'line',
      data: {
        labels: [],
        datasets: [
          {
            label: 'Roll (°)',
            data: [],
            borderColor: '#06b6d4',
            borderWidth: 2,
            tension: 0.25,
            pointRadius: 0,
            yAxisID: 'yAngle',
          },
          {
            label: 'Pitch (°)',
            data: [],
            borderColor: '#a855f7',
            borderWidth: 2,
            tension: 0.25,
            pointRadius: 0,
            yAxisID: 'yAngle',
          },
          {
            label: 'Lực G (G)',
            data: [],
            borderColor: '#f59e0b',
            borderWidth: 2,
            tension: 0.2,
            pointRadius: 0,
            yAxisID: 'yG',
          },
        ],
      },
      options: {
        responsive: true,
        maintainAspectRatio: false,
        animation: false,
        interaction: { mode: 'index', intersect: false },
        plugins: {
          legend: { labels: { color: '#cbd5e1', boxWidth: 12 } },
        },
        scales: {
          x: { ticks: { color: '#64748b', maxTicksLimit: 8 }, grid: { color: 'rgba(51,65,85,0.25)' } },
          yAngle: {
            type: 'linear',
            position: 'left',
            suggestedMin: -65,
            suggestedMax: 65,
            ticks: { color: '#06b6d4' },
            grid: { color: 'rgba(51,65,85,0.25)' },
          },
          yG: {
            type: 'linear',
            position: 'right',
            suggestedMin: 0,
            suggestedMax: 5,
            ticks: { color: '#f59e0b' },
            grid: { drawOnChartArea: false },
          },
        },
      },
    });

    const crashCtx = document.getElementById('crashReplayChart').getContext('2d');
    crashChart = new Chart(crashCtx, {
      type: 'line',
      data: {
        labels: [],
        datasets: [
          {
            label: 'Lực va chạm Đỉnh (G)',
            data: [],
            borderColor: '#ef4444',
            backgroundColor: 'rgba(239,68,68,0.18)',
            fill: true,
            borderWidth: 2.5,
            tension: 0.25,
            pointRadius: 4,
            yAxisID: 'yG',
          },
          {
            label: 'Vận tốc (km/h)',
            data: [],
            borderColor: '#38bdf8',
            borderWidth: 2,
            tension: 0.25,
            pointRadius: 3,
            yAxisID: 'ySpeed',
          },
          {
            label: '|Góc nghiêng Roll| (°)',
            data: [],
            borderColor: '#fbbf24',
            borderDash: [5, 4],
            borderWidth: 2,
            tension: 0.25,
            pointRadius: 3,
            yAxisID: 'ySpeed',
          },
        ],
      },
      options: {
        responsive: true,
        maintainAspectRatio: false,
        interaction: { mode: 'index', intersect: false },
        plugins: {
          legend: { labels: { color: '#cbd5e1', boxWidth: 12 } },
        },
        scales: {
          x: { ticks: { color: '#cbd5e1' }, grid: { color: 'rgba(51,65,85,0.3)' } },
          yG: {
            type: 'linear',
            position: 'left',
            suggestedMin: 0,
            suggestedMax: 6,
            title: { display: true, text: 'G-Force (G)', color: '#ef4444' },
            ticks: { color: '#ef4444' },
          },
          ySpeed: {
            type: 'linear',
            position: 'right',
            suggestedMin: 0,
            suggestedMax: 80,
            title: { display: true, text: 'km/h & Độ (°)', color: '#38bdf8' },
            ticks: { color: '#38bdf8' },
            grid: { drawOnChartArea: false },
          },
        },
      },
    });
  }

  function pushToLiveChart(pt) {
    if (!liveChart || !pt) return;
    const label = new Date(pt.ts * 1000).toLocaleTimeString('vi-VN', { hour12: false });
    liveChart.data.labels.push(label);
    liveChart.data.datasets[0].data.push(pt.roll);
    liveChart.data.datasets[1].data.push(pt.pitch);
    liveChart.data.datasets[2].data.push(pt.g_total);

    if (liveChart.data.labels.length > 50) {
      liveChart.data.labels.shift();
      liveChart.data.datasets.forEach((ds) => ds.data.shift());
    }
    liveChart.update('none');
  }

  /* ==========================================================================
   * 5. TRÌNH PHỤC DỰNG HIỆN TRƯỜNG TAI NẠN 15 GIÂY (CRASH REPLAY STUDIO)
   * ========================================================================== */
  function refreshCrashDropdown(autoSelectNewest = false) {
    const sel = document.getElementById('crashSelect');
    const emptyEl = document.getElementById('crashEmptyState');
    const workEl = document.getElementById('crashWorkspace');

    if (!state.crashes.length) {
      sel.innerHTML = '<option value="">-- Chưa có hồ sơ tai nạn nào --</option>';
      emptyEl.classList.remove('hidden');
      workEl.classList.add('hidden');
      state.activeCrash = null;
      return;
    }

    emptyEl.classList.add('hidden');
    workEl.classList.remove('hidden');

    const prevId = state.activeCrash ? state.activeCrash.id : '';
    sel.innerHTML = state.crashes
      .map((c) => {
        const dt = new Date(c.ts * 1000).toLocaleString('vi-VN');
        const syncBadge = c.synced_from_flash ? ' [Sync W25Q128]' : '';
        return `<option value="${c.id}">#${c.event_id} • ${c.crash_label} (${c.peak_g.toFixed(2)}G) • ${dt}${syncBadge}</option>`;
      })
      .join('');

    const targetId = autoSelectNewest || !prevId ? state.crashes[0].id : prevId;
    selectCrashById(targetId);
  }

  function selectCrashById(crashId) {
    const found = state.crashes.find((c) => c.id === crashId) || state.crashes[0];
    if (!found) return;
    stopReplayTimer();
    state.activeCrash = found;
    document.getElementById('crashSelect').value = found.id;

    const syncNote = found.synced_from_flash
      ? '💾 Đồng bộ bù từ Flash W25Q128'
      : '☁️ Truyền trực tuyến tức thời';
    document.getElementById('crashMetaSummary').innerHTML =
      `<strong>${found.crash_label}</strong> • Đỉnh <strong>${found.peak_g.toFixed(2)}G</strong> • ` +
      `Tốc độ đâm: <strong>${found.speed_kmh.toFixed(1)} km/h</strong> • ${syncNote}`;

    const win = found.window || [];
    if (crashChart && win.length) {
      crashChart.data.labels = win.map((r) => (r.rel_sec >= 0 ? `T+${r.rel_sec}s` : `T${r.rel_sec}s`));
      crashChart.data.datasets[0].data = win.map((r) => Number(r.max_g || 1));
      crashChart.data.datasets[1].data = win.map((r) => Number(r.speed_kmh || 0));
      crashChart.data.datasets[2].data = win.map((r) => Math.abs(Number(r.roll || 0)));
      crashChart.update();
    }

    const tbody = document.getElementById('crashTableBody');
    tbody.innerHTML = win
      .map((r, idx) => {
        const rel = r.rel_sec >= 0 ? `T+${r.rel_sec}s` : `T${r.rel_sec}s`;
        const stText =
          r.rel_sec === 0
            ? '💥 KHOẢNH KHẮC ĐÂM'
            : r.state === 3
            ? '💥 Va chạm'
            : r.state === 2
            ? '⚠️ Ngã bất động'
            : r.state === 1
            ? '🛑 Phanh gấp'
            : 'Bình thường';
        return `<tr data-idx="${idx}" class="${r.rel_sec === 0 ? 'row-impact' : ''}">
          <td>${rel}</td>
          <td>${stText}</td>
          <td>${Number(r.max_g || 1).toFixed(2)} G</td>
          <td>${Number(r.roll || 0).toFixed(1)}° / ${Number(r.pitch || 0).toFixed(1)}°</td>
          <td>${Number(r.speed_kmh || 0).toFixed(1)} km/h</td>
          <td>${Number(r.lat || 0).toFixed(5)}, ${Number(r.lon || 0).toFixed(5)}</td>
        </tr>`;
      })
      .join('');

    tbody.querySelectorAll('tr').forEach((tr) => {
      tr.addEventListener('click', () => {
        stopReplayTimer();
        applyReplayStep(Number(tr.dataset.idx), true);
      });
    });

    const impactIdx = Math.max(
      0,
      win.findIndex((r) => Number(r.rel_sec) === 0)
    );
    document.getElementById('replaySlider').max = Math.max(0, win.length - 1);
    applyReplayStep(impactIdx, false);
  }

  function applyReplayStep(idx, focusAttitude = true) {
    if (!state.activeCrash || !state.activeCrash.window.length) return;
    const win = state.activeCrash.window;
    const clamped = Math.max(0, Math.min(win.length - 1, idx));
    state.replayIdx = clamped;
    document.getElementById('replaySlider').value = clamped;

    const row = win[clamped];
    const sign = row.rel_sec >= 0 ? `+${row.rel_sec}` : `${row.rel_sec}`;
    const desc =
      row.rel_sec === 0
        ? '💥 KHOẢNH KHẮC VA CHẠM'
        : row.rel_sec < 0
        ? 'Trước tai nạn'
        : 'Diễn biến sau tai nạn';

    document.getElementById('replayTimeTag').textContent =
      `T = ${sign}s (${desc}) • ${Number(row.speed_kmh || 0).toFixed(1)} km/h • ${Number(row.max_g || 1).toFixed(2)}G • Roll ${Number(row.roll || 0).toFixed(1)}°`;

    document.querySelectorAll('#crashTableBody tr').forEach((tr) => {
      const active = Number(tr.dataset.idx) === clamped;
      tr.classList.toggle('row-active', active);
      if (active && state.isReplaying) {
        tr.scrollIntoView({ block: 'nearest', behavior: 'smooth' });
      }
    });

    if (focusAttitude) {
      drawMotorcycleAttitude(Number(row.roll || 0), Number(row.pitch || 0), Number(row.max_g || 1), true);
    }

    if (map && replayMarker && row.lat && row.lon) {
      replayMarker.setLatLng([row.lat, row.lon]);
      replayMarker.setOpacity(focusAttitude ? 1 : 0);
      if (focusAttitude) {
        map.panTo([row.lat, row.lon], { animate: true });
      }
    }
  }

  function stopReplayTimer() {
    if (state.replayTimer) {
      clearInterval(state.replayTimer);
      state.replayTimer = null;
    }
    state.isReplaying = false;
    document.getElementById('replayPlayBtn').textContent = '▶ Phát Lại 15s';
    if (replayMarker) replayMarker.setOpacity(0);
    drawMotorcycleAttitude(state.liveAttitude.roll, state.liveAttitude.pitch, state.liveAttitude.g, false);
  }

  document.getElementById('crashSelect').addEventListener('change', (e) => {
    selectCrashById(e.target.value);
  });

  document.getElementById('replaySlider').addEventListener('input', (e) => {
    stopReplayTimer();
    applyReplayStep(Number(e.target.value), true);
  });

  document.getElementById('replayPlayBtn').addEventListener('click', () => {
    if (!state.activeCrash || !state.activeCrash.window.length) return;
    if (state.isReplaying) {
      stopReplayTimer();
      return;
    }
    state.isReplaying = true;
    document.getElementById('replayPlayBtn').textContent = '⏸ Tạm Dừng';
    let step = 0;
    applyReplayStep(0, true);

    state.replayTimer = setInterval(() => {
      step++;
      if (step >= state.activeCrash.window.length) {
        stopReplayTimer();
        return;
      }
      applyReplayStep(step, true);
    }, 650);
  });

  document.getElementById('exportCrashCsvBtn').addEventListener('click', () => {
    if (!state.activeCrash) return;
    const c = state.activeCrash;
    const header = 'event_id,rel_sec,unix_time,crash_state,max_g,roll_deg,pitch_deg,speed_kmh,latitude,longitude\n';
    const rows = (c.window || [])
      .map((r) =>
        [c.event_id, r.rel_sec, r.ts, r.state, r.max_g, r.roll, r.pitch, r.speed_kmh, r.lat, r.lon].join(',')
      )
      .join('\n');
    const blob = new Blob([header + rows], { type: 'text/csv;charset=utf-8;' });
    const url = URL.createObjectURL(blob);
    const a = document.createElement('a');
    a.href = url;
    a.download = `hop_den_${c.device_id}_event_${c.event_id}.csv`;
    a.click();
    URL.revokeObjectURL(url);
  });

  /* ==========================================================================
   * 6. CẬP NHẬT UI KPI, BADGES & NHẬT KÝ SỰ KIỆN
   * ========================================================================== */
  function crashStateMeta(st) {
    switch (Number(st)) {
      case 1:
        return { text: '🛑 PHANH GẤP!', cls: 'state-brake' };
      case 2:
        return { text: '⚠️ NGÃ XE BẤT ĐỘNG!', cls: 'state-crash' };
      case 3:
        return { text: '💥 VA CHẠM MẠNH!', cls: 'state-crash' };
      default:
        return { text: 'BÌNH THƯỜNG', cls: 'state-normal' };
    }
  }

  function renderDeviceUI() {
    const ids = Object.keys(state.devices);
    const sel = document.getElementById('deviceSelect');
    if (ids.length > 0) {
      if (!ids.includes(state.selectedDeviceId)) {
        state.selectedDeviceId = ids[0];
      }
      sel.innerHTML = ids
        .map((id) => `<option value="${id}" ${id === state.selectedDeviceId ? 'selected' : ''}>${id}</option>`)
        .join('');
    }

    const dev = state.devices[state.selectedDeviceId];
    if (!dev) return;

    const onlineBadge = document.getElementById('deviceOnlineBadge');
    const isFresh = dev.online && Date.now() - (dev.last_seen_ms || 0) < 30000;
    onlineBadge.textContent = isFresh ? `🟢 ${dev.device_id}: ONLINE` : `🔴 ${dev.device_id}: OFFLINE`;
    onlineBadge.className = `badge ${isFresh ? 'badge-online' : 'badge-offline'}`;

    const secBadge = document.getElementById('securityBadge');
    secBadge.textContent = dev.armed ? `🔒 ĐANG KHÓA XE (${dev.geofence_m || 50}m)` : '🔓 MỞ KHÓA';
    secBadge.className = `badge ${dev.armed ? 'badge-locked' : 'badge-unlocked'}`;

    const pendTotal = (dev.pending_crashes || 0) + (dev.pending_telem || 0);
    document.getElementById('flashQueueBadge').textContent = `💾 W25Q128: ${pendTotal} chờ Sync`;

    if (dev.sos_phone && !document.getElementById('phoneInput').value) {
      document.getElementById('phoneInput').value = dev.sos_phone;
    }

    const pt = dev.latest_telemetry;
    if (pt) {
      const stMeta = crashStateMeta(pt.crash_state);
      const stEl = document.getElementById('kpiState');
      stEl.textContent = stMeta.text;
      stEl.className = `kpi-value ${stMeta.cls}`;

      document.getElementById('kpiLastSeen').textContent =
        `Gói #${pt.seq} • ${new Date(pt.ts * 1000).toLocaleTimeString('vi-VN')} (${pt.source})`;
      document.getElementById('kpiSpeed').textContent = pt.gps.speed_kmh.toFixed(1);
      document.getElementById('kpiSat').textContent = pt.gps.sat;
      document.getElementById('kpiG').textContent = pt.g_total.toFixed(2);
      document.getElementById('kpiPeakG').textContent = pt.peak_g.toFixed(2);
      document.getElementById('kpiRoll').textContent = `${pt.roll.toFixed(1)}°`;
      document.getElementById('kpiPitch').textContent = `${pt.pitch.toFixed(1)}°`;

      state.liveAttitude = { roll: pt.roll, pitch: pt.pitch, g: pt.g_total };
      if (!state.isReplaying) {
        drawMotorcycleAttitude(pt.roll, pt.pitch, pt.g_total, false);
      }
      updateMapFromTelemetry(pt, dev);
    } else {
      updateGeofenceOverlay(dev);
    }

    const a = dev.analytics || {};
    document.getElementById('kpiMaxSpeed').textContent = Number(a.max_speed_kmh || 0).toFixed(1);
    document.getElementById('kpiDistance').textContent = Number(a.total_distance_km || 0).toFixed(2);
    document.getElementById('kpiMaxLean').textContent = `${Number(a.max_lean_deg || 0).toFixed(1)}°`;
    document.getElementById('statBrake').textContent = a.hard_brake_count || 0;
    document.getElementById('statCorner').textContent = a.sharp_corner_count || 0;
    document.getElementById('statCrash').textContent = a.crash_count || 0;

    const score = a.driving_score ?? 100;
    const scoreEl = document.getElementById('kpiScore');
    scoreEl.textContent = score;
    scoreEl.className = `kpi-value ${score >= 80 ? 'score-high' : score >= 55 ? 'score-mid' : 'score-low'}`;
  }

  function renderBrokerInfo(info) {
    if (!info) return;
    const badge = document.getElementById('mqttBadge');
    const parts = [];
    if (info.localBrokerActive) parts.push(`LAN :${info.localPort}`);
    if (info.cloudBrokerConnected) parts.push('EMQX Cloud');
    badge.textContent = parts.length ? `MQTT: ${parts.join(' + ')}` : 'MQTT: Chờ kết nối';
    badge.className = `badge ${parts.length ? 'badge-online' : 'badge-offline'}`;

    const ipHint = (info.lanIps && info.lanIps[0]) || '192.168.1.x';
    document.getElementById('brokerGuideText').textContent =
      `• Chế độ 1 (4G Hotspot bất kỳ): Mặc định ESP32 tự nối ${info.cloudMqttUrl}\n` +
      `• Chế độ 2 (Mạng LAN nội bộ không cần Internet): Gõ lệnh  MQTT:${ipHint},${info.localPort}`;
  }

  function renderAlerts() {
    const feed = document.getElementById('alertFeed');
    if (!state.alerts.length) {
      feed.innerHTML = '<div class="empty-state-sm">Chưa có sự kiện nào.</div>';
      return;
    }
    feed.innerHTML = state.alerts
      .slice(0, 40)
      .map((a) => {
        const isCrit = ['SOS_TRIGGERED', 'CRASH_REPORT', 'GEOFENCE_BREACH', 'THEFT_MOTION'].includes(a.type);
        const isWarn = ['ARMED', 'FLASH_SYNC'].includes(a.type);
        const cls = isCrit ? 'alert-critical' : isWarn ? 'alert-warn' : '';
        const t = new Date(a.ts * 1000).toLocaleTimeString('vi-VN');
        return `<div class="alert-item ${cls}">
          <div class="alert-meta"><strong>${a.type}</strong><span>${t}</span></div>
          <div>${a.message}</div>
        </div>`;
      })
      .join('');
  }

  document.getElementById('deviceSelect').addEventListener('change', (e) => {
    state.selectedDeviceId = e.target.value;
    renderDeviceUI();
  });

  /* ==========================================================================
   * 7. GỬI LỆNH ĐIỀU KHIỂN TỪ XA (MQTT + BLE FALLBACK) & CẤU HÌNH TELEGRAM
   * ========================================================================== */
  async function sendDeviceCommand(cmd) {
    if (!cmd) return;

    // Nếu đang nối trực tiếp qua Web Bluetooth thì bắn song song qua BLE luôn
    if (state.ble.connected && state.ble.rxChar) {
      try {
        const enc = new TextEncoder().encode(cmd + '\n');
        await state.ble.rxChar.writeValue(enc);
      } catch {}
    }

    await fetch('/api/cmd', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({
        device_id: state.selectedDeviceId,
        cmd,
      }),
    });
  }

  document.querySelectorAll('[data-cmd]').forEach((btn) => {
    btn.addEventListener('click', () => sendDeviceCommand(btn.dataset.cmd));
  });

  document.getElementById('savePhoneBtn').addEventListener('click', () => {
    const val = document.getElementById('phoneInput').value.trim();
    if (val) sendDeviceCommand(`SDT:${val}`);
  });

  document.getElementById('saveGeofenceBtn').addEventListener('click', () => {
    const val = document.getElementById('geofenceInput').value.trim();
    if (val) sendDeviceCommand(`GEOFENCE:${val}`);
  });

  document.getElementById('sendRawCmdBtn').addEventListener('click', () => {
    const input = document.getElementById('rawCmdInput');
    if (input.value.trim()) {
      sendDeviceCommand(input.value.trim());
      input.value = '';
    }
  });

  async function saveTelegramConfig(sendTest = false) {
    const botToken = document.getElementById('tgTokenInput').value.trim();
    const chatId = document.getElementById('tgChatIdInput').value.trim();
    const enabled = document.getElementById('tgEnableCheck').checked;
    const fb = document.getElementById('tgFeedback');
    fb.textContent = 'Đang lưu cấu hình...';

    const res = await fetch('/api/settings/telegram', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify({ botToken, chatId, enabled, sendTest }),
    }).then((r) => r.json());

    updateTelegramBadge(res.telegram);
    if (sendTest) {
      fb.textContent =
        res.testResult && res.testResult.ok
          ? '✅ Đã gửi tin nhắn Test tới Telegram thành công!'
          : `⚠️ Không gửi được tin Test (${(res.testResult && (res.testResult.description || res.testResult.reason)) || 'Kiểm tra Token & Chat ID'})`;
    } else {
      fb.textContent = '✅ Đã lưu cấu hình Telegram SOS Bot!';
    }
  }

  function updateTelegramBadge(tg) {
    if (!tg) return;
    const badge = document.getElementById('tgStatusBadge');
    const active = tg.enabled && tg.hasToken && tg.chatId;
    badge.textContent = active ? `🟢 Đã bật (Chat: ${tg.chatId})` : 'Chưa kích hoạt';
    badge.className = `badge ${active ? 'badge-online' : 'badge-neutral'}`;
    if (tg.chatId && !document.getElementById('tgChatIdInput').value) {
      document.getElementById('tgChatIdInput').value = tg.chatId;
    }
    document.getElementById('tgEnableCheck').checked = Boolean(tg.enabled);
  }

  document.getElementById('saveTgBtn').addEventListener('click', () => saveTelegramConfig(false));
  document.getElementById('testTgBtn').addEventListener('click', () => saveTelegramConfig(true));

  document.getElementById('clearServerHistoryBtn').addEventListener('click', async () => {
    await fetch('/api/history/clear', { method: 'POST' });
  });

  /* ==========================================================================
   * 8. CẦU NỐI WEB BLUETOOTH (BLE-TO-CLOUD GATEWAY KHÔNG CẦN SIM 4G TRÊN MẠCH)
   * ========================================================================== */
  const NUS_SERVICE = '6e400001-b5a3-f393-e0a9-e50e24dcca9e';
  const NUS_RX_CHAR = '6e400002-b5a3-f393-e0a9-e50e24dcca9e';
  const NUS_TX_CHAR = '6e400003-b5a3-f393-e0a9-e50e24dcca9e';

  document.getElementById('bleGatewayBtn').addEventListener('click', async () => {
    if (!navigator.bluetooth) {
      alert('Trình duyệt hiện tại không hỗ trợ Web Bluetooth. Hãy mở trang này bằng Chrome hoặc Edge trên Điện thoại/Laptop!');
      return;
    }

    try {
      const device = await navigator.bluetooth.requestDevice({
        filters: [{ name: 'HOP_DEN_XE_MAY' }, { services: [NUS_SERVICE] }],
        optionalServices: [NUS_SERVICE],
      });

      const server = await device.gatt.connect();
      const service = await server.getPrimaryService(NUS_SERVICE);
      const rxChar = await service.getCharacteristic(NUS_RX_CHAR);
      const txChar = await service.getCharacteristic(NUS_TX_CHAR);

      state.ble.device = device;
      state.ble.rxChar = rxChar;
      state.ble.connected = true;

      const btn = document.getElementById('bleGatewayBtn');
      btn.textContent = '🟢 BLE Gateway: Đang nối';
      btn.classList.add('btn-active');

      await txChar.startNotifications();
      txChar.addEventListener('characteristicvaluechanged', (ev) => {
        const chunk = new TextDecoder().decode(ev.target.value);
        state.ble.buffer += chunk;
        let nlIdx;
        while ((nlIdx = state.ble.buffer.indexOf('\n')) !== -1) {
          const line = state.ble.buffer.slice(0, nlIdx).trim();
          state.ble.buffer = state.ble.buffer.slice(nlIdx + 1);
          if (line.startsWith('@TELEM:')) {
            try {
              const jsonPayload = JSON.parse(line.slice(7));
              fetch('/api/ble-bridge', {
                method: 'POST',
                headers: { 'Content-Type': 'application/json' },
                body: JSON.stringify({
                  device_id: jsonPayload.device_id || state.selectedDeviceId,
                  channel: 'telemetry',
                  payload: jsonPayload,
                }),
              });
            } catch {}
          }
        }
      });

      // Bật chế độ phát JSON Telemetry qua BLE trên ESP32-S3
      await rxChar.writeValue(new TextEncoder().encode('BLE_STREAM:ON\n'));

      device.addEventListener('gattserverdisconnected', () => {
        state.ble.connected = false;
        btn.textContent = '📲 BLE Gateway';
        btn.classList.remove('btn-active');
      });
    } catch (err) {
      console.warn('[BLE GATEWAY]', err.message);
    }
  });

  /* ==========================================================================
   * 9. KẾT NỐI WEBSOCKET REALTIME & HYDRATE DỮ LIỆU BAN ĐẦU
   * ========================================================================== */
  async function loadInitialState() {
    try {
      const res = await fetch('/api/state').then((r) => r.json());
      if (!res.ok) return;
      state.devices = res.devices || {};
      state.crashes = res.crashes || [];
      state.alerts = res.alerts || [];
      state.telemetry = res.telemetry || [];

      renderBrokerInfo(res.brokerInfo);
      updateTelegramBadge(res.telegram);
      renderDeviceUI();
      renderAlerts();
      renderCrashPinsOnMap();
      refreshCrashDropdown(false);

      const recent = state.telemetry.filter((p) => p.device_id === state.selectedDeviceId).slice(-40);
      recent.forEach((pt) => pushToLiveChart(pt));
    } catch (err) {
      console.error('Lỗi tải trạng thái ban đầu:', err);
    }
  }

  function connectWebSocket() {
    const proto = location.protocol === 'https:' ? 'wss' : 'ws';
    const ws = new WebSocket(`${proto}://${location.host}/ws`);
    const wsBadge = document.getElementById('wsBadge');

    ws.onopen = () => {
      wsBadge.textContent = 'WS: Trực tuyến';
      wsBadge.className = 'badge badge-online';
    };

    ws.onclose = () => {
      wsBadge.textContent = 'WS: Đang nối lại...';
      wsBadge.className = 'badge badge-offline';
      setTimeout(connectWebSocket, 2500);
    };

    ws.onmessage = (ev) => {
      let msg;
      try {
        msg = JSON.parse(ev.data);
      } catch {
        return;
      }

      if (msg.event === 'init') {
        state.devices = msg.data.devices || state.devices;
        renderBrokerInfo(msg.data.brokerInfo);
        renderDeviceUI();
      } else if (msg.event === 'broker_info') {
        renderBrokerInfo(msg.data);
      } else if (msg.event === 'device_status') {
        state.devices[msg.data.device_id] = msg.data;
        renderDeviceUI();
      } else if (msg.event === 'telemetry') {
        const { point, device } = msg.data;
        state.devices[device.device_id] = device;
        state.telemetry.push(point);
        if (state.telemetry.length > 600) state.telemetry.shift();
        if (point.device_id === state.selectedDeviceId) {
          pushToLiveChart(point);
        }
        renderDeviceUI();
      } else if (msg.event === 'sync_telemetry') {
        const { points, device } = msg.data;
        state.devices[device.device_id] = device;
        state.telemetry.push(...points);
        renderDeviceUI();
      } else if (msg.event === 'crash') {
        const { crash, device } = msg.data;
        state.devices[device.device_id] = device;
        const idx = state.crashes.findIndex((c) => c.id === crash.id);
        if (idx >= 0) state.crashes[idx] = crash;
        else state.crashes.unshift(crash);

        renderDeviceUI();
        renderCrashPinsOnMap();
        refreshCrashDropdown(true);
        showEmergencyBanner(
          `🚨 ${crash.crash_label} (#${crash.event_id}) — LỰC ĐỈNH ${crash.peak_g.toFixed(2)}G!`,
          `Đã nhận trọn bộ 15 giây hộp đen (T-10s → T+5s) tại tốc độ ${crash.speed_kmh.toFixed(1)} km/h!`
        );
      } else if (msg.event === 'alert') {
        state.alerts.unshift(msg.data);
        renderAlerts();
        if (msg.data.type === 'SOS_TRIGGERED') {
          showEmergencyBanner('🚨 PHÁT HIỆN TAI NẠN @ T=0s!', msg.data.message);
        } else if (['GEOFENCE_BREACH', 'THEFT_MOTION'].includes(msg.data.type)) {
          showEmergencyBanner('🚨 BÁO ĐỘNG CHỐNG TRỘM / GEOFENCE!', msg.data.message);
        }
      } else if (msg.event === 'cleared') {
        state.telemetry = [];
        state.crashes = [];
        state.alerts = [];
        if (liveChart) {
          liveChart.data.labels = [];
          liveChart.data.datasets.forEach((d) => (d.data = []));
          liveChart.update();
        }
        if (routePolyline) routePolyline.setLatLngs([]);
        renderCrashPinsOnMap();
        refreshCrashDropdown(false);
        renderAlerts();
        loadInitialState();
      }
    };
  }

  // Khởi tạo toàn bộ giao diện
  initMap();
  initCharts();
  drawMotorcycleAttitude(0, 0, 1.0, false);
  loadInitialState();
  connectWebSocket();
})();
