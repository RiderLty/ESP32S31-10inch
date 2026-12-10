'use strict';

const { spawn } = require('child_process');
const { BaseTransport } = require('./base');

function redactUrl(raw) {
  try {
    const url = new URL(raw);
    if (url.password) url.password = '***';
    return url.toString();
  } catch {
    return raw;
  }
}

/**
 * RTSP fallback path: CDP JPEG frames -> ffmpeg stdin (image2pipe) -> H.264 ->
 * RTSP over UDP/TCP. ffmpeg is an RTSP client that pushes to an RTSP server
 * (MediaMTX, most NVRs, etc.); it is not an RTSP server itself.
 */
class RtspTransport extends BaseTransport {
  constructor(config, logger, stats) {
    super(config, logger, stats);
    this.url = config.rtspUrl;
    this.ffmpegPath = config.ffmpegPath;
    this.proc = null;
    this.ready = false;
    this.stopping = false;
    this.restartTimer = null;
    this.restartDelay = 2000;
    this.stderrTail = '';
    this.lastDropLogAt = 0;
    this.started = false;
  }

  _args() {
    const cfg = this.config;
    const args = [
      '-hide_banner', '-loglevel', 'warning',
      '-f', 'image2pipe',
      '-framerate', String(cfg.targetFps),
      '-vcodec', 'mjpeg',
      '-i', 'pipe:0',
      '-an',
      '-c:v', cfg.rtspEncoder,
      '-pix_fmt', 'yuv420p',
      '-g', String(cfg.targetFps),
      '-keyint_min', String(cfg.targetFps),
      '-sc_threshold', '0',
      '-b:v', cfg.rtspBitrate,
      '-maxrate', cfg.rtspBitrate,
      '-bufsize', cfg.rtspBitrate,
      '-r', String(cfg.targetFps)
    ];

    if (cfg.rtspEncoder === 'libx264') {
      args.push('-preset', 'ultrafast', '-tune', 'zerolatency');
    }
    args.push(...cfg.rtspExtraArgs);
    args.push('-f', 'rtsp', '-rtsp_transport', cfg.rtspTransport, this.url);
    return args;
  }

  async _checkFfmpeg() {
    await new Promise((resolve, reject) => {
      let done = false;
      let timer = null;
      const finish = (err) => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        if (err) reject(err);
        else resolve();
      };
      const proc = spawn(this.ffmpegPath, ['-version'], { stdio: ['ignore', 'ignore', 'pipe'] });
      let stderr = '';
      proc.stderr.on('data', (chunk) => { stderr += chunk.toString(); });
      proc.on('error', (err) => {
        finish(new Error(
          `cannot run ${this.ffmpegPath}: ${err.message}; install ffmpeg (brew install ffmpeg) ` +
          'or set FFMPEG_PATH'
        ));
      });
      proc.on('close', (code) => {
        if (code === 0) finish();
        else finish(new Error(`ffmpeg -version failed (${code}): ${stderr.slice(-500)}`));
      });
      timer = setTimeout(() => {
        try { proc.kill('SIGKILL'); } catch { /* ignore */ }
        finish(new Error('ffmpeg -version timed out'));
      }, 5000);
      timer.unref?.();
    });
  }

  async start() {
    await this._checkFfmpeg();
    this.started = true;
    this.logger.info(
      `RTSP mode: JPEG -> ffmpeg (${this.config.rtspEncoder}, ${this.config.rtspBitrate}) -> ` +
      `${redactUrl(this.url)} over ${this.config.rtspTransport.toUpperCase()}`
    );
    this.logger.info('RTSP output requires an RTSP server (mediaMTX etc.) to accept the push');
    this._spawn();
  }

  _spawn() {
    if (this.stopping) return;
    this.ready = false;
    const args = this._args();
    const printable = args.map((arg) => (arg === this.url ? redactUrl(arg) : arg));
    this.logger.debug(`ffmpeg ${printable.join(' ')}`);
    const proc = spawn(this.ffmpegPath, args, { stdio: ['pipe', 'ignore', 'pipe'] });
    this.proc = proc;

    proc.on('spawn', () => {
      if (proc !== this.proc) return;
      this.ready = true;
      this.logger.info('ffmpeg started; RTSP push is ready');
    });

    proc.stdin.on('error', (err) => {
      this.logger.debug(`ffmpeg stdin error: ${err.message}`);
    });

    proc.stderr.on('data', (chunk) => {
      const text = chunk.toString();
      this.stderrTail = (this.stderrTail + text).slice(-4096);
      for (const line of text.split(/\r?\n/)) {
        if (line.trim()) this.logger.warn(`ffmpeg: ${line.trim()}`);
      }
    });

    proc.on('error', (err) => {
      this.stats.recordError();
      this.ready = false;
      this.logger.error(`ffmpeg spawn error: ${err.message}`);
    });

    proc.on('close', (code, signal) => {
      if (proc !== this.proc) return;
      this.proc = null;
      this.ready = false;
      if (this.stopping) return;

      this.stats.recordError();
      this.logger.warn(`ffmpeg exited (code=${code}, signal=${signal}); restarting in ${this.restartDelay} ms`);
      if (this.stderrTail.trim()) {
        this.logger.warn(`ffmpeg tail: ${this.stderrTail.trim().split(/\r?\n/).slice(-5).join(' | ')}`);
      }
      const delay = this.restartDelay;
      this.restartDelay = Math.min(this.restartDelay * 2, 30000);
      this.restartTimer = setTimeout(() => {
        this.restartTimer = null;
        this._spawn();
      }, delay);
      this.restartTimer.unref?.();
    });
  }

  async sendFrame(jpeg) {
    const proc = this.proc;
    if (!this.ready || !proc || !proc.stdin.writable) {
      return this._drop('rtsp-not-ready');
    }
    // Keep ffmpeg's stdin from growing without bound if the encoder/server is
    // slower than the capture rate.
    if (proc.stdin.writableLength > 8 * 1024 * 1024) {
      return this._drop('rtsp-backpressure');
    }

    try {
      proc.stdin.write(jpeg);
      this.restartDelay = 2000;
      this.stats.recordSent(jpeg.length);
      return true;
    } catch (err) {
      this.stats.recordError();
      this.logger.warn(`ffmpeg write failed: ${err.message}`);
      try { proc.kill('SIGKILL'); } catch { /* ignore */ }
      return false;
    }
  }

  _drop(reason) {
    this.stats.recordDropped(reason);
    const now = Date.now();
    if (now - this.lastDropLogAt > 5000) {
      this.lastDropLogAt = now;
      this.logger.warn(`frame dropped: ${reason}`);
    }
    return false;
  }

  async stop() {
    this.stopping = true;
    clearTimeout(this.restartTimer);
    this.restartTimer = null;
    const proc = this.proc;
    this.proc = null;
    this.ready = false;
    if (!proc) return;

    try { proc.stdin.end(); } catch { /* ignore */ }
    await new Promise((resolve) => {
      let done = false;
      const finish = () => {
        if (done) return;
        done = true;
        clearTimeout(force);
        clearTimeout(term);
        resolve();
      };
      proc.once('close', finish);
      const term = setTimeout(() => {
        try { proc.kill('SIGTERM'); } catch { /* ignore */ }
      }, 1500);
      const force = setTimeout(() => {
        try { proc.kill('SIGKILL'); } catch { /* ignore */ }
        finish();
      }, 4000);
    });
  }
}

module.exports = { RtspTransport, redactUrl };
