// Studio-side ntpack reader. Mirrors the engine's shared/include/nt_pack_format.h
// and nt_builder_dump's derived facts (texture format sniff, gzip
// size estimate, duplicate detection) without touching the engine.
import { gzipSync } from "node:zlib";
import { readPackIndex } from "../game_tools/ntpack_format.mjs";

// An atlas page is a texture payload under its own type.
const isTexture = (type) => type === 2 || type === 10;

const TEXTURE_MAGIC = 0x58455454; // "TTEX"
const TEXTURE_HEADER_SIZE = 28;
const BASIS_SIG = 0x4273; // 'sB'

export const ASSET_TYPE_NAMES = {
  1: "MESH",
  2: "TEXTURE",
  3: "SHADER",
  4: "BLOB",
  5: "FONT",
  6: "ATLAS",
  7: "SKELETON",
  8: "SKIN",
  9: "CLIP",
  10: "ATLAS_PAGE",
};

function textureFormatTag(view, offset, size) {
  if (size < TEXTURE_HEADER_SIZE || view.getUint32(offset, true) !== TEXTURE_MAGIC) return "TEX";
  const compression = view.getUint8(offset + 18);
  if (compression === 0) return "TEX|RAW";
  if (compression !== 1) return "TEX";
  const basisOffset = offset + TEXTURE_HEADER_SIZE;
  if (size < TEXTURE_HEADER_SIZE + 23 || view.getUint16(basisOffset, true) !== BASIS_SIG) return "TEX|BASIS";
  const mode = view.getUint8(basisOffset + 20);
  if (mode === 0) return "TEX|ETC1S";
  if (mode === 1) return "TEX|UASTC";
  return "TEX|BASIS";
}

export function textureInfo(view, offset, size) {
  if (size < TEXTURE_HEADER_SIZE || view.getUint32(offset, true) !== TEXTURE_MAGIC) return null;
  return {
    version: view.getUint16(offset + 4, true),
    format: view.getUint16(offset + 6, true),
    width: view.getUint32(offset + 8, true),
    height: view.getUint32(offset + 12, true),
    mipCount: view.getUint16(offset + 16, true),
    compression: view.getUint8(offset + 18),
    unsupported: view.getUint16(offset + 4, true) !== 3 || undefined,
  };
}

export function hashHex(value) {
  return value.toString(16).toUpperCase().padStart(16, "0");
}

// Generated asset-id headers pair each hash with its source path:
//   #define ASSET_X ((nt_hash64_t){0x...ULL}) /* assets/path.png */
export function parseNameHeader(text) {
  const names = new Map();
  const pattern = /\{0x([0-9A-Fa-f]+)ULL\}\)\s*\/\*\s*(.*?)\s*\*\//g;
  for (const match of String(text || "").matchAll(pattern)) {
    names.set(match[1].toUpperCase().padStart(16, "0"), match[2]);
  }
  return names;
}

const ATLAS_MAGIC = 0x534c5441; // "ATLS"
const ATLAS_HEADER_SIZE = 32;
const ATLAS_REGION_SIZE = 48;
const FONT_MAGIC = 0x544e4f46; // "FONT"
const FONT_HEADER_SIZE = 24;
const FONT_GLYPH_ENTRY_SIZE = 24;

