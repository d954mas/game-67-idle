import { packChecksum } from "../../game_tools/ntpack_format.mjs";

const PACK_HEADER_SIZE = 12;
const ENTRY_SIZE = 20;

export function buildPack(assets) {
  const dataStart = PACK_HEADER_SIZE + assets.length * ENTRY_SIZE;
  let cursor = dataStart;
  const placed = assets.map((asset) => {
    if (asset.aliasOf != null) return asset;
    const at = cursor;
    cursor = Math.ceil((at + asset.data.length) / 4) * 4;
    return { ...asset, offset: at };
  });
  const total = cursor;
  const bytes = new Uint8Array(total);
  const view = new DataView(bytes.buffer);
  view.setUint32(0, 0x4b41504e, true);
  view.setUint16(8, 5, true);
  view.setUint16(10, placed.length, true);
  placed.forEach((asset, index) => {
    const source = asset.aliasOf != null ? placed[asset.aliasOf] : asset;
    const at = PACK_HEADER_SIZE + index * ENTRY_SIZE;
    view.setBigUint64(at, asset.id, true);
    view.setUint32(at + 8, source.offset, true);
    view.setUint32(at + 12, source.data.length, true);
    view.setUint16(at + 16, asset.aliasOf != null ? asset.aliasOf : index, true);
    view.setUint8(at + 18, asset.type);
    if (asset.aliasOf == null) bytes.set(asset.data, asset.offset);
  });
  view.setUint32(4, packChecksum(bytes), true);
  return bytes;
}
