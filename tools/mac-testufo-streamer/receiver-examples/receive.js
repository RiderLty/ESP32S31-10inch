#!/usr/bin/env node
'use strict';

/*
 * Dependency-free test receiver for mac-testufo-streamer.
 *
 *   node receive.js --transport tcp --port 9000 --out latest.jpg
 *   node receive.js --transport udp-raw --port 9000 --out latest.jpg
 *   node receive.js --transport udp-fragment --port 9000 --out latest.jpg
 *
 * The receiver writes the most recent complete JPEG to --out every
 * --save-every frames (default 30, i.e. about once per second at 30 fps).
 * It also prints receipt FPS and byte rate every 5 seconds.
 *
 * For http-mjpeg use VLC/ffplay/browser; for rtsp use ffplay/VLC against the
 * RTSP server that the streamer pushes to.
 */

const dgram = require('dgram');
const fs = require('fs');
const net = require('net');
const path = require('path');
const { jpegInfo } = require('../lib/jpeg');
const { HEADER_LEN } = require('../lib/fragment');

const MAX_FRAME_BYTES = 32 * 1024 * 1024;
const args = process.argv.slice(2);

function arg(name, fallback) {
  const i = args.indexOf(`--${name}`);
  if (i === -1) return fallback;
  return args[i + 1] === undefined ? fallback : args[i + 1];
}

const mode = String(arg('transport', 'tcp')).toLowerCase();
const host = arg('host', '0.0.0.0');
const port = Number(arg('port', '9000'));
const out = path.resolve(arg('out', 'latest.jpg'));
const saveEvery = Math.max(1, Number(arg('save-every', '30')) || 30);
const magic = Buffer.from(arg('magic', 'P4F1'), 'ascii');
const lengthEndian = String(arg('length-endian', 'be')).toLowerCase();

if (!['tcp', 'udp-raw', 'udp-fragment'].includes(mode)) {
  console.error('HTTP/RTSP are not packet receivers.');
  console.error('  http-mjpeg: open the streamer URL in VLC/ffplay/browser');
  console.error('  rtsp:       play the RTSP server URL with ffplay/VLC');
  process.exit(2);
}
if (!Number.isInteger(port) || port < 1 || port > 65535) {
  console.error('--port must be 1..65535');
  process.exit(2);
}
if (magic.length !== 4) {
  console.error('--magic must be exactly 4 ASCII characters (default P4F1)');
  process.exit(2);
}
if (lengthEndian !== 'be' && lengthEndian !== 'le') {
  console.error('--length-endian must be be or le');
  process.exit(2);
}

let frames = 0;
let bytes = 0;
let windowFrames = 0;
let windowBytes = 0;
let lastFrame = null;
let lastFrameSize = 0;
let lastInfo = null;
let writeErrorLogged = false;
let tcpClients = 0;

function writeFrame(jpeg) {
  if (!lastInfo && frames > 0) {
    lastInfo = jpegInfo(jpeg);
    if (lastInfo) console.log(`first frame: ${lastInfo.width}x${lastInfo.height}, ${lastInfo.components} components`);
  }
  lastFrame = jpeg;
  lastFrameSize = jpeg.length;
  if (frames % saveEvery !== 0) return;
  try {
    const tmp = `${out}.tmp`;
    fs.writeFileSync(tmp, jpeg);
    fs.renameSync(tmp, out);
  } catch (err) {
    if (!writeErrorLogged) {
      writeErrorLogged = true;
      console.error(`cannot write ${out}: ${err.message}`);
    }
  }
}

function acceptFrame(jpeg) {
  if (!Buffer.isBuffer(jpeg) || jpeg.length < 4) return;
  if (jpeg[0] !== 0xff || jpeg[1] !== 0xd8) return;
  frames += 1;
  windowFrames += 1;
  bytes += jpeg.length;
  windowBytes += jpeg.length;
  writeFrame(jpeg);
}

function startStats() {
  setInterval(() => {
    const fps = windowFrames / 5;
    const mbps = windowBytes / 5 / (1024 * 1024);
    const info = lastInfo ? ` ${lastInfo.width}x${lastInfo.height}` : '';
    const clients = mode === 'tcp' ? ` clients=${tcpClients}` : '';
    console.log(
      `recv ${mode}: ${fps.toFixed(1)} fps | ${mbps.toFixed(2)} MB/s | ` +
      `last ${(lastFrameSize / 1024).toFixed(1)} KB${info} | frames ${frames}${clients}`
    );
    windowFrames = 0;
    windowBytes = 0;
  }, 5000).unref();
}

