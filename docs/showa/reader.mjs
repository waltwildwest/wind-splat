// SPDX-License-Identifier: MIT
// A tiny adapter around the native decoder. The demo accepts only this one
// stream, checks its fingerprint up front and copies records before a new seek.
import instantiate from "./player.mjs";
import {original} from "./original.mjs";

export const fingerprint = "e5ffecdfd92faf9488c13b82e5ce0b8b9b552263ca26cb2599dbbbc8d2b41f8d";
export const fileBytes = 7809602;
const hex = a => Array.from(a, b => b.toString(16).padStart(2, "0")).join("");
const hash = async a => hex(new Uint8Array(await crypto.subtle.digest("SHA-256", a)));

function check(ok, message) {
  if (!ok) throw Error(message);
}

export async function openShowa(buffer) {
  check(buffer.byteLength === fileBytes && await hash(buffer) === fingerprint,
        "Unexpected Showa sample. Check the file against this build.");
  const api = await instantiate();
  const error = () => api.UTF8ToString(api._wsp_error());
  api.FS.writeFile("/sample.wsp", new Uint8Array(buffer));
  const version = api._wsp_open();
  check(version === 6, error() || "Expected WSP6");
  const view = new DataView(buffer);
  const u = at => view.getUint32(at, true);
  check(u(4) === original.length && u(8) === 16 && u(12) === 24 && u(16) === 1 &&
        u(20) === 1280 && u(24) === 800, "Incorrect stream profile");
  let raw = 0, count = 0, ticks = 0;
  const entries = Array.from({length: u(4)}, (_, i) => {
    const p = 40 + 64 * i;
    const entry = {tick: u(p), hold: u(p+4), count: u(p+8), key: u(p+12),
                   offset: u(p+16), size: u(p+24), crc: u(p+32)};
    check(api._wsp_size(i) === entry.count * 16 && entry.tick === ticks, "Invalid index");
    raw += entry.count * 16;
    count = Math.max(count, entry.count);
    ticks += entry.hold;
    return entry;
  });
  function decode(i) {
    if (!Number.isInteger(i) || i < 0 || i >= entries.length) throw RangeError("Unknown drawing");
    const ptr = api._wsp_frame(i);
    if (!ptr) throw Error(error());
    const n = entries[i].count * 16;
    check(ptr + n <= api.HEAPU8.length, "Unexpected drawing length");
    return api.HEAPU8.slice(ptr, ptr + n);
  }
  function prediction(i) {
    if (!Number.isInteger(i) || i < 0 || i >= entries.length) throw RangeError("Unknown drawing");
    const ptr = api._wsp_prediction(i);
    if (!ptr) throw Error(error() || "This packet has no color guide");
    const n = entries[i].count * 4;
    check(ptr + n <= api.HEAPU8.length, "Unexpected predictor length");
    return api.HEAPU8.slice(ptr, ptr + n);
  }
  async function verify(progress = () => {}) {
    let bytes = 0;
    for (let i = 0; i < entries.length; i++) {
      const drawing = decode(i);
      check(await hash(drawing) === original[i], "Drawing " + (i+1) + " differs from the fitted data");
      bytes += drawing.byteLength;
      progress(i + 1, bytes);
    }
    return bytes;
  }
  function close() {
    api._wsp_close();
    api.FS.unlink("/sample.wsp");
  }
  return {entries, count, raw, ticks, fps: u(12)/u(16), decode, prediction, verify, close};
}
