// SPDX-License-Identifier: MIT
// Small WSP2 reader for the bundled, fixed-size koi stream. See Format.md.
// This demo intentionally has no file picker or untrusted URL parameter.
import {decompress} from "../vendor/fzstd.mjs";

export const digest = "9839d9b9f502f01bb45587f879813fb4ce158c538278bd44db6c098660b7718d";
const count = 25248, stride = 32, frames = 96, indexSize = 40 + 64 * frames;
const table = Uint32Array.from({length: 256}, (_, i) => {
  for (let b = 0; b < 8; b++) i = (i >>> 1) ^ ((i & 1) * 0xedb88320);
  return i >>> 0;
});
function crc(bytes) {
  let c = -1;
  for (let i = 0; i < bytes.length; i++) c = (c >>> 8) ^ table[(bytes[i] ^ c) & 255];
  return ~c >>> 0;
}
function check(value, message) {
  if (!value) throw new Error(message);
}

export async function openPond(buffer) {
  check(buffer.byteLength === 9704009, "Unexpected pond length");
  const hash = new Uint8Array(await crypto.subtle.digest("SHA-256", buffer));
  const hex = Array.from(hash, x => x.toString(16).padStart(2, "0")).join("");
  check(hex === digest, "The sample differs from this build");
  const bytes = new Uint8Array(buffer);
  const view = new DataView(buffer);
  const word = p => view.getUint32(p, true);
  const dir = bytes.slice(0, indexSize);
  dir.fill(0, 36, 40);
  check(word(36) === crc(dir) && word(0) === 0x32505357 &&
        word(4) === frames && word(8) === stride && word(12) === 24 && word(16) === 1 &&
        word(28) === 12 && word(32) === 0, "Invalid WSP2 directory");

  let end = indexSize, anchor = -1;
  const entries = Array.from({length: frames}, (_, i) => {
    const p = 40 + i * 64;
    const key = word(p + 12), offset = word(p + 16), size = word(p + 24);
    if (key === i) anchor = i;
    check(key === anchor && i - key < 12 && word(p) === i && word(p + 4) === 1 &&
          word(p + 8) === count && word(p + 20) === 0 && offset === end && size > 0 &&
          word(p + 28) === count * stride + 12 && !word(p + 40) && !word(p + 44),
          "Unexpected koi packet");
    end += size;
    return {key, offset, size, decodedCRC: word(p + 32), packetCRC: word(p + 36)};
  });
  check(end === bytes.length, "Unexpected packet boundary");

  // Inverse ordered transform. Each group depends only on its first drawing.
  function restore(i, ref) {
    const e = entries[i];
    const packet = bytes.subarray(e.offset, e.offset + e.size);
    check(crc(packet) === e.packetCRC, "Bad packet checksum");
    const plain = decompress(packet, new Uint8Array(stride * count + 12));
    const meta = new DataView(plain.buffer, plain.byteOffset, plain.byteLength);
    const spatial = meta.getUint32(0, true), temporal = meta.getUint32(4, true);
    const modes = meta.getUint32(8 + stride * count, true);
    const dest = new Uint8Array(stride * count);
    const u32 = new Uint32Array(dest.buffer);
    const ref32 = ref && new Uint32Array(ref.buffer);
    check((temporal !== 0) === !!ref, "Unexpected reference");
    for (let k = 0; k < stride; k++) {
      const pos = 8 + count * k;
      const mode = k < 24 ? (modes >>> k) & 15 : 0;
      if ((k & 3) === 0 && mode) {
        check(mode <= 7 && (!(mode & 4) || ref), "Bad prediction mode");
        // Word prediction works on raw float bits, with wrap at 32 bits.
        let a = 0, b = 0, c = 0;
        const order = mode & 3;
        for (let j = 0, out = k / 4; j < count; j++, out += 8) {
          const at = pos + j;
          let w = plain[at] | (plain[at + count] << 8) |
              (plain[at + 2 * count] << 16) | (plain[at + 3 * count] << 24);
          if (order >= 1) w = a = (a + w) | 0;
          if (order >= 2) w = b = (b + w) | 0;
          if (order >= 3) w = c = (c + w) | 0;
          u32[out] = (mode & 4) ? w + ref32[out] : w;
        }
        k += 3;
      } else {
        const scan = (spatial >>> k) & 1, add = (temporal >>> k) & 1;
        let sum = 0;
        for (let j = 0, out = k; j < count; j++, out += stride) {
          sum = (scan ? sum : 0) + plain[pos + j];
          dest[out] = sum + (add ? ref[out] : 0);
        }
      }
    }
    check(crc(dest) === e.decodedCRC, "Bad drawing checksum");
    return dest;
  }

  let cached = -1, source;
  function decode(i) {
    check(Number.isInteger(i) && i >= 0 && i < frames, "Invalid drawing");
    const {key} = entries[i];
    if (key !== cached) {
      source = restore(key, null);
      cached = key;
    }
    // Give the worker a transferable buffer even on cache hits.
    return key === i ? source.slice() : restore(i, source);
  }
  return {entries, decode, count, fps: word(12), raw: frames * count * stride};
}