export function atlasInfo(view, offset, size, names = new Map()) {
  if (size < ATLAS_HEADER_SIZE || view.getUint32(offset, true) !== ATLAS_MAGIC) return null;
  const header = {
    version: view.getUint16(offset + 4, true),
    regionCount: view.getUint16(offset + 6, true),
    pageCount: view.getUint16(offset + 8, true),
    vertexOffset: view.getUint32(offset + 12, true),
    totalVertexCount: view.getUint32(offset + 16, true),
    indexOffset: view.getUint32(offset + 20, true),
    totalIndexCount: view.getUint32(offset + 24, true),
  };
  if (header.version !== 9) return { ...header, unsupported: true, pages: [], regions: [], vertices: [] };
  header.inversePixelsPerUnit = view.getFloat32(offset + 28, true);
  const pages = [];
  let cursor = offset + ATLAS_HEADER_SIZE;
  for (let page = 0; page < header.pageCount; page += 1) {
    if (cursor + 8 > offset + size) break;
    const id = hashHex(view.getBigUint64(cursor, true));
    pages.push({ resourceId: id, name: names.get(id) || "" });
    cursor += 8;
  }
  const regions = [];
  for (let index = 0; index < header.regionCount; index += 1) {
    if (cursor + ATLAS_REGION_SIZE > offset + size) break;
    const nameHash = hashHex(view.getBigUint64(cursor, true));
    regions.push({
      name: names.get(nameHash) || `...${nameHash.slice(-12)}`,
      vertexStart: view.getUint32(cursor + 8, true),
      indexStart: view.getUint32(cursor + 12, true),
      originX: view.getFloat32(cursor + 16, true),
      originY: view.getFloat32(cursor + 20, true),
      sourceW: view.getUint16(cursor + 24, true),
      sourceH: view.getUint16(cursor + 26, true),
      trimX: view.getInt16(cursor + 28, true),
      trimY: view.getInt16(cursor + 30, true),
      vertexCount: view.getUint8(cursor + 32),
      indexCount: view.getUint8(cursor + 33),
      pageIndex: view.getUint8(cursor + 34),
      transform: view.getUint8(cursor + 35),
      slice9: [38, 40, 42, 44].map((at) => view.getUint16(cursor + at, true)),
    });
    cursor += ATLAS_REGION_SIZE;
  }
  const vertices = [];
  const vertexBase = offset + header.vertexOffset;
  const uvBase = vertexBase + header.totalVertexCount * 8;
  for (let index = 0; index < header.totalVertexCount; index += 1) {
    const at = vertexBase + index * 8;
    const uv = uvBase + index * 4;
    if (uv + 4 > offset + size) break;
    vertices.push({
      x: view.getFloat32(at, true),
      y: view.getFloat32(at + 4, true),
      u: view.getUint16(uv, true) / 65535,
      v: view.getUint16(uv + 2, true) / 65535,
    });
  }
  return { ...header, pages, regions, vertices };
}

// v5 contour decode: bitmask of on-curve flags, absolute first point, varlen
// deltas after it (0x80 sentinel switches one delta to int16).
function decodeGlyphContours(view, base, end) {
  if (base + 2 > end) return [];
  const contours = [];
  let cursor = base;
  const contourCount = view.getUint16(cursor, true);
  cursor += 2;
  for (let contour = 0; contour < contourCount; contour += 1) {
    if (cursor + 2 > end) break;
    const pointCount = view.getUint16(cursor, true);
    cursor += 2;
    // NT_FONT_MAX_POINTS_PER_CONTOUR guards against a corrupt count walking
    // past the buffer.
    if (pointCount > 4096) break;
    const maskBytes = (Math.ceil(pointCount / 8) + 1) & ~1;
    const maskAt = cursor;
    if (maskAt + maskBytes > end) break;
    cursor += maskBytes;
    const points = [];
    let x = 0;
    let y = 0;
    for (let point = 0; point < pointCount; point += 1) {
      if (point === 0) {
        if (cursor + 4 > end) return contours;
        x = view.getInt16(cursor, true);
        y = view.getInt16(cursor + 2, true);
        cursor += 4;
      } else {
        for (const axis of ["x", "y"]) {
          if (cursor + 1 > end) return contours;
          const head = view.getUint8(cursor);
          let delta;
          if (head === 0x80) {
            if (cursor + 3 > end) return contours;
            delta = view.getInt16(cursor + 1, true);
            cursor += 3;
          } else {
            delta = view.getInt8(cursor);
            cursor += 1;
          }
          if (axis === "x") x += delta;
          else y += delta;
        }
      }
      const maskByte = view.getUint8(maskAt + (point >> 3));
      points.push({ x, y, on: (maskByte >> (point & 7)) & 1 ? 1 : 0 });
    }
    contours.push(points);
  }
  return contours;
}

