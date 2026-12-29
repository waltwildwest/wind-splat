// SPDX-License-Identifier: MIT
// node tests/web.mjs [path/to/wsp]
// Compare the JavaScript sample reader with every packet CRC and, if supplied,
// the native decoder. Exercise cold starts, changes of key, and shuffled seeks.
import assert from "node:assert/strict";
import {spawnSync} from "node:child_process";
import {mkdtempSync, readFileSync, rmSync} from "node:fs";
import {tmpdir} from "node:os";
import {join} from "node:path";
import {fileURLToPath} from "node:url";
import {openPond} from "../docs/pond/reader.mjs";

// The icon sprite and controls share a document. Duplicate IDs can silently
// wire an interaction to a <symbol> rather than the corresponding button.
const page = readFileSync(new URL("../docs/index.html", import.meta.url), "utf8");
const ids = [...page.matchAll(/\sid="([^"]+)"/g)].map(m => m[1]);
const unique = new Set(ids);
assert.equal(unique.size, ids.length, "duplicate ID in the player");
for (const [,id] of page.matchAll(/\shref="#([^"]+)"/g)) {
  assert.ok(unique.has(id), "missing page anchor #" + id);
}

const path = fileURLToPath(new URL("../docs/pond/koi.wsp", import.meta.url));
const bytes = new Uint8Array(readFileSync(path));
const pond = await openPond(bytes.buffer);
assert.equal(pond.raw, 77561856);
assert.equal(pond.count, 25248);
assert.equal(pond.fps, 24);
assert.equal(pond.entries.length, 96);
assert.equal(pond.entries.filter((e, i) => e.key === i).length, 8);
const tmp = mkdtempSync(join(tmpdir(), "pond-check-"));
try {
  const native = process.argv[2], dir = join(tmp, "drawings");
  if (native) {
    const r = spawnSync(native, ["unpack", path, dir], {stdio: "inherit"});
    assert.equal(r.status, 0);
  }
  for (let step = 0; step < pond.entries.length; step++) {
    const i = (step * 37 + 95) % pond.entries.length;
    const d = pond.decode(i);
    assert.equal(d.length, 807936);
    if (native) {
      const gold = readFileSync(join(dir, String(i).padStart(7, "0") + ".splat"));
      assert.ok(gold.equals(d), "native mismatch at " + i);
    }
  }
  assert.throws(() => pond.decode(96));
  assert.throws(() => pond.decode(-1));
  bytes[80000] ^= 1;
  await assert.rejects(() => openPond(bytes.buffer));
  console.log("PASS 96 shuffled drawings" + (native ? " against C++" : ""));
} finally {
  rmSync(tmp, {recursive: true, force: true});
}

const {openShowa, fileBytes} = await import("../docs/showa/reader.mjs");
const showaPath = fileURLToPath(new URL("../docs/showa/showa.wsp", import.meta.url));
const file = new Uint8Array(readFileSync(showaPath));
const sample = await openShowa(file.buffer);
assert.equal(file.byteLength, fileBytes);
assert.equal(sample.raw, 39043984);
assert.equal(sample.fps, 24);
assert.equal(sample.ticks, 144);
assert.equal(sample.entries.filter((e, i) => e.key === i).length, 13);
assert.equal(sample.entries.length, 48);
assert.equal(sample.entries.reduce((a, e) => a+e.count, 0), 2440249);
const scratch = mkdtempSync(join(tmpdir(), "showa-check-"));
try {
  const native = process.argv[2], dir = join(scratch, "raw");
  if (native) {
    const r = spawnSync(native, ["unpack", showaPath, dir], {stdio:"inherit"});
    assert.equal(r.status, 0);
  }
  const kept = sample.decode(5);
  // The public example counts from 1. Code indices count from 0.
  const i = 18, point = 28671, e = sample.entries[i];
  assert.equal(e.tick, 54);
  assert.equal(e.key, 16);
  assert.equal(e.size + sample.entries[e.key].size, 337443);
  const guide = sample.prediction(i), restored = sample.decode(i);
  const counts = [0,0,0];
  assert.equal(guide.length, e.count * 4);
  for (let j = 3; j < guide.length; j += 4) counts[guide[j]]++;
  assert.deepEqual(counts, [36929,4818,11509]);
  assert.deepEqual([...guide.slice(point*4, point*4 + 4)], [195,57,26,2]);
  assert.deepEqual([...restored.slice(point*16 + 12, point*16 + 16)], [204,59,26,255]);
  assert.ok(sample.prediction(e.key).every((b,j) => j%4 !== 3 || b === 0));
  assert.throws(() => sample.prediction(-1));
  assert.throws(() => sample.prediction(48));
  assert.throws(() => sample.prediction(0.5));
  // Every drawing, shuffled. Repeated re-anchoring also tests WASM heap growth.
  for (let j = 0; j < sample.entries.length; j++) {
    const i = (17 * j + 47) % 48, e = sample.entries[i];
    const output = sample.decode(i);
    assert.equal(e.tick, 3*i);
    assert.equal(e.hold, 3);
    assert.ok(e.key <= i && i-e.key < 4 && sample.entries[e.key].key === e.key);
    assert.equal(output.byteLength, e.count * 16);
    if (native) {
      const gold = readFileSync(join(dir, String(i).padStart(7, "0") + ".raw"));
      assert.ok(gold.equals(output), "WASM/native mismatch at " + i);
    }
  }
  assert.deepEqual(sample.decode(5), kept);
  let checks = 0, sum = 0;
  const n = await sample.verify((i, bytes) => {
    assert.equal(i, ++checks);
    sum += 16 * sample.entries[i-1].count;
    assert.equal(bytes, sum);
  });
  assert.equal(checks, 48);
  assert.equal(n, sample.raw);
  for (const i of [-1, 48, 1.2, Infinity]) assert.throws(() => sample.decode(i));
  file[90000] ^= 8;
  await assert.rejects(() => openShowa(file.buffer));
  await assert.rejects(() => openShowa(file.buffer.slice(0, 7)));
  console.log("PASS 48 Showa drawings, pre-encode hashes" + (native ? " and C++ equality" : ""));
} finally {
  sample.close();
  rmSync(scratch, {recursive: true, force: true});
}
