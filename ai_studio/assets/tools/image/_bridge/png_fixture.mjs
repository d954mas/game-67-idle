// Dependency-free PNG encoder for tests: 8-bit RGB, or RGBA with {alpha: true}.
import { deflateSync } from "node:zlib";

const CRC_TABLE = (() => {
  const table = new Uint32Array(256);
  for (let n = 0; n < 256; n += 1) {
    let c = n;
    for (let k = 0; k < 8; k += 1) c = c & 1 ? 0xedb88320 ^ (c >>> 1) : c >>> 1;
    table[n] = c >>> 0;
  }
  return table;
})();

function crc32(buffer) {
  let c = 0xffffffff;
  for (let i = 0; i < buffer.length; i += 1) c = CRC_TABLE[(c ^ buffer[i]) & 0xff] ^ (c >>> 8);
  return (c ^ 0xffffffff) >>> 0;
}

function chunk(type, data) {
  const body = Buffer.concat([Buffer.from(type, "ascii"), data]);
  const length = Buffer.alloc(4);
  length.writeUInt32BE(data.length, 0);
  const crc = Buffer.alloc(4);
  crc.writeUInt32BE(crc32(body), 0);
  return Buffer.concat([length, body, crc]);
}

// pixel(x, y) => [r, g, b] (RGB) or [r, g, b, a] with {alpha: true} (RGBA)
export function encodePng(width, height, pixel, { alpha = false } = {}) {
  const signature = Buffer.from([137, 80, 78, 71, 13, 10, 26, 10]);
  const channels = alpha ? 4 : 3;
  const ihdr = Buffer.alloc(13);
  ihdr.writeUInt32BE(width, 0);
  ihdr.writeUInt32BE(height, 4);
  ihdr[8] = 8; // bit depth
  ihdr[9] = alpha ? 6 : 2; // color type: truecolor / truecolor+alpha
  const raw = Buffer.alloc(height * (1 + width * channels));
  let p = 0;
  for (let y = 0; y < height; y += 1) {
    raw[p] = 0; // filter type: none
    p += 1;
    for (let x = 0; x < width; x += 1) {
      const value = pixel(x, y);
      raw[p] = value[0];
      raw[p + 1] = value[1];
      raw[p + 2] = value[2];
      if (alpha) raw[p + 3] = value.length > 3 ? value[3] : 255;
      p += channels;
    }
  }
  const idat = deflateSync(raw);
  return Buffer.concat([
    signature,
    chunk("IHDR", ihdr),
    chunk("IDAT", idat),
    chunk("IEND", Buffer.alloc(0)),
  ]);
}

export function solidPng(width = 4, height = 3, color = [10, 20, 30]) {
  return encodePng(width, height, () => color);
}
