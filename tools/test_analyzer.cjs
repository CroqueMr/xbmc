// SPDX-License-Identifier: GPL-2.0-or-later
const assert = require('node:assert/strict');
const {ciePoint, studioCieMatrix} = require('../system/cb1-studio/studio-analyzer.js');

const bt2020 = [.636958, .144617, .168881, .262700, .677998, .059302, 0, .028073, 1.060985];
const matrix = studioCieMatrix({rgbToXyz: bt2020});
assert.equal(studioCieMatrix({rgbToXyz: Array(9).fill(0)}), null);
assert.equal(ciePoint(0, matrix), null);
function check(code, x, y) {
  const point = ciePoint(code, matrix);
  assert.ok(Math.abs(point[0] - x) < .00001 && Math.abs(point[1] - y) < .00001);
}
for (const level of [1, 128, 512, 1023]) {
  check(level, .708, .292);
  check(level << 10, .170, .797);
  check(level << 20, .131, .046);
  check(level | level << 10 | level << 20, .3127, .329);
}
