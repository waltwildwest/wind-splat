# Reproducing the measurements

[Play Showa](https://waltwildwest.github.io/wind-splat/) · [Read the worked example](Inside.md) · [Compare exported PLY, SPZ and SOG](#ply-comparison)

**Choose the starting representation first.** The lossless codec ratios below divide the bytes in the fitted records by the size of the full WindSplat file. Each file includes every packet, camera entry, hold, checksum and byte of the seek index. A drawing held for three ticks counts once on both sides. MB means 1,000,000 bytes.

| Public file | Drawings | Ticks at 24 Hz | Record bytes | Stream bytes | Ratio |
|---|---:|---:|---:|---:|---:|
| [Showa, fitted WSP6](showa/showa.wsp) | 48 | 144 | 39,043,984 | 7,809,602 | **5.00×** |
| [3D pair, ordered WSP2](pond/koi.wsp) | 96 | 96 | 77,561,856 | 9,704,009 | **7.99×** |
| [3D pair, refitted WSP6](pond/registered.wsp) | 48 | 96 | 30,218,368 | 6,118,372 | **4.94×** |

The [PLY experiment](#ply-comparison) measures a different input layout for the same two subjects. Fitting video into splats and projecting the 3D pair onto a grid both change the input. No ratio here compares a splat file with video.

## Run the checks

Build the [C++ tools](../README.md#build-and-run) in Release mode. Use Python 3.9 or newer and the directory containing the executables. On multi-configuration systems that might be `build/Release`.

```sh
python3 tools/measure.py build --profile showa --baselines --independent
python3 tools/measure.py build --profile ordered --baselines
python3 tools/measure.py build --profile registered --baselines
node tests/web.mjs build/wsp
```

The [native measurement driver](../tools/measure.py) uses only the Python standard library. With no profile it runs all three. Pass `--out results` to keep intermediates in a new directory. It verifies packet integrity, unpacks each variant, compares every record byte in order and checks counts, tick positions, hold durations, forced cuts and camera values. The encoder may add keyframes. The separate [browser test](../tests/web.mjs) uses Node 22 or newer.

One Apple silicon Release build with Zstandard 1.5.7 produced these counts. Compiler math, library versions, settings and input order can change sizes. The tests check fidelity independently of size.

## Showa

The [fitter](../examples/matte.cpp) produced **2,440,249 records** across 48 drawings ranging from 42,728 to 59,481 splats. Each record is 16 bytes. This six-second single-view shot has two similar tail cycles. We did not count the repeated endpoint or inflate the raw input by counting each hold three times. See [the fitting recipe](Inside.md#before-compression) for the source treatment.

The stream SHA-256 is `e5ffecdfd92faf9488c13b82e5ce0b8b9b552263ca26cb2599dbbbc8d2b41f8d`. The public driver starts from the decoded fitted records, checks them against [individual SHA-256 hashes recorded before packing](showa/original.mjs) and resets the forced cut list to drawing one. It then re-encodes from scratch. This reproduces the compression experiment without needing the original film.

| Encoder step, level 9 | Group of up to four | Every drawing independent |
|---|---:|---:|
| WSP3, lattice and motion search | 8,244,795 | 8,324,842 |
| WSP4, context models and tracks | 8,034,600 | 8,178,765 |
| WSP5, footprint trees | **7,796,961** | **7,951,195** |
| WSP6, interleaved tree decoding | 7,809,602 | 7,961,821 |

- WSP6 saves **80.00%** of the original record bytes. The unrounded ratio is 4.99948×. The header plus 48 directory entries cost 3,112 bytes.
- Comparing WSP6 to WSP6, grouping saved 152,219 bytes, or **1.91%**, on this swim. Most of the savings come from structure within each drawing. The shipped stream has 13 independent keys and 35 deltas. The independent control has 48 keys.
- The tracker found 962,206 links, with 478,398 continuations past two drawings. The longest track spanned 48 drawings. WSP4 with contexts alone used 8,087,853 bytes. Changing block sizes used 8,082,589, fresh pairs used 8,044,141 and persistent tracking used 8,034,600. The incremental saving from persistence was 9,541 bytes.
- WSP5 considered 107,200 splits and 106,581 merges. These are prediction candidates. All 2,440,249 records survive.
- WSP6 added 12,641 bytes, or 0.16%, to use the interleaved decoder on all 48 packets. The largest decoded drawing occupies 951,696 bytes before GPU row padding. `accelerate --no-growth` lets you reject a larger overall result.

### Zstandard controls

[The comparison tool](../tools/compare.cpp) decodes a published sample, runs the controls on those exact records and checks every result after decompression and inverse transformation.

```sh
build/wsp-compare docs/showa/showa.wsp 9 --whole
build/wsp-compare docs/pond/koi.wsp 16 --whole
build/wsp-compare docs/pond/registered.wsp 9 --whole
```

| Complete bytes | Showa, level 9 | 3D pair, level 16 | Refitted pair, level 9 |
|---|---:|---:|---:|
| Plain Zstd, per drawing | 25,497,518 | 21,589,307 | 18,259,767 |
| Shuffle + Zstd, per drawing | 18,144,956 | 18,909,628 | 15,275,845 |
| Delta + shuffle + Zstd, per drawing | 18,544,280 | 15,930,293 | 15,596,393 |
| Plain Zstd, whole clip | 24,582,783 | 19,736,888 | 17,620,737 |
| Shuffle + Zstd, whole clip | 17,157,441 | 12,468,821 | 14,457,075 |
| Delta + shuffle + Zstd, whole clip | 17,992,155 | **7,731,252** | 15,066,869 |
| WindSplat with timing and index | **7,809,602** | 9,704,009 | **6,118,372** |

Shuffle groups bytes at the same offset across records. Delta first subtracts the previous record byte at that offset, modulo 256. Per-drawing runs start each drawing afresh. The whole-clip runs concatenate all drawings first. All six controls get the layout, timing and record counts for free. The whole-clip results have no drawing index and can require decoding earlier data to seek. Omit `--whole` to use only the streaming controls. The whole mode limits its raw input to 256 MiB and needs extra space for scratch buffers.

WindSplat used **54.48% fewer bytes** than the smallest of these six controls on Showa and **57.68% fewer** on the refitted pair. On the ordered pair the whole-sequence delta and shuffle baseline was smaller than WindSplat. If minimum archive size matters more than random access, try that baseline too.

### Same keyframes and seek limit

Add `--temporal` to `wsp-compare`. This is a separate control. Give a simple compressor the same group boundaries and independent keys as the measured WindSplat file. For each delta, pair each byte with the byte at the same record index and offset in its key. Use zero if the drawing grew beyond the key. Compute the byte difference modulo 256 or XOR, shuffle the residuals into byte planes, and apply Zstandard. Check the inverse against the original bytes. Each drawing needs at most its key and one delta.

| Complete bytes | Showa | 3D pair | Refitted pair |
|---|---:|---:|---:|
| Difference from key, shuffled keys | 19,973,751 | 14,678,357 | 17,063,504 |
| XOR with key, shuffled keys | 19,780,494 | 17,243,723 | 16,932,192 |
| Best of three independent methods per drawing | 18,144,956 | 15,930,293 | 15,275,845 |
| Best of all five per drawing | 18,144,956 | 14,430,908 | 15,275,845 |
| WindSplat, including the index | **7,809,602** | **9,704,009** | **6,118,372** |

The adaptive control can choose the smallest of plain, shuffled, adjacent-delta shuffled and the two key-based methods for each drawing. It gets the choice and index for free. It preferred a key residual on all 88 eligible drawings in the ordered pair. On the changing fitted grids it chose one on zero of 35 and zero of 32. A particular array offset can refer to a different splat after the tail moves. This is one reason to search spatially for a match. WindSplat used 56.96% fewer bytes on Showa and 32.76% fewer on the ordered pair relative to this adaptive control. These gains include the whole codec.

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

When you select the 3D pair the browser fetches the entire 9.70 MB file. A worker checks the expected file, directory and packet checksums. It reconstructs ordered records from the byte planes using a cached key, then transfers a drawing to the main thread. WebGL draws the splats in approximate depth order. A software path is available when WebGL is disabled. The sample reader accepts this exact file only. Use the native library for other inputs. To serve the site locally, run `python3 -m http.server 8000 --bind 127.0.0.1 --directory docs` and open [localhost](http://127.0.0.1:8000/).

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

## PLY comparison

**How much space would these same drawings occupy as ordinary Gaussian PLY, SPZ or SOG files?** We exported each drawing once, ran two external encoders on those exports, and tried two ways of preserving the PLY bytes through WindSplat. Only the measurements in this section start with PLY.

These are [degree-zero Gaussian PLY](https://developer.playcanvas.com/user-manual/gaussian-splatting/formats/ply/) files derived from our own records. They have no view-dependent color, no placeholder normals and no zero-filled higher spherical harmonics. This is a favorable test for a codec built around those records. A learned scene containing arbitrary float attributes and higher-order harmonics can behave very differently.

| Input or method | Showa, 48 files in | PLY ÷ output | 3D pair, 96 files in | PLY ÷ output |
|---|---:|---:|---:|---:|
| Binary PLY including headers | 136,671,272 B | 1.00× | 135,767,904 B | 1.00× |
| WSP2 on raw float bits | 56,886,481 B | 2.40× | 12,430,670 B | 10.92× |
| SPZ, input order | 21,241,433 B | 6.43× | 14,208,924 B | 9.56× |
| SPZ, Morton order | 19,658,926 B | 6.95× | 15,896,482 B | 8.54× |
| SOG | 17,536,116 B | 7.79× | 15,761,563 B | 8.61× |
| WindSplat with exact sample adapter | **7,809,602 B** | **17.50×** | **9,703,996 B** | **13.99×** |

The final row reproduces the exported PLY byte for byte on both samples. The two phases on Showa are 136.67 MB of PLY to 39.04 MB of compact records (about 3.5×), then 39.04 MB to 7.81 MB (5.00×). The 3D pair uses 32 bytes per compact record, giving a smaller layout advantage of about 1.75×. We offer these results as **sample storage costs**, with the following limits.

- **Representable values.** The adapter knows our grid, color mapping and orientation convention. It reads only the PLY bytes and the profile name, maps them back to compact records and verifies that exporting again yields the exact input. It rejects other headers and unrepresentable values. The code and fixed conversion rules are shared between files. Neither conversion needs the original packed records as a side channel.
- **Order and timing.** Each static format stores one file per drawing. We sum the complete file sizes, with no charge for recreating the timeline. SPZ gets both the original point order and a separate locality-friendly permutation with no charge for restoring draw order. Both WindSplat paths include indexing and holds and may predict across drawings. For scale, independent WSP6 packets already bring the Showa records to 7,961,821 bytes. The cost of transferring a player is excluded for all formats.
- **Precision.** [SPZ](https://github.com/nianticlabs/spz) and [SOG](https://developer.playcanvas.com/user-manual/gaussian-splatting/formats/sog/) use quantization. We decoded every output and checked the vertex count. We did not compare image quality, rendering speed or equivalence of the quantized values. The two WindSplat tests compare all PLY header and payload bytes and check duration and tick positions after decoding.
- **Float control.** To see the effect of the compact layout, we also kept every 32-bit field as opaque bits. The test groups positions and log scales into one array of 32-byte records (eight zero padding bytes per record), and the other eight fields into another. The original PLY header and lengths also go into the packet. WSP2 compresses both arrays in one drawing. We count the actual PLY bytes as the input and charge for any compressed padding. This control has no sample-specific conversion.
- **Portability.** Both exports use floating-point calculations, including logarithms and trigonometry. Exactness is checked within the same build and math environment. Re-exporting on a different math library can change a low bit. The codec itself decodes compact records losslessly with integer arithmetic. On the 3D pair, float log scale can have more than one linear-scale preimage. Reconstructing a valid preimage produced a stream 13 bytes smaller than the published 9,704,009-byte file. The exported PLY still matched exactly.

### Run the PLY experiment

Use [the benchmark script](../tools/ply_bench.py) with Python and NumPy. It never downloads dependencies or sends the samples anywhere. It needs space for uncompressed temporary records. To run only the WindSplat paths, use

```sh
python3 -m venv build/ply-env
build/ply-env/bin/python -m pip install 'numpy>=1.26,<3'
build/ply-env/bin/python tools/ply_bench.py build --repack
```

The external comparison used [Niantic SPZ release v3.0.0](https://github.com/nianticlabs/spz/releases/tag/v3.0.0) with the default v4 writer, Zstandard 1.5.7, and [PlayCanvas splat-transform 3.13.1](https://github.com/playcanvas/splat-transform/releases/tag/v3.13.1) with its default SOG v3 writer on CPU. Use Node 22 or newer and the SPZ project's build prerequisites. To add those columns from the repository root, run

```sh
git clone --depth 1 --branch v3.0.0 https://github.com/nianticlabs/spz.git build/spz-src
cmake -S build/spz-src -B build/spz -DCMAKE_BUILD_TYPE=Release -DSPZ_BUILD_TOOLS=ON
cmake --build build/spz --parallel 2
npm install --prefix build/sog --ignore-scripts --no-audit --no-fund @playcanvas/splat-transform@3.13.1
build/ply-env/bin/python tools/ply_bench.py build --repack --spz build/spz \
  --sog build/sog/node_modules/.bin/splat-transform
```

Pass `--profile showa` or `--profile ordered` for one sequence. Use `--limit 2` for a quick smoke test. The harness uses the vendor CLI tools, including `spz_to_ply` for each SPZ file and `splat-transform --gpu cpu --max-workers 0` in both directions for SOG. The SPZ reorder interleaves 10 bits per axis over that drawing's bounding box and uses a stable sort.

### What is in the exports

Every binary little-endian vertex contains **14 float32 values**, or 56 bytes. These include XYZ, three logarithmic scales, a WXYZ quaternion, opacity in logit space and three DC coefficients. Each of these files has a 361-byte ASCII header. The procedural pair uses its original positions and identity orientation. For Showa, 512 image pixels correspond to one scene unit. Relief depth follows the renderer's shallow parallax scale. Two slopes set the local normal and the ellipse angle sets the remaining rotation. The script uses the underlying pigment and opacity before lighting and display effects.

Concatenating the complete input PLY files in playback order gave these SHA-256 values in the reference run.

| Source | Digest |
|---|---|
| Showa | `333be552b145c86f384c11b74f3d3cf498be797e011adb26950134487e9e44b1` |
| 3D pair | `08e2a179faa3e83a942cd2b675db525d3ccceef4de4b22aa8f098d65e518fe25` |

For a first independent evaluation, supply previously unseen fitted records to the [native codec](../README.md#encode-your-own-shot) and measure real byte counts, seeks and rendering on your target device. The PLY adapter only accepts these specific export conventions.

### How to read these comparisons

[PlayCanvas describes SOG as a delivery format and SPZ as compressed interchange](https://developer.playcanvas.com/user-manual/gaussian-splatting/formats/). Both appeared alongside other approaches at the [Metaverse Standards Forum's compression event](https://metaverse-standards.org/event/3dgs-town-hall/). They give developers useful baselines for the cost of saving separate drawings.

Dynamic compression has additional objectives. [4DGC](https://mediax-sjtu.github.io/4dgc/) optimizes motion and quality at different bitrates for free-viewpoint video. [D-FCGS++](https://arxiv.org/abs/2612.04449) addresses tracked sequences with consistent point counts and indexing. [Work on estimator-agnostic compression](https://arxiv.org/abs/2609.25633) investigates how much simple grouping can exploit temporal coherence even without a motion model.

We have not benchmarked those systems here. A broader study would need independent scenes, comparable view ranges, quality or exactness targets, decode latency and random-access measurements on the same hardware.
