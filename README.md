# WindSplat

**A lossless, seekable codec for animated Gaussian splats.** C++17 · MIT · Experimental v0.6.0

[**Play the demo**](https://waltwildwest.github.io/wind-splat/) · [Download Showa](https://waltwildwest.github.io/wind-splat/showa/showa.wsp) · [See a prediction](https://waltwildwest.github.io/wind-splat/#inside) · [How it works](docs/Inside.md) · [Measurements](docs/Measurements.md) · [Wire format](docs/Format.md) · [Godot](docs/Godot.md) · [Metal](docs/Metal.md)

[![The Showa butterfly koi swimming in a pool. Click to tilt the camera and relight the splats.](docs/showa/swim.webp)](https://waltwildwest.github.io/wind-splat/)

**39.04 MB of fitted splats → 7.81 MB, including the seek index.** The six-second swim contains 2,440,249 Gaussian records. WindSplat reconstructs every byte in order. Open the [player](https://waltwildwest.github.io/wind-splat/#compression) to verify all 48 drawings against their pre-encode fingerprints.

We built WindSplat to compress drawings whose splat counts and footprints change as the subject moves. The encoder predicts where a footprint belongs, what it looks like and when it may split or merge. It stores the corrections along with any information needed to repeat those predictions. The file format, prediction and playback code are here. Entropy coding uses rANS and Zstandard.

| Sample | Record bytes → full stream | Compression | Compared with its own SH0 PLY export |
|---|---:|---:|---:|
| [Showa, single-view relief](https://waltwildwest.github.io/wind-splat/) | 39.04 MB → 7.81 MB | **5.00×** | **17.50×** |
| [Procedural pair, full 3D](https://waltwildwest.github.io/wind-splat/?sample=pond) | 77.56 MB → 9.70 MB | **7.99×** | **13.99×** |

The last column starts with larger binary PLY exports of these two samples. A strict adapter rebuilt every exported byte after compression. Its input is limited to these particular layouts and representable values. [See the SPZ, SOG and raw float controls](docs/Measurements.md#ply-comparison) before generalizing these numbers to other scenes.

- **Seek directly.** Once the directory is loaded, read one keyframe and at most one delta to reach any drawing. A held pose occupies one packet regardless of duration.
- **Inspect the codec.** [Follow splat 28,672](docs/Inside.md#a-real-color-correction) through the actual C++ predictor. The web demo runs the WSP6 decoder in WebAssembly. It renders water, lighting and shadow locally.
- **Measure it.** Showa used 54.48% less storage than the smallest of [six Zstandard controls](docs/Measurements.md#zstandard-controls) on the same records. On the ordered 3D pair one whole-clip archive was smaller. It lacks a seek index.
- **Play it in engine.** Use the C++ reader or the [Godot example](docs/Godot.md#showa). On supported Macs the [optional Metal reader](docs/Metal.md) reconstructs registered WSP6 data into GPU surfaces.

Showa was fitted from a Kling 4.5 animation of an original keyframe. The fit gives the fish shallow depth for parallax and light. The [3D pair](examples/pond.cpp) is entirely procedural and supports a full orbit. Lossless compression starts with the splat records. [Turning a video into those records](docs/Inside.md#fit-a-shot-of-your-own) is a separate, lossy step.

## Build and run

Use a little-endian machine, a C++17 compiler, CMake 3.20+ and Zstandard development files. On Ubuntu install `build-essential cmake libzstd-dev`. On macOS install the command line developer tools and `brew install cmake zstd`. If needed, pass `-DCMAKE_PREFIX_PATH="$(brew --prefix zstd)"` at configure time.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
build/wsp info docs/showa/showa.wsp
build/wsp verify docs/showa/showa.wsp
build/wsp-compare docs/showa/showa.wsp 9 --whole
build/pond make pond.wsp
build/wsp info pond.wsp
build/wsp verify pond.wsp
build/wsp bench pond.wsp
```

This repository includes [Showa](docs/showa/showa.wsp), the [ordered 3D pair](docs/pond/koi.wsp) and a [second fit of the pair](docs/pond/registered.wsp) for testing the WSP6 path. Run `build/wsp bench docs/showa/showa.wsp` to time decoding on your machine.

The generator decodes every drawing and compares it against the original before reporting success. The preview renderer writes a sequence of PPM images. To make a silent movie with FFmpeg, run

```sh
build/pond render pond.wsp | ffmpeg -f image2pipe -vcodec ppm -framerate 24 -i pipe:0 \
  -c:v libx264 -crf 15 -pix_fmt yuv420p pond.mp4
```

You can also [open the interactive Godot viewer](docs/Godot.md), rotate the scene and inspect individual points.

## Encode your own shot

Supply one uncompressed binary file per drawing in playback order. The default is a flat sequence of 32-byte records, such as headerless .splat frames. Keep the same record index for the same point when practical. The codec preserves every bit, including point order. It accepts changing point counts. Resorting a cloud every frame can reduce temporal savings.

```sh
build/wsp pack shot.wsp --fps 24000/1001 --group 6 frames/*.splat
build/wsp extract shot.wsp 12 tick12.splat
build/wsp unpack shot.wsp decoded
build/wsp pack copy.wsp --fps 24000/1001 --group 6 --timeline decoded/timeline.tsv
```

Use zero-padded filenames so your shell sorts them correctly. The CLI opens local files. Pick new output names. Staging during `pack` requires hard links on the destination filesystem.

For unequal holds, write a plain text timeline with one row per drawing. Columns are start tick, duration in ticks, force keyframe (0 or 1), four optional camera values represented by numbers (use zero when unused), then a path relative to the timeline file. Spaces in paths are fine. Ticks must be contiguous.

```text
0 2 1 0 0 0 0 poses/start.splat
2 3 0 0 0 0 0 poses/slow step.splat
5 1 1 0 0 0 0 poses/new angle.splat
```

At 24 fps this plays a drawing on twos, one on threes, then one on ones. Extracting tick 3 gives the second drawing. Unpacking writes all chosen keyframes as cuts. Supply the original frame rate, grid and stride when repacking.

## How it works

- **Ordered records** use byte planes with adaptive spatial and temporal differences. The first six 32-bit words of wide records can also use modular finite differences up to order three. This captures smooth motion while preserving floating-point bits.
- **Registered records** use `--stride 16 --grid 1920 1080`. On compatible data the encoder reconstructs centers from tile addresses, predicts depth from local slopes, decorrelates RGB, then restores exact draw order with a stable sort and explicit tie corrections. Other layouts fall back to ordered bytes. See the [binary format](docs/Format.md).
- **Short dependencies** keep seeking predictable. A predictive packet always references one independent drawing. The encoder compares actual packet sizes and starts a new group when a delta saves too little. Set `--group 1` for fully independent packets.
- **Motion search** is opt-in via `--motion`. It tries 32 × 32 pixel blocks on registered inputs and includes the cost of the vector field in the decision. Different anchor choices can make the whole file larger. Measure with and without it.
- **Effort** ranges from `--level 1` to `--level 19`. The default is 9. Higher effort trades encoding time for possible storage savings. All settings are lossless.

## Moving camera-registered subjects

The optional WSP3 profile handles 16-byte drawings with a layer of multiscale splats and a second layer of fine contours. It works even when the fitter changes the number and ordering of points on every drawing. The sample koi use the separate 32-byte profile.

```sh
build/wsp pack shot.wsp --stride 16 --grid 1920 1080 --lattice --motion \
    --plan --group 4 --level 16 --tight --timeline shot.tsv
build/wsp verify shot.wsp
```

- `--lattice` predicts depth, orientation and paint from nearby splats. A separate contour lookup preserves the larger splats under fine edges. Common shape tuples share a small palette at each scale. Eligible drawings may use four interleaved rANS states for color residuals.
- `--motion` adds a search in 32 × 32 pixel tiles. Rare combinations of color and orientation suggest offsets. A local search tests those alongside stationary matches and nearby vectors. Each block can borrow color, orientation or slopes independently. New or uncovered areas can use spatial prediction. The decoder adds exact residuals without resampling.
- `--plan` chooses groups of up to four drawings. It compares complete compressed packets including the motion field, with a stationary alternative when motion search is on. It minimizes bytes within bounded windows of up to 16 eligible drawings. Cuts start a fresh window. This takes more time and encoder memory. Random access still reads at most two packets.
- `--tight` tries higher Zstandard levels on the selected packets and keeps only improvements. The reported independent-frame total is measured before this final sweep. For head-to-head comparisons omit this option on both sides.

Start with `--lattice --level 9` for previews. Measure `--group 1`, planned groups with fixed-position matches and planned groups with motion at the same level. Use the last two results to isolate the benefit of motion search. If your original frames are already quantized, the lossless guarantee begins at those records.

## Track splats across drawings

The optional offline optimizer starts with a WSP3 file made by `pack --stride 16 --lattice`. It keeps the original key schedule, hold lengths and every byte of every drawing. Use a new output filename. Pass a separate `--cut` with the absolute tick of each camera cut after the first shot. Each must already start a key drawing. For one continuous shot, omit the cuts.

```sh
build/wsp track shot.wsp tracked.wsp --level 16 --tight
build/wsp verify tracked.wsp
build/wsp bench tracked.wsp
```

1. Predict where an existing point may land using nearby block motion and its velocity scaled by the time between drawings. Match only within a layer and footprint size. Require a unique mutual best match among candidates. Ambiguous or missing points end their tracks. These are estimates for compression, with no guarantee of semantic identity.
2. Each surviving identity votes for a displacement back to its group's independent key. The optimizer tries the most popular offsets on 16- and 32-pixel grids. It also tests fresh matches directly against the key. Only the winning motion field and exact residuals go into the stream. No identity table or sequential tracking work is needed for playback.
3. WSP4 can also use previously decoded attributes to select entropy models for shape, depth, slopes, angle and color. Each drawing competes with the input packet including all side data. The output can tie the input size. Rebuild your reader for WSP4 before deploying the optimized file.

The CLI reports cumulative file sizes for the input, conditional entropy coding on existing fields, retiling without matches, fresh pairs and persistent tracking. **Subtract the last two sizes** to measure the extra benefit of history over direct matches. Frequent changes in the fitter's partition can make this gain small. The higher encoding cost is optional.

For analysis, set `TrackOptions::observe` to receive the drawing tick and a temporary vector in sorted spatial order for each lattice drawing. The high 32 bits of each ID give the birth drawing index, the low 32 bits its sorted site at birth. Coordinates are in sixteenths of a pixel. Age counts consecutive drawings, including the current one. Holds do not age a point. Regular keys refresh its anchor. Supplied cuts and non-lattice drawings clear the tracks. Copy anything you need before the callback returns.

## Predict splits and merges

An adaptive fitter can replace a large Gaussian with several smaller ones as the camera gets closer. A one-to-one identity ends there. WSP5's `tree` optimizer can still use the old footprint to predict which parts of the new footprint need subdivision. Start with the WSP4 output from `track`.

```sh
build/wsp tree tracked.wsp tree.wsp --level 16 --tight
build/wsp verify tree.wsp
build/wsp bench tree.wsp
```

The optimizer walks each 8 × 8 root down to the occupied 4 × 4, 2 × 2 and 1 × 1 cells. It codes split, merge, empty and repeated sites using nearby cells and, when useful, the motion-aligned independent key. It keeps fine contour pixels in a separate mask. A split or merge describes a change in **where samples are stored**. No samples are combined, discarded, or invented. Overlapping footprints, unsupported contour layouts and packets which would grow can keep their previous encoding. Three properties survive all modes — exact bytes, original hold times and at most two reads for a cold seek.

The CLI reports four cumulative sizes. The spatial stage tries the current tree alone. The temporal stage adds key-based prediction of the tree and contours. The final stage also tries richer attribute models. Every comparison includes complete packet costs. Split and merge counts cover tested pairs, including proposals that did not win. The optimizer currently tries tree coding on WSP4 lattice packets with context coding enabled. Passing an incompatible layout through the WSP4 stream can leave the entire size unchanged.

Keep the previous version available while testing your player. Trees trade more decoding work and a cached key map for smaller files. Benchmark your scene with its actual holds and page uploads. The playback queue lives in the [optional adapter](docs/Godot.md). Rebuild old adapters before switching to the new format.

## Accelerate playback

On Apple silicon, the [optional Metal reader](docs/Metal.md) can reconstruct a registered WSP6 stream directly into a ring of GPU surfaces. The file stays byte-for-byte identical. A macOS Godot Compatibility adapter can present those surfaces without reading full drawings back to the CPU. The normal reader stays available on all platforms.

The 0.6 reader accelerates existing WSP4 and WSP5 files directly. To also remove the serial range coder from eligible WSP5 tree packets, repack offline into WSP6.

```sh
build/wsp accelerate tree.wsp fast.wsp --level 16 --tight --no-growth
build/wsp verify fast.wsp
build/wsp bench tree.wsp
build/wsp bench fast.wsp
```

The packet traversal, camera data, drawing times, independent keys and painter order stay the same. Eight interleaved binary rANS states decode the footprint and contour decisions. The encoder also fits the attribute probabilities more closely to the drawing. This can pay for the new tree tables. The decoder uses four interleaved states for attributes, skips provably zero runs and writes records directly to their final draw order.

- `--no-growth` compares **whole files**. It discards the staged output if the new stream would be larger. Individual packets may grow. Without that switch the encoder favors eligible fast packets even if the file grows. In C++, compare `FastStats::output` with `FastStats::input` before deploying.
- A tree that cannot fit in the format limits retains its WSP5 coding. Other packet types pass through unchanged. A file with no eligible trees gains nothing from repacking. The 32-byte koi demo uses a different profile.
- `info` shows the largest unpadded page and the storage rate in decimal MB per minute over the stream’s own tick range. `bench` divides that duration, including holds, by the mean sequential decode time. Use the same release build, holds and renderer on both sides. The CLI benchmarks the decoder alone. A real player also has to schedule the workers, upload pages and render the scene. Budget memory for the queue, each decoder and the GPU separately. See [Godot](docs/Godot.md).

## Reproduce the sample measurement

Run `python3 tools/measure.py build --baselines --independent` from the repository root for all three samples. Use `--profile showa` to isolate the lead shot. The [measurements](docs/Measurements.md) cover the WSP3–6 stages, whole-clip controls, PLY exports and GPU checks.

To repeat only the ordered comparison by hand, use the `pond.wsp` produced above.


```sh
build/wsp unpack pond.wsp draws
build/wsp pack independent.wsp --group 1 --level 16 --timeline draws/timeline.tsv
build/wsp pack dense.wsp --group 12 --level 16 --timeline draws/timeline.tsv
build/wsp unpack dense.wsp recovered
diff -qr -x timeline.tsv draws recovered
```

| Koi sample, 96 drawings | Bytes |
|---|---:|
| Original 32-byte records | 77,561,856 |
| Independent packets, level 16 | 11,940,948 |
| Keyframes and deltas, level 16 | **9,704,009** |
| Keyframes and deltas, faster sample preset at level 4 | 10,416,978 |

One Apple silicon run with Zstandard 1.5.7. This synthetic sequence has stable ordering, repeated attributes and coherent motion. Its 7.99× ratio includes spatial coding. Temporal prediction alone saved 18.7% against independent packets at level 16. Compiler math and Zstandard versions may change sizes. The raw comparison excludes headers, and the stream sizes include the complete index. `bench` measures three sequential and three shuffled passes in one decoder, including integrity checks, with a warm file cache. Rendering and GPU upload are separate.

## Embed

Link the `windsplat` CMake target and include [the public header](include/windsplat/codec.hpp).

```cpp
#include <windsplat/codec.hpp>
windsplat::Decoder movie("pond.wsp");
auto i = movie.find(12);                 // time in absolute ticks
const auto& drawing = movie.decode(i);   // owned by movie
auto count = movie.index()[i].count;
```

Consume or copy the buffer before the next decode. Keep a decoder per thread. A new keyframe replaces the previous anchor. The implementation retains an anchor and a working drawing, packet and transform scratch, and the index. Registered transforms also retain sorted sites. WSP3 through WSP6 keep a sparse lookup for the current anchor. WSP6 reuses per-worker buffers sized for the largest lattice drawings in the validated index. The full shot stays on disk. `encode` takes a seekable, empty stream and a callback that supplies one drawing at a time. Check exceptions and close the output before opening a reader.

## Scope and status

The codec accepts **already fitted** 16- or 32-byte records. It preserves the input bytes, order and timing. It has no audio stream, image synthesis, pruning or lossy quantization. Camera-registered art has a limited viewing range. The separate matte example estimates visible depth. The optional benchmark adapter handles two specific PLY layouts. General PLY or SPZ import is outside the native CLI. Each drawing needs 1–1,048,576 points, with up to 1,000,000 drawings per stream. Start a new stream at a change of record width.

Use trusted local inputs and a current libzstd. CRCs detect accidental damage. They do not authenticate files. Use independent resource limits and isolation for untrusted uploads. The format can change before 1.0. Keep your original assets.

The code and samples are offered under the [MIT license](LICENSE). [Credits and third-party notices](NOTICE.md) cover the artwork, fonts, browser runtimes and libraries. All three sample files work offline with the native tools.
