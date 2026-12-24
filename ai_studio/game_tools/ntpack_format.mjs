/* NTPACK. Mirrors shared/include/nt_pack_format.h and the runtime manifest checks. */
const MAGIC = 0x4b41504e;
const VERSION = 5;
const HEADER = 12;
const ENTRY = 20;
const CHECKSUM_START = 8;

const P1 = 0x9e3779b185ebca87n;
const P2 = 0xc2b2ae3d27d4eb4fn;
const P3 = 0x165667b19e3779f9n;
const P4 = 0x85ebca77c2b2ae63n;
const P5 = 0x27d4eb2f165667c5n;
const u64 = (n) => BigInt.asUintN(64, n);
const rotl = (n, bits) => u64(n << bits) | (n >> (64n - bits));
const round = (acc, lane) => u64(rotl(u64(acc + lane * P2), 31n) * P1);

function viewOf(buffer) {
  return ArrayBuffer.isView(buffer)
    ? new DataView(buffer.buffer, buffer.byteOffset, buffer.byteLength)
    : new DataView(buffer);
}

// Low 32 bits of XXH64 with seed zero, covering every byte after the checksum field.
export function packChecksum(buffer) {
  const view = viewOf(buffer);
  const end = view.byteLength;
  let i = CHECKSUM_START;
  let h = P5;
  if (end - i >= 32) {
    let a = u64(P1 + P2), b = P2, c = 0n, d = u64(-P1);
    for (; i + 32 <= end; i += 32) {
      a = round(a, view.getBigUint64(i, true));
      b = round(b, view.getBigUint64(i + 8, true));
      c = round(c, view.getBigUint64(i + 16, true));
      d = round(d, view.getBigUint64(i + 24, true));
    }
    h = u64(rotl(a, 1n) + rotl(b, 7n) + rotl(c, 12n) + rotl(d, 18n));
    for (const lane of [a, b, c, d]) h = u64((h ^ round(0n, lane)) * P1 + P4);
  }
  h = u64(h + BigInt(end - CHECKSUM_START));
  for (; i + 8 <= end; i += 8) {
    h = u64(rotl(h ^ round(0n, view.getBigUint64(i, true)), 27n) * P1 + P4);
  }
  if (i + 4 <= end) {
    h = u64(rotl(h ^ u64(BigInt(view.getUint32(i, true)) * P1), 23n) * P2 + P3);
    i += 4;
  }
  for (; i < end; i++) h = u64(rotl(h ^ u64(BigInt(view.getUint8(i)) * P5), 11n) * P1);
  h = u64((h ^ (h >> 33n)) * P2);
  h = u64((h ^ (h >> 29n)) * P3);
  return Number(BigInt.asUintN(32, h ^ (h >> 32n)));
}

export function readPackIndex(buffer, { maxAssetCount = 0xffff } = {}) {
  const view = viewOf(buffer);
  if (view.byteLength < HEADER) throw new Error("pack file is smaller than the pack header");
  if (view.getUint32(0, true) !== MAGIC) throw new Error("not an ntpack file (bad magic)");
  const checksum = view.getUint32(4, true);
  if (packChecksum(view) !== checksum) throw new Error("pack checksum mismatch");
  const version = view.getUint16(8, true);
  if (version !== VERSION) throw new Error(`unsupported pack version ${version} (expected ${VERSION}); rebuild packs`);
  const count = view.getUint16(10, true);
  if (count > maxAssetCount) throw new Error("asset count exceeds limit");
  const dataStart = HEADER + count * ENTRY;
  if (dataStart > view.byteLength) throw new Error("asset entry table exceeds file size");
  const entries = [];
  for (let i = 0; i < count; i++) {
    const at = HEADER + i * ENTRY;
    const key = view.getBigUint64(at, true);
    const offset = view.getUint32(at + 8, true);
    const size = view.getUint32(at + 12, true);
    const ownerEntry = view.getUint16(at + 16, true);
    const type = view.getUint8(at + 18);
    if (!key || ownerEntry > i) throw new Error(`invalid asset identity or owner at entry ${i}`);
    if (type < 1 || type > 10) throw new Error(`unsupported asset type at entry ${i}`);
    if (offset < dataStart || offset % 4 || offset + size > view.byteLength) {
      throw new Error(`invalid asset range at entry ${i}`);
    }
    if (ownerEntry !== i) {
      const owner = entries[ownerEntry];
      if (owner.ownerEntry !== ownerEntry || owner.type !== type || owner.offset !== offset || owner.size !== size) {
        throw new Error(`invalid alias owner at entry ${i}`);
      }
    }
    entries.push({ key, offset, size, ownerEntry, type });
  }
  return { version, checksum, entries };
}
