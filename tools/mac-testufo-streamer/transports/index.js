'use strict';

const { TcpTransport } = require('./tcp');
const { UdpRawTransport } = require('./udp-raw');
const { UdpFragmentTransport } = require('./udp-fragment');
const { HttpMjpegTransport } = require('./http-mjpeg');
const { RtspTransport } = require('./rtsp');

function createTransport(config, logger, stats) {
  const scope = logger.child(`transport:${config.transport}`);
  switch (config.transport) {
    case 'tcp':
      return new TcpTransport(config, scope, stats);
    case 'udp-raw':
      return new UdpRawTransport(config, scope, stats);
    case 'udp-fragment':
      return new UdpFragmentTransport(config, scope, stats);
    case 'http-mjpeg':
      return new HttpMjpegTransport(config, scope, stats);
    case 'rtsp':
      return new RtspTransport(config, scope, stats);
    default:
      throw new Error(`unknown transport: ${config.transport}`);
  }
}

module.exports = { createTransport };