function startTcp() {
  const server = net.createServer((socket) => {
    tcpClients += 1;
    console.log(`TCP client connected (${tcpClients})`);
    let pending = Buffer.alloc(0);
    socket.on('data', (chunk) => {
      pending = pending.length ? Buffer.concat([pending, chunk]) : chunk;
      while (pending.length >= 4) {
        const length = lengthEndian === 'le' ? pending.readUInt32LE(0) : pending.readUInt32BE(0);
        if (length === 0 || length > MAX_FRAME_BYTES) {
          console.error(`bad TCP frame length ${length}; closing connection`);
          socket.destroy();
          return;
        }
        if (pending.length < 4 + length) break;
        const jpeg = pending.subarray(4, 4 + length);
        pending = pending.subarray(4 + length);
        acceptFrame(jpeg);
      }
      if (pending.length > MAX_FRAME_BYTES) {
        console.error('TCP buffer exceeded maximum frame size; closing connection');
        socket.destroy();
      }
    });
    socket.on('error', (err) => console.error(`TCP client error: ${err.message}`));
    socket.on('close', () => {
      tcpClients = Math.max(0, tcpClients - 1);
      console.log(`TCP client disconnected (${tcpClients})`);
    });
  });
  server.on('error', (err) => {
    console.error(`TCP server error: ${err.message}`);
    process.exit(1);
  });
  server.listen(port, host, () => {
    console.log(`listening TCP ${host}:${port}; output ${out}`);
  });
  return server;
}

function startUdpRaw(socket) {
  socket.on('message', (msg) => acceptFrame(msg));
  socket.on('error', (err) => {
    console.error(`UDP server error: ${err.message}`);
    process.exit(1);
  });
  socket.bind(port, host, () => {
    console.log(`listening UDP raw ${host}:${port}; output ${out}`);
  });
}

function startUdpFragment(socket) {
  const assemblies = new Map();

  socket.on('message', (msg, rinfo) => {
    if (msg.length < HEADER_LEN || !msg.subarray(0, 4).equals(magic)) return;
    const frameId = msg.readUInt32BE(4);
    const index = msg.readUInt16BE(8);
    const count = msg.readUInt16BE(10);
    const totalLength = msg.readUInt32BE(12);

    if (!count || index >= count || !totalLength || totalLength > MAX_FRAME_BYTES) return;
    if (msg.length <= HEADER_LEN) return;

    const key = `${rinfo.address}:${frameId}`;
    let assembly = assemblies.get(key);
    if (!assembly) {
      assembly = {
        count,
        totalLength,
        chunks: new Array(count),
        received: 0,
        createdAt: Date.now()
      };
      assemblies.set(key, assembly);
    }
    if (assembly.count !== count || assembly.totalLength !== totalLength) {
      assemblies.delete(key);
      return;
    }
    if (!assembly.chunks[index]) {
      assembly.chunks[index] = Buffer.from(msg.subarray(HEADER_LEN));
      assembly.received += 1;
    }

    if (assembly.received === assembly.count) {
      assemblies.delete(key);
      const jpeg = Buffer.concat(assembly.chunks);
      if (jpeg.length === totalLength) acceptFrame(jpeg);
    }
  });

  socket.on('error', (err) => {
    console.error(`UDP server error: ${err.message}`);
    process.exit(1);
  });

  setInterval(() => {
    const cutoff = Date.now() - 2000;
    for (const [key, assembly] of assemblies) {
      if (assembly.createdAt < cutoff) assemblies.delete(key);
    }
  }, 2000).unref();

  socket.bind(port, host, () => {
    console.log(`listening UDP fragment ${host}:${port}; output ${out}`);
    console.log(`fragment header: "${magic.toString('ascii')}" + u32 frameId + u16 index + u16 count + u32 totalLength`);
  });
}

startStats();
console.log(`writing every ${saveEvery} frame(s) to ${out}`);

let close = null;
if (mode === 'tcp') {
  const server = startTcp();
  close = () => server.close();
} else {
  const socket = dgram.createSocket('udp4');
  if (mode === 'udp-raw') startUdpRaw(socket);
  else startUdpFragment(socket);
  close = () => {
    try { socket.close(); } catch { /* ignore */ }
  };
}

function shutdown(signal) {
  console.log(`\n${signal}: received ${frames} frames, ${(bytes / (1024 * 1024)).toFixed(2)} MB`);
  if (lastFrame) {
    try { fs.writeFileSync(out, lastFrame); } catch { /* ignore */ }
  }
  if (close) close();
  setTimeout(() => process.exit(0), 50).unref();
}

process.on('SIGINT', () => shutdown('SIGINT'));
process.on('SIGTERM', () => shutdown('SIGTERM'));
