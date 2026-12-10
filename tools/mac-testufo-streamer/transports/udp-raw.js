'use strict';

const dgram = require('dgram');
const { BaseTransport } = require('./base');
const { MAX_UDP_PAYLOAD } = require('../lib/fragment');

/**
 * UDP raw transport: one complete JPEG per UDP datagram, no header.
 *
 * The maximum IPv4 UDP payload is 65507 bytes. Larger frames are dropped and
 * logged; lower JPEG_QUALITY or use udp-fragment/tcp in that case.
 */
class UdpRawTransport extends BaseTransport {
  constructor(config, logger, stats) {
    super(config, logger, stats);
    this.host = config.targetHost;
    this.port = config.targetPort;
    this.socket = null;
    this.stopping = false;
    this.lastDropLogAt = 0;
    this.maxFrameBytes = MAX_UDP_PAYLOAD;
  }

  async start() {
    this.socket = dgram.createSocket(this.config.udpFamily);
    this.socket.on('error', (err) => {
      this.stats.recordError();
      this.logger.error(`UDP socket error: ${err.message}`);
    });

    await new Promise((resolve, reject) => {
      const onError = (err) => {
        this.socket?.off('listening', onListening);
        reject(err);
      };
      const onListening = () => {
        this.socket?.off('error', onError);
        resolve();
      };
      this.socket.once('error', onError);
      this.socket.once('listening', onListening);
      this.socket.bind(0);
    });

    try {
      this.socket.setSendBufferSize(this.config.udpSendBufferBytes);
    } catch (err) {
      this.logger.debug(`could not set UDP send buffer: ${err.message}`);
    }

    this.logger.info(
      `UDP raw -> ${this.host}:${this.port}; one JPEG per datagram, max ${MAX_UDP_PAYLOAD} bytes`
    );
    this.logger.warn('UDP raw cannot carry JPEG frames larger than 65507 bytes; use tcp or udp-fragment if this happens');
  }

  async sendFrame(jpeg) {
    if (this.stopping || !this.socket) return false;
    if (jpeg.length > this.maxFrameBytes) {
      this.stats.recordDropped('udp-oversize', jpeg.length);
      const now = Date.now();
      if (now - this.lastDropLogAt > 5000) {
        this.lastDropLogAt = now;
        this.logger.warn(
          `JPEG is ${jpeg.length} bytes, larger than the ${this.maxFrameBytes}-byte UDP limit; ` +
          'lower JPEG_QUALITY or switch TRANSPORT to tcp/udp-fragment'
        );
      }
      return false;
    }

    return new Promise((resolve) => {
      let done = false;
      const finish = (ok, err) => {
        if (done) return;
        done = true;
        if (!ok) {
          this.stats.recordError();
          this.logger.warn(`UDP send failed: ${err?.message || 'unknown error'}`);
        }
        resolve(ok);
      };

      try {
        this.socket.send(jpeg, 0, jpeg.length, this.port, this.host, (err) => {
          if (err) return finish(false, err);
          this.stats.recordSent(jpeg.length);
          finish(true);
        });
      } catch (err) {
        finish(false, err);
      }
    });
  }

  async stop() {
    this.stopping = true;
    const socket = this.socket;
    this.socket = null;
    if (socket) {
      try { socket.close(); } catch { /* ignore */ }
    }
  }
}

module.exports = { UdpRawTransport };