export function fontInfo(view, offset, size, options = {}) {
  if (size < FONT_HEADER_SIZE || view.getUint32(offset, true) !== FONT_MAGIC) return null;
  const header = {
    version: view.getUint16(offset + 4, true),
    glyphCount: view.getUint16(offset + 6, true),
    unitsPerEm: view.getUint16(offset + 8, true),
    ascent: view.getInt16(offset + 10, true),
    descent: view.getInt16(offset + 12, true),
    lineGap: view.getInt16(offset + 14, true),
  };
  if (header.version !== 5) return { ...header, unsupported: true, glyphs: [], charset: "" };
  const end = offset + size;
  const glyphs = [];
  const withContours = options.contours !== false;
  for (let index = 0; index < header.glyphCount; index += 1) {
    const at = offset + FONT_HEADER_SIZE + index * FONT_GLYPH_ENTRY_SIZE;
    if (at + FONT_GLYPH_ENTRY_SIZE > end) break;
    const glyph = {
      codepoint: view.getUint32(at, true),
      advance: view.getInt16(at + 8, true),
      bbox: [
        view.getInt16(at + 10, true),
        view.getInt16(at + 12, true),
        view.getInt16(at + 14, true),
        view.getInt16(at + 16, true),
      ],
      curveCount: view.getUint16(at + 18, true),
    };
    if (withContours) {
      const dataOffset = view.getUint32(at + 4, true);
      const kernCount = view.getUint16(at + 20, true);
      glyph.contours = decodeGlyphContours(view, offset + dataOffset + kernCount * 4, end);
    }
    glyphs.push(glyph);
  }
  const charset = glyphs
    .map((glyph) => glyph.codepoint)
    .filter((cp) => cp >= 0x20)
    .map((cp) => String.fromCodePoint(cp))
    .join("");
  return { ...header, glyphs, charset };
}

export function entryDetail(buffer, entry, names = new Map()) {
  const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  if (!entry || entry.offset + entry.size > bytes.length) return null;
  if (isTexture(entry.type)) return { kind: "texture", texture: textureInfo(view, entry.offset, entry.size) };
  if (entry.type === 6) return { kind: "atlas", atlas: atlasInfo(view, entry.offset, entry.size, names) };
  if (entry.type === 5) return { kind: "font", font: fontInfo(view, entry.offset, entry.size) };
  return { kind: "binary" };
}

export function parseNtpack(buffer, options = {}) {
  const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
  const { version, checksum, entries: manifest } = readPackIndex(bytes);
  const header = { version, checksum, assetCount: manifest.length };
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const names = options.names || new Map();
  const entries = manifest.map(({ key, offset, size, ownerEntry, type }, index) => {
    const resourceId = hashHex(key);
    const typeName = ASSET_TYPE_NAMES[type];
    return {
      index,
      resourceId,
      name: names.get(resourceId) || `...${resourceId.slice(-12)}`,
      named: names.has(resourceId),
      offset,
      size,
      ownerEntry,
      type,
      typeName,
      typeTag: isTexture(type) ? textureFormatTag(view, offset, size) : typeName,
    };
  });
  const byLocation = new Map();
  for (const entry of entries) {
    const key = `${entry.offset}:${entry.size}`;
    if (byLocation.has(key)) entry.dupOfIndex = byLocation.get(key);
    else byLocation.set(key, entry.index);
  }
  // gzip AFTER dedup, once per unique location, with a total budget: a crafted
  // pack whose entries all alias the whole file must not hang the server.
  if (options.gzip !== false) {
    const gzByLocation = new Map();
    let budget = 256 * 1024 * 1024;
    for (const entry of entries) {
      if (entry.size === 0) continue;
      const key = `${entry.offset}:${entry.size}`;
      if (!gzByLocation.has(key)) {
        if (entry.size > budget) {
          gzByLocation.set(key, null);
          continue;
        }
        budget -= entry.size;
        gzByLocation.set(key, gzipSync(bytes.subarray(entry.offset, entry.offset + entry.size)).length);
      }
      const gz = gzByLocation.get(key);
      if (gz != null) entry.gzBytes = gz;
      else entry.gzSkipped = true;
    }
  }
  const summary = {};
  for (const entry of entries) {
    const key = entry.typeName;
    const row = summary[key] || (summary[key] = { count: 0, bytes: 0, dupCount: 0 });
    row.count += 1;
    if (entry.dupOfIndex == null) row.bytes += entry.size;
    else row.dupCount += 1;
  }
  return {
    header,
    entries,
    summary,
    fileBytes: bytes.length,
  };
}
