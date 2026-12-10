'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const {
  HEADER_LEN,
  MAGIC,
  fragmentFrame,
  parseFragmentPacket
} = require('../lib/fragment');

test('fragmentFrame splits and parseFragmentPacket reassembles a frame', () => {
  const jpeg = Buffer.alloc(5000);
  for (let i = 0; i < jpeg.length; i += 1) jpeg[i] = i & 0xff;

  const packets = fragmentFrame(jpeg, 0x11223344, 1400);
  const payloadSize = 1400 - HEADER_LEN;
  assert.equal(packets.length, Math.ceil(jpeg.length / payloadSize));
  assert.equal(packets[0].length, 1400);
  assert.equal(packets.at(-1).length, HEADER_LEN + (jpeg.length % payloadSize || payloadSize));

  const chunks = new Array(packets.length);
  let totalLength = 0;
  for (const packet of packets) {
    assert.ok(packet.subarray(0, 4).equals(MAGIC));
    const parsed = parseFragmentPacket(packet);
    assert.ok(parsed);
    assert.equal(parsed.frameId, 0x11223344);
    assert.equal(parsed.chunkCount, packets.length);
    assert.equal(parsed.totalLength, jpeg.length);
    totalLength = parsed.totalLength;
    chunks[parsed.chunkIndex] = parsed.payload;
  }

  assert.equal(totalLength, jpeg.length);
  assert.ok(Buffer.concat(chunks).equals(jpeg));
});

test('custom 4-byte magic is honored', () => {
  const jpeg = Buffer.alloc(100, 0x33);
  const packet = fragmentFrame(jpeg, 9, 64, 'XUFO')[0];
  assert.ok(packet.subarray(0, 4).equals(Buffer.from('XUFO')));
  assert.equal(parseFragmentPacket(packet), null); // default magic must reject it
  assert.ok(parseFragmentPacket(packet, 'XUFO'));
});

test('fragmentFrame rejects invalid input', () => {
  assert.throws(() => fragmentFrame(Buffer.alloc(0), 1, 1400), /empty/);
  assert.throws(() => fragmentFrame(Buffer.alloc(10), 1, 16), /fragmentSize/);
  assert.throws(() => fragmentFrame(Buffer.alloc(10), 1, 65508), /fragmentSize/);
  assert.throws(() => fragmentFrame(Buffer.alloc(10), 1, 1400, 'ABC'), /magic/);
});

test('parseFragmentPacket rejects bad packets', () => {
  assert.equal(parseFragmentPacket(Buffer.alloc(10)), null);
  const badMagic = Buffer.alloc(HEADER_LEN + 1);
  badMagic.write('NOPE', 0, 'ascii');
  assert.equal(parseFragmentPacket(badMagic), null);

  const badIndex = Buffer.alloc(HEADER_LEN + 1);
  MAGIC.copy(badIndex, 0);
  badIndex.writeUInt16BE(0, 8);
  badIndex.writeUInt16BE(0, 10);
  badIndex.writeUInt32BE(10, 12);
  assert.equal(parseFragmentPacket(badIndex), null);
});
