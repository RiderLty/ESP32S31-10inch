'use strict';

const http = require('http');
const { BaseTransport } = require('./base');

const BOUNDARY = 'frame';

/**
 * HTTP MJPEG server. The receiver (VLC/ffplay/browser/p4bridge-ffmpeg) opens:
 *
 *   http://<mac-lan-ip>:<HTTP_BIND_PORT><HTTP_PATH>
 *
 * This is a server-mode transport: TARGET_HOST/TARGET_PORT are not used.
 */
class HttpMjpegTransport extends BaseTransport {
  constructor(config, logger, stats) {
    super(config, logger, stats);
    this.host = config.httpBindHost;
    this.port = config.httpBindPort;
    this.path = config.httpPath;
    this.server = null;
    this.clients = new Set();
    this.lastNoClientLogAt = 0;
  }

  async start() {
    this.server = http.createServer((req, res) => this._handle(req, res));
    this.server.timeout = 0;
    this.server.keepAliveTimeout = 0;
    this.server.on('clientError', (err, socket) => {
      this.logger.debug(`HTTP client error: ${err.message}`);
      try { socket.destroy(); } catch { /* ignore */ }
    });

    await new Promise((resolve, reject) => {
      const onError = (err) => {
        this.server?.off('listening', onListening);
        reject(err);
      };
      const onListening = () => {
        this.server?.off('error', onError);
        resolve();
      };
      this.server.once('error', onError);
      this.server.once('listening', onListening);
      this.server.listen(this.port, this.host);
    });

    this.server.on('error', (err) => {
      this.stats.recordError();
      this.logger.error(`HTTP server error: ${err.message}`);
    });

    const shownHost = this.host === '0.0.0.0' || this.host === '::' ? '<this-mac-lan-ip>' : this.host;
    this.logger.info(`HTTP MJPEG listening on http://${shownHost}:${this.port}${this.path}`);
  }

  _handle(req, res) {
    let pathname = '/';
    try {
      pathname = new URL(req.url, 'http://localhost').pathname;
    } catch {
      res.writeHead(400, { 'Content-Type': 'text/plain' });
      res.end('bad request\n');
      return;
    }

    if (pathname === '/healthz') {
      const body = JSON.stringify({ ok: true, transport: 'http-mjpeg', clients: this.clients.size });
      res.writeHead(200, {
        'Content-Type': 'application/json',
        'Content-Length': Buffer.byteLength(body),
        'Cache-Control': 'no-store'
      });
      res.end(body);
      return;
    }

    if (pathname !== this.path) {
      res.writeHead(404, { 'Content-Type': 'text/plain' });
      res.end('not found; stream path is ' + this.path + '\n');
      return;
    }

    res.writeHead(200, {
      'Content-Type': `multipart/x-mixed-replace; boundary=${BOUNDARY}`,
      'Cache-Control': 'no-cache, no-store, must-revalidate',
      Pragma: 'no-cache',
      Connection: 'close',
      'Access-Control-Allow-Origin': '*'
    });
    // Send the headers immediately so clients such as fetch/VLC consider the
    // stream open before the first frame arrives.
    res.flushHeaders();

    const client = { res, blocked: false };
    this.clients.add(client);
    this.logger.info(`MJPEG client connected (${this.clients.size} total)`);

    const remove = () => {
      if (!this.clients.has(client)) return;
      this.clients.delete(client);
      this.logger.info(`MJPEG client disconnected (${this.clients.size} total)`);
    };
    res.on('close', remove);
    res.on('error', (err) => this.logger.debug(`MJPEG response error: ${err.message}`));
    res.on('drain', () => { client.blocked = false; });
  }

  async sendFrame(jpeg) {
    if (this.clients.size === 0) {
      const now = Date.now();
      if (now - this.lastNoClientLogAt > 10000) {
        this.lastNoClientLogAt = now;
        this.logger.debug('no MJPEG clients connected yet');
      }
      this.stats.recordDropped('http-no-clients');
      return false;
    }

    const header = Buffer.from(
      `--${BOUNDARY}\r\n` +
      'Content-Type: image/jpeg\r\n' +
      `Content-Length: ${jpeg.length}\r\n` +
      '\r\n',
      'ascii'
    );
    let delivered = 0;

    for (const client of this.clients) {
      if (client.blocked || !client.res.writable) continue;
      try {
        const ok1 = client.res.write(header);
        const ok2 = client.res.write(jpeg);
        const ok3 = client.res.write('\r\n');
        delivered += 1;
        if (!ok1 || !ok2 || !ok3) {
          client.blocked = true;
        }
      } catch (err) {
        this.logger.debug(`MJPEG write failed: ${err.message}`);
      }
    }

    if (delivered > 0) {
      this.stats.recordSent(jpeg.length);
      return true;
    }

    this.stats.recordDropped('http-backpressure');
    return false;
  }

  async stop() {
    for (const client of this.clients) {
      try { client.res.end(); } catch { /* ignore */ }
    }
    this.clients.clear();

    const server = this.server;
    this.server = null;
    if (!server) return;

    try { server.close(); } catch { /* ignore */ }
    if (typeof server.closeAllConnections === 'function') {
      try { server.closeAllConnections(); } catch { /* ignore */ }
    }
  }
}

module.exports = { HttpMjpegTransport };
