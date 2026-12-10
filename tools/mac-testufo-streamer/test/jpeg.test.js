'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const { isJpeg, jpegInfo } = require('../lib/jpeg');

function sampleJpeg() {
  const sof = Buffer.alloc(2 + 17);
  sof.writeUInt16BE(0xffc0, 0);
  sof.writeUInt16BE(17, 2);       // segment length
  sof[4] = 8;                     // precision
  sof.writeUInt16BE(800, 5);      // height
  sof.writeUInt16BE(1280, 7);     // width
  sof[9] = 3;                     // components
  // 3 x (id, sampling, quant table)
  sof[10] = 1; sof[11] = 0x22; sof[12] = 0;
  sof[13] = 2; sof[14] = 0x11; sof[15] = 1;
  sof[16] = 3; sof[17] = 0x11; sof[18] = 1;

  return Buffer.concat([
    Buffer.from([0xff, 0xd8]),
    sof,
    Buffer.from([0xff, 0xd9])
  ]);
}

test('jpegInfo reads baseline SOF dimensions', () => {
  const jpeg = sampleJpeg();
  assert.equal(isJpeg(jpeg), true);
  assert.deepEqual(jpegInfo(jpeg), {
    width: 1280,
    height: 800,
    components: 3,
    progressive: false
  });
});

test('jpegInfo handles non-JPEG data', () => {
  assert.equal(jpegInfo(Buffer.from('not a jpeg')), null);
  assert.equal(isJpeg(Buffer.from('not a jpeg')), false);
});
