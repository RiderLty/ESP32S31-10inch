'use strict';

const path = require('path');
const dotenv = require('dotenv');

const ROOT = __dirname;
dotenv.config({ path: process.env.ENV_FILE || path.join(ROOT, '.env') });

const TRANSPORTS = new Set(['tcp', 'udp-raw', 'udp-fragment', 'http-mjpeg', 'rtsp']);

function fail(name, message) {
  throw new Error(`[config] ${name}: ${message}`);
}

function str(name, fallback = '') {
  const value = process.env[name];
  return value === undefined ? fallback : value.trim();
}

function integer(name, fallback, min, max) {
  const raw = str(name, String(fallback));
  if (raw === '') return fallback;
  if (!/^[0-9]+$/.test(raw)) {
    fail(name, `expected a non-negative integer, got "${raw}" (replace placeholder values in .env)`);
  }
  const value = Number(raw);
  if (!Number.isSafeInteger(value) || value < min || value > max) {
    fail(name, `must be between ${min} and ${max}, got ${raw}`);
  }
  return value;
}

function boolean(name, fallback) {
  const raw = str(name, fallback ? 'true' : 'false').toLowerCase();
  if (['1', 'true', 'yes', 'on'].includes(raw)) return true;
  if (['0', 'false', 'no', 'off'].includes(raw)) return false;
  fail(name, `expected true/false, got "${raw}"`);
}

function jsonArray(name) {
  const raw = str(name, '[]');
  if (raw === '') return [];
  let parsed;
  try {
    parsed = JSON.parse(raw);
  } catch (err) {
    fail(name, `expected a JSON array, e.g. ["--use-angle=metal"], got ${raw}`);
  }
  if (!Array.isArray(parsed) || parsed.some((v) => typeof v !== 'string')) {
    fail(name, 'expected a JSON array of strings');
  }
  return parsed;
}

function commaList(name, fallback) {
  const raw = str(name, fallback);
  return raw.split(',').map((s) => s.trim()).filter(Boolean);
}

function pathOption(name, fallback) {
  const value = str(name, fallback);
  if (!value) return '';
  return path.isAbsolute(value) ? value : path.resolve(ROOT, value);
}

const transport = str('TRANSPORT', 'tcp').toLowerCase();
if (!TRANSPORTS.has(transport)) {
  fail('TRANSPORT', `unknown transport "${transport}"; use ${[...TRANSPORTS].join(', ')}`);
}

const rtspPath = str('RTSP_PATH', '/live/testufo');
if (!rtspPath.startsWith('/')) fail('RTSP_PATH', 'must start with "/"');

const httpPath = str('HTTP_PATH', '/stream');
if (!httpPath.startsWith('/')) fail('HTTP_PATH', 'must start with "/"');

const targetHost = str('TARGET_HOST', 'RECEIVER_IP');
const targetPortRaw = str('TARGET_PORT', '9000');
let targetPort = null;
if (/^[0-9]+$/.test(targetPortRaw)) {
  targetPort = integer('TARGET_PORT', 9000, 1, 65535);
} else if (targetPortRaw !== 'RECEIVER_PORT') {
  fail('TARGET_PORT', `expected a port number, got "${targetPortRaw}"`);
}

