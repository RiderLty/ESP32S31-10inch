'use strict';

const MAGIC = Buffer.from('P4F1', 'ascii');
const HEADER_LEN = 16;
const MAX_UDP_PAYLOAD = 65507;

/**
 * UDP application-level fragment:
 *
 *   offset  size  field
 *   0       4     magic "P4F1"
 *   4       4     frameId (uint32 BE, wraps)
 *   8       2     chunkIndex (uint16 BE, zero-based)
 *   10      2     chunkCount (uint16 BE)
 *   12      4     totalLength (uint32 BE)
 *   16      N     JPEG bytes
 *
 * fragmentSize is the size of the complete UDP payload, including the header.
 */
function normalizeMagic(magic) {
  const value = Buffer.isBuffer(magic) ? magic : Buffer.from(String(magic), 'ascii');
  if (value.length !== 4) throw new Error('fragment magic must be exactly 4 ASCII bytes');
  return value;
}

function fragmentFrame(jpeg, frameId, fragmentSize, magic = MAGIC) {
  if (!Buffer.isBuffer(jpeg) || jpeg.length === 0) {
    throw new Error('fragmentFrame: JPEG buffer is empty');
  }
  if (!Number.isInteger(fragmentSize) || fragmentSize <= HEADER_LEN || fragmentSize > MAX_UDP_PAYLOAD) {
    throw new Error(`fragmentFrame: fragmentSize must be ${HEADER_LEN + 1}..${MAX_UDP_PAYLOAD}`);
  }
  const magicBytes = normalizeMagic(magic);

  const payloadSize = fragmentSize - HEADER_LEN;
  const chunkCount = Math.ceil(jpeg.length / payloadSize);
  if (chunkCount > 0xffff) {
    throw new Error(`fragmentFrame: too many chunks (${chunkCount})`);
  }

  const packets = new Array(chunkCount);
  for (let index = 0; index < chunkCount; index += 1) {
    const start = index * payloadSize;
    const end = Math.min(jpeg.length, start + payloadSize);
    const header = Buffer.allocUnsafe(HEADER_LEN);
    magicBytes.copy(header, 0);
    header.writeUInt32BE(frameId >>> 0, 4);
    header.writeUInt16BE(index, 8);
    header.writeUInt16BE(chunkCount, 10);
    header.writeUInt32BE(jpeg.length, 12);
    packets[index] = Buffer.concat([header, jpeg.subarray(start, end)], HEADER_LEN + (end - start));
  }
  return packets;
}

function parseFragmentPacket(packet, magic = MAGIC) {
  if (!Buffer.isBuffer(packet) || packet.length < HEADER_LEN) return null;
  const magicBytes = normalizeMagic(magic);
  if (!packet.subarray(0, 4).equals(magicBytes)) return null;

  const frameId = packet.readUInt32BE(4);
  const chunkIndex = packet.readUInt16BE(8);
  const chunkCount = packet.readUInt16BE(10);
  const totalLength = packet.readUInt32BE(12);

  if (chunkCount === 0 || chunkIndex >= chunkCount) return null;
  if (totalLength === 0) return null;
  if (packet.length <= HEADER_LEN) return null;

  return {
    frameId,
    chunkIndex,
    chunkCount,
    totalLength,
    payload: packet.subarray(HEADER_LEN)
  };
}

module.exports = {
  MAGIC,
  HEADER_LEN,
  MAX_UDP_PAYLOAD,
  fragmentFrame,
  parseFragmentPacket
};
