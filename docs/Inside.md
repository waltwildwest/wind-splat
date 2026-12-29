# Inside WindSplat

[Watch the swim](https://waltwildwest.github.io/wind-splat/) · [Inspect a prediction](https://waltwildwest.github.io/wind-splat/#inside) · [Run the measurements](Measurements.md) · [Read the wire format](Format.md)

A koi turns. The body stays almost white. The ink on the tail stretches. A whisker that covered three pixels now covers five. A video encoder can compare the same pixel in two images. Here the number of splats, their centers and the order in which we have to draw them can all change.

**WindSplat stores an animation of Gaussian records.** The encoder tries several ways to predict each drawing and pays for any instructions the decoder will need to reproduce it. A bad prediction costs more bytes. The decoder still recovers the exact record.

[![Showa rendered from the decoded WSP6 file. Open the interactive viewer.](showa/swim.webp)](https://waltwildwest.github.io/wind-splat/)

## What we built

The file layout, record transforms, footprint and motion predictors, selection of keyframes, coding contexts, exact order recovery and playback code live here. WindSplat uses established techniques including Morton ordering, range coding, rANS and the [Zstandard](https://github.com/facebook/zstd) library. The last step wraps each transformed drawing in its own Zstandard frame. The [Zstandard baselines](Measurements.md#zstandard-controls) range from simply compressing the bytes to [predicting from the same keyframes](Measurements.md#same-keyframes-and-seek-limit).

| Route | Input | What the encoder can rely on |
|---|---|---|
| WSP2 | Ordered 32-byte records, or opaque 16-byte records | Consecutive values and the same record index in a keyframe can be good predictors. |
| WSP3–6 | Camera-registered 16-byte records | Centers land on a known grid. A large footprint and several small ones can describe the same area on different drawings. |

The [3D pair](https://waltwildwest.github.io/wind-splat/?sample=pond) demonstrates the first route. Its procedural fish have backs, bellies and fins in 3D. **Showa** demonstrates the second. The shot has depth and reacts to light, but its camera can only tilt a little because the original image shows one side of the fish.

## Before compression

Showa started as an original painted-style keyframe animated in Kling 4.5 Preview. We sampled the silent picture on threes. At 24 ticks a second, drawings 1–48 cover 144 ticks, or six seconds. The first drawing is the start of the next loop, so we left the repeated endpoint out.

The [RGB fitter](../examples/matte.cpp) estimates the cyan background from an 8 × 8 corner. It looks for nearby foreground colors to estimate translucent edges, removes cyan spill, then uses distance from the silhouette to suggest a shallow curved surface. Gradients give the renderer a local slope. A coarse patch can cover a uniform scale. Near a whisker, the fitter subdivides until it reaches individual pixels. In the Showa preset a tapered end extends one tail lobe past the original frame edge in six poses per swim cycle.

These are artistic choices. Fitting, sample selection and quantization discard information. **The lossless boundary starts here**, with 2,440,249 fitted records in painter order. The public sample includes the resulting stream and [48 pre-encode fingerprints](showa/original.mjs). The source video and audio are outside this distribution.

### Fit a shot of your own

Feed the fitter a single subject on an even cyan background with an empty top-left corner. The example below assumes 24 fps, a 16:9 source and a width divisible by eight. It keeps every third frame. For footage at another rate, set the output tick rate and holds accordingly.

```sh
ffmpeg -nostdin -loglevel error -i clip.mp4 -map 0:v:0 -an \
  -vf 'select=not(mod(n\,3)),scale=1280:720:in_color_matrix=bt709:flags=lanczos,format=rgb24' \
  -fps_mode passthrough -f rawvideo - | build/wsp-matte 1280 720 3 plates
build/wsp pack shot3.wsp --grid 1280 720 --stride 16 --lattice --group 4 --motion \
  --level 9 --timeline plates/timeline.tsv
build/wsp track shot3.wsp shot4.wsp --level 9
build/wsp tree shot4.wsp shot5.wsp --level 9
build/wsp accelerate shot5.wsp shot6.wsp --level 9
build/wsp verify shot6.wsp
build/wsp unpack shot6.wsp restored
diff -qr -x timeline.tsv plates restored
```

Use fresh output paths and the grid dimensions printed by `wsp-matte`. For Showa we capped the FFmpeg output at 48 drawings with `-frames:v 48`, used the shot-specific `--showa` flag after `plates` and packed the resulting 1280 × 800 grid. Leave that flag off for your own material. To reproduce the codec results with the bundled data, run `python3 tools/measure.py build --profile showa --baselines --independent`.

## What one splat stores

| Byte offsets | Representation in the Showa sample |
|---|---|
| 0–3 | X and Y as two unsigned 16-bit values in sixteenths of a pixel |
| 4–5 | Unsigned depth used for order and parallax |
| 6–7 | Two local slopes, with 128 representing zero |
| 8–11 | Major and minor footprint, angle and thickness |
| 12–15 | Red, green, blue and opacity |

The 32-byte profile uses a different layout for the procedural pair. It carries XYZ and three scales as six floats, followed by color, opacity and a byte quaternion. The ordered encoder can take successive differences of the **integer bit patterns** of the first six words. Reversing the sums recovers even the low bits of each float without requiring the same floating-point arithmetic on two machines.

## Follow drawing 19

The [live inspector](https://waltwildwest.github.io/wind-splat/#inside) uses one-based drawing and splat numbers. The C++ API counts from zero.

1. **Find the drawing.** Tick 54 belongs to drawing 19. The directory says it lasts three ticks and uses drawing 17 as its key. After loading the 3,112-byte directory and header, a cold seek reads 169,236 bytes for the key and 168,207 for the delta. That is 337,443 bytes. Drawing 18 is unnecessary.
2. **Recover the sites.** A tree describes which parts of the registered grid are empty, covered by a regular footprint or divided into children. Small contour splats can occupy a second layer. Each recovered site gives access to earlier neighbors in the drawing and, where useful, a match in the key.
3. **Predict the attributes.** For this drawing 36,929 colors use spatial prediction, 4,818 use a keyframe match and 11,509 blend both. Shape, slope, angle, depth and opacity have their own choices. The decoder can use an earlier decoded value to select the distribution for the next one.
4. **Apply the corrections.** The predictor estimates the pigment. Entropy coding makes likely corrections cheap. The corrections recover the original values even where the keyframe has no good match.
5. **Restore order.** The spatial traversal is useful for compression. Alpha compositing needs the artist's order. A stable sort by group and depth, followed by explicit patches for exceptions, recovers that order exactly. The decoder checks the result against the stored CRC.

### A real color correction

Pick **drawing 19, splat 28,672** at (459.5, 253.5) on the capture grid. The predictor combines a nearby color with the matched keyframe. It expects RGB (195, 57, 26). The drawing needs (204, 59, 26).

| Operation | R − G | G | B − G |
|---|---:|---:|---:|
| Predicted channels | 138 | 57 | 225 |
| Signed correction | +7 | +2 | −2 |
| Restored channels | 145 | 59 | 223 |

All three channels wrap modulo 256. Adding the restored green to the first and last gives red 204 and blue 26. The wire stores entropy-coded symbols for the corrections. The example expresses them as small signed numbers for readability.

The inspector captures the [actual C++ prediction](../src/lattice.inc) just before the inverse transform, then gathers those colors into painter order. It reuses the recovered positions and shapes for the three views so you can isolate color. The gold view shows correction magnitude. Its brightness measures neither compressed byte cost nor visual error after decoding.

## What changes from one generation to the next

- **WSP3** exploits camera registration. The encoder tests block displacements and counts the cost of transmitting them. An address can imply an exact center. A local slope can suggest the next depth.
- **WSP4** tracks sites offline. A persistent match votes for motion back to the independent key. The decoder can jump straight to that key even when the encoder followed the same splat through many drawings. The tracker also tries fresh pairs and different block sizes.
- **WSP5** predicts the layout of the next tree. One large patch might become four small ones near a moving fin. Several small patches can also become one. Split and merge candidates help predict the footprint decisions. They never remove a record from the input.
- **WSP6** interleaves eight binary rANS states for eligible tree decisions and uses four states for attributes. This lets the CPU advance several independent states while earlier steps complete. Showa costs 12,641 extra bytes here. Use `--no-growth` if a larger file is unacceptable.

On Showa, going from independent WSP6 packets to a mix of keys and deltas saves **1.91%**. On the procedural pair the corresponding WSP2 saving is **18.73%**. The overall ratios include the effects of spatial structure, record layout and entropy coding. [The measurement tables](Measurements.md) report each comparison separately.

## From packets to the screen

The native player reads a 40-byte header and 64 bytes per drawing, then seeks directly to the required packets. Each decoder can reuse its current key. A held pose can stay on screen while the water and lighting change. Indexing limits dependencies to one key plus one delta. It does not impose a fixed byte or time budget per drawing.

| Player | Decode | Presentation |
|---|---|---|
| Browser, Showa | [C++ compiled to WebAssembly](../tools/browser.cpp) in a worker | WebGL draws Gaussian footprints with shallow parallax, light, water and a soft shadow. A software fallback supports devices without WebGL. |
| Browser, 3D pair | [JavaScript WSP2 reader](pond/reader.mjs) | A separate renderer supports orbiting the fish. |
| [Godot](Godot.md) | C++ workers and bounded prefetch | A MultiMesh reads a texture of records. The fish and its shadow share the same data. |
| [Optional Metal bridge](Metal.md) | CPU entropy decoding, GPU reconstruction, ordering, packing and verification | A ring of shared surfaces lets the macOS Compatibility renderer use the results without a full-frame CPU readback. |

Both web demos download the whole selected sample. The native library can read packets on demand. Browser code checks the expected file fingerprint before decoding. On Showa, **Verify 48 drawings** also compares every decoded drawing with its hash recorded before packing. The [web test](../tests/web.mjs) exercises shuffled seeks and the worked example above.

### Rebuild the browser decoder

Use Emscripten 4.0.23 with `emcc` and `em++` on your PATH, Python 3 and the [Zstandard 1.5.7 source](https://github.com/facebook/zstd/releases/tag/v1.5.7). From the repository root run

```sh
sh tools/web-build.sh /path/to/zstd-1.5.7
node tests/web.mjs build/wsp
python3 -m http.server 8000 --bind 127.0.0.1 --directory docs
```

Open [localhost](http://127.0.0.1:8000/). The web build enables `WINDSPLAT_INSPECT` to collect the optional pigment trace. Native playback builds omit this instrumentation. [Third-party notices](../NOTICE.md) list the runtime components.
