'use strict';

const net = require('net');
const { BaseTransport } = require('./base');

/**
 * TCP transport:
 *
 *   [uint32 BE JPEG length][JPEG bytes][uint32 BE JPEG length][JPEG bytes]...
 *
 * One long-lived TCP connection is kept open. If the receiver closes it or the
 * network drops it, the adapter reconnects with exponential backoff. Frames are
 * dropped while disconnected; a custom control protocol is not needed.
 */
class TcpTransport extends BaseTransport {
  constructor(config, logger, stats) {
    super(config, logger, stats);
    this.host = config.targetHost;
    this.port = config.targetPort;
    this.socket = null;
    this.connected = false;
    this.connecting = false;
    this.stopping = false;
    this.reconnectTimer = null;
    this.connectTimer = null;
    this.reconnectDelay = config.tcpReconnectMs;
    this.lastDropLogAt = 0;
    this.lastErrorLogAt = 0;
  }

  async start() {
    this.logger.info(
      `TCP receiver ${this.host}:${this.port}; framing = uint32 ` +
      `${this.config.tcpLengthEndian.toUpperCase()} length + JPEG`
    );
    this._connect();
  }

  _connect() {
    if (this.stopping || this.socket || this.connecting) return;
    this.connecting = true;
    this.logger.debug(`connecting to ${this.host}:${this.port}`);

    const socket = net.createConnection({ host: this.host, port: this.port });
    this.socket = socket;
    socket.setNoDelay(true);
    socket.setKeepAlive(true, 5000);

    this.connectTimer = setTimeout(() => {
      if (!this.connected) {
        socket.destroy(new Error(`TCP connect timeout after ${this.config.tcpConnectTimeoutMs} ms`));
      }
    }, this.config.tcpConnectTimeoutMs);
    this.connectTimer.unref?.();

    socket.once('connect', () => {
      if (socket !== this.socket) return;
      clearTimeout(this.connectTimer);
      this.connectTimer = null;
      this.connecting = false;
      this.connected = true;
      this.reconnectDelay = this.config.tcpReconnectMs;
      this.logger.info(`connected to ${this.host}:${this.port}`);
    });

    // The receiver is not expected to talk back. Drain and ignore any bytes so
    // that a chatty peer cannot fill the socket receive buffer.
    socket.on('data', () => {});

    socket.on('error', (err) => {
      this.stats.recordError();
      const now = Date.now();
      if (now - this.lastErrorLogAt > 5000) {
        this.lastErrorLogAt = now;
        this.logger.warn(`socket error: ${err.message}`);
      }
    });

    socket.on('close', () => {
      clearTimeout(this.connectTimer);
      this.connectTimer = null;
      const wasConnected = this.connected;
      if (this.socket === socket) this.socket = null;
      this.connected = false;
      this.connecting = false;
      if (wasConnected) this.logger.warn('TCP connection closed by receiver');
      if (!this.stopping) this._scheduleReconnect();
    });
  }

  _scheduleReconnect() {
    if (this.stopping || this.reconnectTimer) return;
    const delay = this.reconnectDelay;
    this.reconnectDelay = Math.min(this.reconnectDelay * 2, this.config.tcpMaxReconnectMs);
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = null;
      this._connect();
    }, delay);
    this.reconnectTimer.unref?.();
    this.logger.debug(`reconnecting in ${delay} ms`);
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

  async sendFrame(jpeg) {
    const socket = this.socket;
    if (!this.connected || !socket || socket.destroyed || !socket.writable) {
      return this._drop('tcp-disconnected');
    }
    if (socket.writableLength > this.config.tcpHighWaterBytes) {
      return this._drop('tcp-backpressure');
    }

    const header = Buffer.allocUnsafe(4);
    if (this.config.tcpLengthEndian === 'le') header.writeUInt32LE(jpeg.length, 0);
    else header.writeUInt32BE(jpeg.length, 0);
    try {
      // cork/uncork keeps the 4-byte header and the JPEG in the same writev.
      socket.cork();
      socket.write(header);
      socket.write(jpeg);
      socket.uncork();
      this.stats.recordSent(jpeg.length);
      return true;
    } catch (err) {
      this.stats.recordError();
      this.logger.warn(`TCP write failed: ${err.message}`);
      try { socket.destroy(); } catch { /* ignore */ }
      return false;
    }
  }

  async stop() {
    this.stopping = true;
    clearTimeout(this.reconnectTimer);
    clearTimeout(this.connectTimer);
    this.reconnectTimer = null;
    this.connectTimer = null;
    const socket = this.socket;
    this.socket = null;
    this.connected = false;
    this.connecting = false;
    if (socket) {
      try { socket.end(); } catch { /* ignore */ }
      try { socket.destroy(); } catch { /* ignore */ }
    }
  }
}

module.exports = { TcpTransport };
