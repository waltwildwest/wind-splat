# Reproducing the measurements

The [interactive demonstration](https://waltwildwest.github.io/wind-splat/) uses the [ordered koi sample](pond/koi.wsp). A second experiment refits the same subject to a grid to exercise WSP3 through WSP6. These datasets have different record sizes, point counts and sampling schedules. Compare storage within one table.

## Run both experiments

Build the [C++ tools](../README.md#build-and-run) in Release mode. From the repository root, with Python 3.9 or newer, run

```sh
python3 tools/measure.py build
```

There are no Python dependencies. The [driver](../tools/measure.py) creates its own temporary directory and removes it on exit. To retain the registered intermediates for GPU checks run

```sh
python3 tools/measure.py build --profile registered --out results
```

Use a new directory. Pass `--profile ordered` for only the browser dataset. Use the directory containing the compiled executables as the first argument, for example `build/Release` on a multi-configuration generator.

For every measured stream the driver checks the packet CRCs, unpacks the file, compares **every record byte in order** and checks the drawing count, tick positions, hold durations, forced cuts and camera values. The encoder may add keyframes. The counts below came from one little-endian Apple silicon Release build using Zstandard 1.5.7. Compiler math, the input, the encoder level and the Zstandard version can affect sizes. The tests check fidelity independently of size.

## Ordered 3D koi

[pond.cpp](../examples/pond.cpp) generates two swimming koi as 25,248 isotropic 3D Gaussians per drawing. There are 96 drawings in four seconds at 24 fps. The records contain position, scale, pigment, opacity and rotation. The viewer adds the water, camera, shadows and controls. None of these take space in the file.

| Variant | Bytes | Independent drawings |
|---|---:|---:|
| Raw records, 96 × 25,248 × 32 | 77,561,856 | 96 |
| WSP2 independent packets, level 16 | 11,940,948 | 96 |
| WSP2 group 12, level 16 | **9,704,009** | 8 |
| WSP2 group 12, level 4 generator preset | 10,416,978 | 8 |

The two level-16 files differ only in group size. Raw size counts input records. Stream sizes include the header, index and all compressed packets.

- **7.99×** is raw record bytes divided by the complete grouped stream.
- **18.73%** is the additional saving against independently compressed drawings at the same effort, calculated as `1 − 9,704,009 / 11,940,948`.
- The 40-byte header and 96 directory entries occupy 6,184 bytes. With the index loaded, a cold seek needs one key or a key and a delta. For example, the nineteenth drawing needs two packets totaling 227,299 bytes. A cached key avoids the first read. The chart uses one-based drawing numbers. The CLI takes zero-based ticks for this sample.
- Sorted records with coherent motion favor temporal compression. Reordering the same clouds, changing the fitter or cutting frequently can change the result substantially.

The [published file](pond/koi.wsp) is the grouped level-16 stream. Its SHA-256 is `9839d9b9f502f01bb45587f879813fb4ce158c538278bd44db6c098660b7718d`. With Node 22 or newer the following command compares the [browser reader](pond/reader.mjs) with the native decoder in shuffled order, one drawing at a time.

```sh
node tests/web.mjs build/wsp
```

The browser fetches the entire 9.70 MB file once. A worker checks the expected file, directory and packet checksums. It reconstructs ordered records from the byte planes using a cached key, then transfers a drawing to the main thread. WebGL draws the splats in approximate depth order. A software path is available when WebGL is disabled. The sample reader accepts this exact file only. Use the native library for other inputs. To serve the site locally, run `python3 -m http.server 8000 --bind 127.0.0.1 --directory docs` and open [localhost](http://127.0.0.1:8000/).

## Registered animation

[relief.cpp](../examples/relief.cpp) projects the koi onto a 768 × 480 grid. It fits adaptive footprints and fine contour splats with a depth estimate. It selects 48 poses over 96 ticks with repeating holds of one, two and three ticks. **Projection and resampling change the source.** The lossless test here begins at the resulting 1,888,648 registered 16-byte records, before compression.

| Stage at level 9 | Complete bytes | Change from previous stream |
|---|---:|---:|
| Raw registered input | 30,218,368 | — |
| WSP3, lattice and motion, group 4 | 6,651,792 | — |
| WSP4, context models and tracking | 6,416,900 | −234,892 |
| WSP5, tree and contour prediction | **6,117,109** | −299,791 |
| WSP6, interleaved tree decoding | 6,118,372 | +1,263 |

The raw-to-WSP6 compression ratio was **4.94×**. This run had 16 keys and 32 deltas. The WSP4 step tested several different improvements. Its pairwise-only candidate used 6,421,313 bytes, so carrying persistent matches beyond direct pairs accounted for 4,413 bytes of the saving. The WSP5 analysis considered 38,438 splits and 41,057 merges. These counts describe candidate footprints. No sample is removed.

The WSP6 stream trades a small amount of extra space on this example for a different decoding path. The test deliberately allows growth to exercise all 48 interleaved tree packets. Use `accelerate --no-growth` to reject larger outputs when storage is the constraint. Measure playback on your own hardware before selecting a variant.

To run the stages by hand, choose new output names and start in the repository root.

```sh
build/relief docs/pond/koi.wsp plates
build/wsp pack plates3.wsp --grid 768 480 --stride 16 --lattice --group 4 --motion --level 9 --timeline plates/timeline.tsv
build/wsp track plates3.wsp plates4.wsp --level 9
build/wsp tree plates4.wsp plates5.wsp --level 9
build/wsp accelerate plates5.wsp plates6.wsp --level 9
build/wsp verify plates6.wsp
build/wsp bench plates5.wsp
build/wsp bench plates6.wsp
```

### Check the GPU path

[Download the measured WSP6 stream](pond/registered.wsp) or [play it in Godot](Godot.md#registered-pond). The bundled file has SHA-256 `b1c3608bf7b0ce32a86f99a1cb9c2e7b9a11649376acd936468741e421138fbe`.

On a supported Mac, [build the optional reader](Metal.md#build-and-check) in `build-metal`. Compare both reconstruction routes to C++ and exercise 48 more seeks. Replace `docs/pond/registered.wsp` with `results/plates6.wsp` to check your own build.

```sh
build-metal/wsp-metal-check build-metal/reconstruct.metal docs/pond/registered.wsp 1 48 > comparison.csv
```

Both routes returned exactly the source bytes, timing, metadata and zero padding in the reference run. The GPU verifier can also time sustained throughput. Sequential decode speed, GPU throughput and on-time presentation in a game measure different work. The player still needs to schedule, upload, render and present its frames.
