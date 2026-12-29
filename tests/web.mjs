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