const config = {
  root: ROOT,
  transport,
  targetHost,
  targetPort,

  pageUrl: str('PAGE_URL', 'https://testufo.com/'),
  viewportWidth: integer('VIEWPORT_WIDTH', 1280, 64, 7680),
  viewportHeight: integer('VIEWPORT_HEIGHT', 800, 64, 4320),
  targetFps: integer('TARGET_FPS', 30, 1, 240),
  jpegQuality: integer('JPEG_QUALITY', 80, 1, 100),

  headless: boolean('HEADLESS', true),
  // Non-headless: put Chrome in its own window with the exact viewport size so
  // it does not grow every time the browser restarts (see --window-position).
  windowed: boolean('WINDOWED', false),
  windowX: integer('WINDOW_X', 0, -32000, 32000),
  windowY: integer('WINDOW_Y', 0, -32000, 32000),
  keepBrowserOpen: boolean('KEEP_BROWSER_OPEN', false),
  remoteDebugPort: integer('REMOTE_DEBUG_PORT', 0, 0, 65535),
  chromeExecutablePath: str('CHROME_EXECUTABLE_PATH', ''),
  userDataDir: pathOption('USER_DATA_DIR', ''),
  browserExtraArgs: jsonArray('BROWSER_EXTRA_ARGS'),

  pageLoadTimeoutMs: integer('PAGE_LOAD_TIMEOUT_MS', 60000, 5000, 300000),
  autoClickStart: boolean('AUTO_CLICK_START', true),
  startSelectors: commaList(
    'START_SELECTORS',
    'button,[role="button"],input[type="button"],input[type="submit"],a'
  ),
  startTextPattern: str('START_TEXT_PATTERN', '^(start|start test|begin|go|开始|开始测试|运行)$'),

  watchdogCheckMs: integer('WATCHDOG_CHECK_MS', 5000, 1000, 120000),
  watchdogTimeoutMs: integer('WATCHDOG_TIMEOUT_MS', 15000, 3000, 300000),
  restartDelayMs: integer('RESTART_DELAY_MS', 2000, 200, 120000),
  maxRestartDelayMs: integer('MAX_RESTART_DELAY_MS', 30000, 1000, 600000),

  statsIntervalMs: integer('STATS_INTERVAL_MS', 5000, 1000, 300000),
  logLevel: str('LOG_LEVEL', 'info').toLowerCase(),
  logFrameInfo: boolean('LOG_FRAME_INFO', false),

  fragmentSize: integer('FRAGMENT_SIZE', 1400, 64, 65507),
  udpFragmentMagic: str('UDP_FRAGMENT_MAGIC', 'P4F1'),
  udpFamily: str('UDP_FAMILY', 'udp4').toLowerCase(),
  udpSendBufferBytes: integer('UDP_SEND_BUFFER_BYTES', 4 * 1024 * 1024, 65536, 128 * 1024 * 1024),

  tcpLengthEndian: str('TCP_LENGTH_ENDIAN', 'be').toLowerCase(),
  tcpConnectTimeoutMs: integer('TCP_CONNECT_TIMEOUT_MS', 5000, 500, 120000),
  tcpReconnectMs: integer('TCP_RECONNECT_MS', 2000, 200, 120000),
  tcpMaxReconnectMs: integer('TCP_MAX_RECONNECT_MS', 15000, 1000, 600000),
  tcpHighWaterBytes: integer('TCP_HIGH_WATER_BYTES', 4 * 1024 * 1024, 65536, 512 * 1024 * 1024),

  httpBindHost: str('HTTP_BIND_HOST', '0.0.0.0'),
  httpBindPort: integer('HTTP_BIND_PORT', 8080, 1, 65535),
  httpPath,

  ffmpegPath: str('FFMPEG_PATH', 'ffmpeg'),
  rtspUrl: str('RTSP_URL', ''),
  rtspPath,
  rtspTransport: str('RTSP_TRANSPORT', 'udp').toLowerCase(),
  rtspEncoder: str('RTSP_ENCODER', 'libx264'),
  rtspBitrate: str('RTSP_BITRATE', '4M'),
  rtspExtraArgs: jsonArray('RTSP_EXTRA_ARGS')
};

if (config.logLevel !== 'debug' && config.logLevel !== 'info' && config.logLevel !== 'warn' && config.logLevel !== 'error') {
  fail('LOG_LEVEL', 'use debug, info, warn or error');
}
if (!['udp4', 'udp6'].includes(config.udpFamily)) fail('UDP_FAMILY', 'use udp4 or udp6');
if (!['be', 'le'].includes(config.tcpLengthEndian)) fail('TCP_LENGTH_ENDIAN', 'use be or le');
if (!/^[\x20-\x7e]{4}$/.test(config.udpFragmentMagic)) {
  fail('UDP_FRAGMENT_MAGIC', 'must be exactly 4 printable ASCII characters (default P4F1)');
}
if (!['udp', 'tcp'].includes(config.rtspTransport)) fail('RTSP_TRANSPORT', 'use udp or tcp');
if (config.maxRestartDelayMs < config.restartDelayMs) {
  fail('MAX_RESTART_DELAY_MS', 'must be >= RESTART_DELAY_MS');
}
if (config.fragmentSize <= 16) fail('FRAGMENT_SIZE', 'must be larger than the 16-byte UDP fragment header');

// The URL is completed in stream.js after target placeholders have been
// validated. Keeping the raw empty value here lets `http-mjpeg` run without
// configuring TARGET_HOST/TARGET_PORT at all.
if (!config.rtspUrl && config.targetHost !== 'RECEIVER_IP' && config.targetPort) {
  config.rtspUrl = `rtsp://${config.targetHost}:${config.targetPort}${config.rtspPath}`;
}

module.exports = config;
