'use strict';

const dgram = require('dgram');
const { BaseTransport } = require('./base');
const { fragmentFrame, HEADER_LEN, MAX_UDP_PAYLOAD } = require('../lib/fragment');

/**
 * UDP application-level fragments (see lib/fragment.js for the wire format).
 * Chunks of one frame are sent sequentially. If any chunk fails, the frame is
 * incomplete and the receiver will discard it after its reassembly timeout.
 */
class UdpFragmentTransport extends BaseTransport {
  constructor(config, logger, stats) {
    super(config, logger, stats);
    this.host = config.targetHost;
    this.port = config.targetPort;
    this.fragmentSize = config.fragmentSize;
    this.magic = Buffer.from(config.udpFragmentMagic || 'P4F1', 'ascii');
    this.socket = null;
    this.stopping = false;
    this.frameId = 0;
    this.frames = 0;
    this.lastErrorLogAt = 0;
  }

  async start() {
    this.socket = dgram.createSocket(this.config.udpFamily);
    this.socket.on('error', (err) => {
      this.stats.recordError();
      const now = Date.now();
      if (now - this.lastErrorLogAt > 5000) {
        this.lastErrorLogAt = now;
        this.logger.error(`UDP socket error: ${err.message}`);
      }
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
      `UDP fragment -> ${this.host}:${this.port}; magic=${this.magic.toString('ascii')} ` +
      `fragment ${this.fragmentSize} bytes (${HEADER_LEN}-byte header, ` +
      `${this.fragmentSize - HEADER_LEN} bytes payload); max datagram ${MAX_UDP_PAYLOAD}`
    );
  }

  async sendFrame(jpeg) {
    if (this.stopping || !this.socket) return false;

    let packets;
    try {
      packets = fragmentFrame(jpeg, this.frameId, this.fragmentSize, this.magic);
    } catch (err) {
      this.stats.recordDropped('fragment-error', jpeg.length);
      this.logger.warn(`cannot fragment frame: ${err.message}`);
      return false;
    }

    this.frameId = (this.frameId + 1) >>> 0;

    for (const packet of packets) {
      const ok = await this._sendPacket(packet);
      if (!ok) {
        this.stats.recordDropped('fragment-send-error', jpeg.length);
        return false;
      }
    }

    this.stats.recordSent(jpeg.length);
    this.frames += 1;
    if (this.frames === 1) {
      this.logger.info(`frame split into ${packets.length} fragments`);
    }
    return true;
  }

  _sendPacket(packet) {
    return new Promise((resolve) => {
      let done = false;
      const finish = (ok, err) => {
        if (done) return;
        done = true;
        if (!ok) {
          this.stats.recordError();
          const now = Date.now();
          if (now - this.lastErrorLogAt > 5000) {
            this.lastErrorLogAt = now;
            this.logger.warn(`UDP fragment send failed: ${err?.message || 'unknown error'}`);
          }
        }
        resolve(ok);
      };

      try {
        this.socket.send(packet, 0, packet.length, this.port, this.host, (err) => {
          if (err) return finish(false, err);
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

module.exports = { UdpFragmentTransport };
