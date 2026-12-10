'use strict';

const SOF_MARKERS = new Set([
  0xc0, 0xc1, 0xc2, 0xc3,
  0xc5, 0xc6, 0xc7,
  0xc9, 0xca, 0xcb,
  0xcd, 0xce, 0xcf
]);

function isJpeg(buf) {
  return (
    Buffer.isBuffer(buf) &&
    buf.length >= 4 &&
    buf[0] === 0xff &&
    buf[1] === 0xd8 &&
    buf[buf.length - 2] === 0xff &&
    buf[buf.length - 1] === 0xd9
  );
}

/**
 * Minimal JPEG header parser. Returns { width, height, components, progressive }
 * for a baseline/progressive SOF marker, or null if no frame header was found.
 * This is only used for logging and sanity checks; the receiver does the decode.
 */
function jpegInfo(buf) {
  if (!Buffer.isBuffer(buf) || buf.length < 4 || buf[0] !== 0xff || buf[1] !== 0xd8) {
    return null;
  }

  let offset = 2;
  while (offset + 4 <= buf.length) {
    if (buf[offset] !== 0xff) {
      offset += 1;
      continue;
    }

    let marker = buf[offset + 1];
    // Fill bytes are allowed before a marker.
    while (marker === 0xff && offset + 2 < buf.length) {
      offset += 1;
      marker = buf[offset + 1];
    }

    if (marker === 0xd8 || marker === 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
      offset += 2;
      continue;
    }
    if (marker === 0xd9 || marker === 0xda) break;

    if (offset + 4 > buf.length) break;
    const length = buf.readUInt16BE(offset + 2);
    if (length < 2) return null;

    if (SOF_MARKERS.has(marker)) {
      if (offset + 10 > buf.length) return null;
      return {
        width: buf.readUInt16BE(offset + 7),
        height: buf.readUInt16BE(offset + 5),
        components: buf[offset + 9],
        progressive: marker === 0xc2 || marker === 0xc6 || marker === 0xca || marker === 0xce
      };
    }
    offset += 2 + length;
  }
  return null;
}

module.exports = { isJpeg, jpegInfo };
