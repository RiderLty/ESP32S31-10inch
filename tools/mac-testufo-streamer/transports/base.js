'use strict';

class BaseTransport {
  constructor(config, logger, stats) {
    this.config = config;
    this.logger = logger;
    this.stats = stats;
    this.maxFrameBytes = Number.POSITIVE_INFINITY;
  }

  async start() {}

  /**
   * @param {Buffer} jpeg complete JPEG frame
   * @param {{sequence:number, capturedAt:number}} meta
   * @returns {Promise<boolean>} true if the frame was accepted by the transport
   */
  async sendFrame(jpeg, meta) { // eslint-disable-line no-unused-vars
    throw new Error('sendFrame() not implemented');
  }

  async stop() {}
}

module.exports = { BaseTransport };
