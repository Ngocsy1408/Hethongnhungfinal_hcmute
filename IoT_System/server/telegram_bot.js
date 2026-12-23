class TelegramNotifier {
  async sendText(botToken, chatId, text) {
    if (!botToken || !chatId) return { ok: false, reason: 'missing_credentials' };
    try {
      const res = await fetch(`https://api.telegram.org/bot${botToken}/sendMessage`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          chat_id: chatId,
          text,
          disable_web_page_preview: false,
        }),
      });
      return await res.json();
    } catch (err) {
      return { ok: false, reason: err.message };
    }
  }

  async sendLocation(botToken, chatId, lat, lon) {
    if (!botToken || !chatId || !lat || !lon) return { ok: false };
    try {
      const res = await fetch(`https://api.telegram.org/bot${botToken}/sendLocation`, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({
          chat_id: chatId,
          latitude: Number(lat),
          longitude: Number(lon),
        }),
      });
      return await res.json();
    } catch (err) {
      return { ok: false, reason: err.message };
    }
  }

  async notifyCrash(settings, crashRecord) {
    if (!settings.telegramEnabled || !settings.telegramBotToken || !settings.telegramChatId) {
      return { ok: false, skipped: true };
    }

    const timeStr = new Date(crashRecord.ts * 1000).toLocaleString('vi-VN', {
      timeZone: 'Asia/Ho_Chi_Minh',
    });
    const mapLink =
      crashRecord.lat && crashRecord.lon
        ? `https://maps.google.com/?q=${crashRecord.lat.toFixed(6)},${crashRecord.lon.toFixed(6)}`
        : 'Chưa Fix GPS';

    const lines = [
      `🚨 [HỘP ĐEN XE MÁY IOT - ${crashRecord.device_id}]`,
      `Loại sự cố: ${crashRecord.crash_label} (#${crashRecord.event_id})`,
      `Thời gian: ${timeStr}`,
      `Lực va chạm đỉnh: ${crashRecord.peak_g.toFixed(2)} G`,
      `Góc xe lúc T=0s: Roll ${crashRecord.impact_roll.toFixed(1)}° | Pitch ${crashRecord.impact_pitch.toFixed(1)}°`,
      `Tốc độ lúc gặp nạn: ${crashRecord.speed_kmh.toFixed(1)} km/h`,
      `Nguồn đồng bộ: ${crashRecord.synced_from_flash ? 'Đồng bộ bù từ W25Q128 Flash' : 'Trực tuyến tức thời'}`,
      `📍 Google Maps: ${mapLink}`,
      '',
      '📊 Tóm tắt diễn biến 15 giây (T-10s → T+5s):',
    ];

    for (const row of crashRecord.window || []) {
      if ([-10, -5, -2, -1, 0, 1, 3, 5].includes(Number(row.rel_sec))) {
        const sign = row.rel_sec >= 0 ? `+${row.rel_sec}` : `${row.rel_sec}`;
        const tag = row.rel_sec === 0 ? '💥' : row.state >= 2 ? '⚠️' : '•';
        lines.push(
          `${tag} T${sign}s: ${Number(row.speed_kmh || 0).toFixed(1)}km/h | ${Number(row.max_g || 1).toFixed(2)}G | R:${Number(row.roll || 0).toFixed(0)}°`
        );
      }
    }

    const msgRes = await this.sendText(
      settings.telegramBotToken,
      settings.telegramChatId,
      lines.join('\n')
    );

    if (crashRecord.lat && crashRecord.lon) {
      await this.sendLocation(
        settings.telegramBotToken,
        settings.telegramChatId,
        crashRecord.lat,
        crashRecord.lon
      );
    }

    return msgRes;
  }

  async notifySecurityAlert(settings, alert) {
    if (!settings.telegramEnabled || !settings.telegramBotToken || !settings.telegramChatId) {
      return { ok: false, skipped: true };
    }
    const criticalTypes = ['SOS_TRIGGERED', 'GEOFENCE_BREACH', 'THEFT_MOTION'];
    if (!criticalTypes.includes(alert.type)) return { ok: false, skipped: true };

    const mapLink =
      alert.lat && alert.lon
        ? `\n📍 Vị trí: https://maps.google.com/?q=${alert.lat.toFixed(6)},${alert.lon.toFixed(6)}`
        : '';

    const text = `🚨 [${alert.device_id}] ${alert.type}\n${alert.message}${mapLink}`;
    const res = await this.sendText(settings.telegramBotToken, settings.telegramChatId, text);
    if (alert.lat && alert.lon) {
      await this.sendLocation(settings.telegramBotToken, settings.telegramChatId, alert.lat, alert.lon);
    }
    return res;
  }
}

module.exports = new TelegramNotifier();
