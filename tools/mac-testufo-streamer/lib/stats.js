'use strict';

function kb(bytes) {
  return `${(bytes / 1024).toFixed(1)} KB`;
}

class Stats {
  constructor({ startedAt = Date.now() } = {}) {
    this.startedAt = startedAt;
    this.lastCapturedAt = 0;

    this.totalCaptured = 0;
    this.totalCapturedBytes = 0;
    this.totalSent = 0;
    this.totalBytes = 0;
    this.totalDropped = 0;
    this.totalErrors = 0;
    this.droppedByReason = Object.create(null);

    this._resetWindow(startedAt);
  }

  _resetWindow(now) {
    this.window = {
      start: now,
      captured: 0,
      capturedBytes: 0,
      sent: 0,
      bytes: 0,
      dropped: 0,
      errors: 0,
      minFrame: Number.POSITIVE_INFINITY,
      maxFrame: 0,
      sumFrame: 0
    };
  }

  recordCaptured(bytes = 0) {
    const now = Date.now();
    this.lastCapturedAt = now;
    this.totalCaptured += 1;
    this.totalCapturedBytes += bytes;
    this.window.captured += 1;
    this.window.capturedBytes += bytes;
  }

  recordSent(bytes) {
    this.totalSent += 1;
    this.totalBytes += bytes;
    this.window.sent += 1;
    this.window.bytes += bytes;
    this.window.sumFrame += bytes;
    this.window.minFrame = Math.min(this.window.minFrame, bytes);
    this.window.maxFrame = Math.max(this.window.maxFrame, bytes);
  }

  recordDropped(reason = 'unknown', bytes = 0) {
    this.totalDropped += 1;
    this.window.dropped += 1;
    this.droppedByReason[reason] = (this.droppedByReason[reason] || 0) + 1;
    // bytes is accepted for call sites that know the size; it is not added to
    // totalBytes because those bytes were never sent.
    void bytes;
  }

  recordError() {
    this.totalErrors += 1;
    this.window.errors += 1;
  }

  snapshot(now = Date.now()) {
    const seconds = Math.max(0.001, (now - this.window.start) / 1000);
    const sent = this.window.sent;
    const result = {
      seconds,
      captureFps: this.window.captured / seconds,
      sentFps: sent / seconds,
      sentBytesPerSec: this.window.bytes / seconds,
      avgFrame: sent ? this.window.sumFrame / sent : 0,
      minFrame: sent ? this.window.minFrame : 0,
      maxFrame: sent ? this.window.maxFrame : 0,
      captured: this.window.captured,
      sent,
      dropped: this.window.dropped,
      errors: this.window.errors,
      totalCaptured: this.totalCaptured,
      totalSent: this.totalSent,
      totalBytes: this.totalBytes,
      totalDropped: this.totalDropped,
      totalErrors: this.totalErrors,
      droppedByReason: { ...this.droppedByReason },
      uptimeSec: Math.max(0, (now - this.startedAt) / 1000)
    };
    this._resetWindow(now);
    return result;
  }

  static format(s) {
    const drops = Object.entries(s.droppedByReason)
      .filter(([, n]) => n > 0)
      .map(([reason, n]) => `${reason}=${n}`)
      .join(', ');
    const frame = s.sent
      ? `${kb(s.avgFrame)} avg / ${kb(s.maxFrame)} max`
      : 'n/a';
    return [
      `capture ${s.captureFps.toFixed(1)} fps`,
      `sent ${s.sentFps.toFixed(1)} fps`,
      `frame ${frame}`,
      `rate ${(s.sentBytesPerSec / (1024 * 1024)).toFixed(2)} MB/s`,
      `total ${s.totalSent} frames / ${(s.totalBytes / (1024 * 1024)).toFixed(2)} MB`,
      `dropped ${s.totalDropped}${drops ? ` (${drops})` : ''}`,
      `errors ${s.totalErrors}`,
      `uptime ${Math.floor(s.uptimeSec / 3600)}h${Math.floor((s.uptimeSec % 3600) / 60)}m`
    ].join(' | ');
  }
}

module.exports = { Stats, kb };
