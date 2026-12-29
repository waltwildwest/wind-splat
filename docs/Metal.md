# WSP6 on Metal

An optional hybrid reader for macOS on Apple silicon. It takes an existing **16-byte, all-lattice WSP6** stream. No repacking, side file, quantization or point removal is involved. The CPU reader is still the default and supports more formats. The 32-byte koi use WSP2 and go through the normal reader.

## Build and check

Use a Mac with a working Metal device, the macOS SDK, CMake, C++17 and Zstandard. The shaders compile at runtime. Pass the supplied, trusted Metal source file to the decoder. Set `CMAKE_PREFIX_PATH` to the Zstandard installation prefix if needed.

```sh
cmake -S . -B build-metal -DCMAKE_BUILD_TYPE=Release -DWINDSPLAT_METAL=ON
cmake --build build-metal --parallel 2
ctest --test-dir build-metal --output-on-failure
cd build-metal
./roundtrip --save-wsp6 fixture.wsp
./wsp-metal-check reconstruct.metal fixture.wsp 3 20
./wsp-metal-check reconstruct.metal fixture.wsp --throughput 6 > throughput.csv
```

A 48-drawing [registered sample](pond/registered.wsp) exercises motion and contours. From `build-metal`, run `./wsp-metal-check reconstruct.metal ../docs/pond/registered.wsp 1 48`. You can [regenerate the data](Measurements.md#registered-animation) or [run it in Godot](Godot.md#registered-pond).

For the fitted Showa swim run `./wsp-metal-check reconstruct.metal ../docs/showa/showa.wsp 1 48` from the same directory. This compares all drawings and another 48 seeks. The [Godot test](Godot.md#compare-the-two-paths) checks the rendered result.

The optional fixture is a small six-drawing synthetic test with variable holds and a cut. Use a new filename. It exercises the real tree, prediction and entropy paths. For performance work supply your own full-size input. No production art is required to run the tests.

`wsp-metal-check` takes the shader, stream, pass count and optional seek count. It rotates the three methods through each position across three passes. `cpu` is the regular decoder. `sort` also uses Metal but predicts depth on the host. `scan` uses Metal for depth and sorting. Redirect stdout to get a CSV file. Diagnostics and the final count go to stderr. The verifier compares records, padding, frame indices, holds and camera values. Additional random seeks exercise key dependencies. Comparisons and readbacks happen outside the timers.

The table separates the calling thread's CPU cost, whole process CPU, elapsed time and GPU execution. The verifier deliberately waits after every drawing. A real player can overlap the next packet with the preceding dispatch. Measure a complete scheduled sequence as well. GPU work can compete with the rest of the scene.

### Measure sustained throughput

Use `--throughput` with a multiple of six passes from 6 to 96. This mode first checks the complete pipelined output against the current CPU reader, including zero padding. It then runs the CPU reader, the full GPU reconstruction with a barrier per drawing (`sync`), and the same pipeline overlapping input decoding with the last GPU job (`pipeline`). All six orders occur equally often. File access, packet checksums and the final GPU completion are included. There is no image readback during the timed passes. Times are per whole clip. Compute drawings per second as `1000 * drawings / wall_ms`.

This is a backlogged throughput test with warm caches. It excludes the GL bridge, display clock, lighting, audio and rendering. It cannot establish game frame rate or frame delivery. The CPU control uses the source in this build. Use an independent build of the older reader if you want a historical baseline.

## Processing a drawing

1. The CPU checks the index and packet, inflates Zstandard, walks the spatial tree and decodes the interleaved rANS streams. Tree visits emit centers while the coordinates are already known. Paint and angle depend on previously reconstructed neighbors. A single worker resolves those dependencies in order. The worker prepares the next packet during the previous device pass and waits before reusing Metal-mapped inputs.
2. Metal reconstructs the two layers of slopes and depths with segmented prefix sums. Spatial resets, key references, signed rounding and modular arithmetic follow the CPU path. The anchor's surface values stay available on the device.
3. A stable radix sort orders the 19-bit group and depth key. After consuming the low seven bits, 12 key bits and a 20-bit original index fit into one word. The two sort arrays reuse the scan workspace. A local rank within a block of 256 sites fits in one byte. The histogram and rank buffers serve as temporary storage for scans and checksum reduction in separate dispatches. Explicit patches run afterwards. When multiple patches target one destination, the last one wins.
4. The packing kernel reverses the color transform, writes four texels per record, clears the unused texels and computes a parallel CRC over the exact ordered bytes. The worker reads one checksum word per dispatch and publishes the surface only after successful verification. No texture readback is needed in playback. CRCs detect accidental damage. Use trusted local streams and shader files.

## Native interface

Link `windsplat_metal` and include `decoder.hpp` or `stream.hpp`. Supply ordinary filesystem paths. The platform device must have unified memory, a SIMD width of 32 and support the required 512-thread groups. Initialization fails clearly on incompatible devices, streams or shaders. Let the host select the CPU reader on failure.

- `MetalDecoder::decode` is synchronous. A cold delta requires one anchor dispatch followed by the requested drawing. `submit` and `drain` are for a single producer that wants overlap. Callbacks run on that producer. Drain before reusing a pending slot or ending the sequence. `readback` is a verification helper for a finished surface.
- `MetalStream` provides a worker, bounded lookahead and single-consumer leases. An explicit lead from one through eight allocates that many surfaces plus two for handoff. Lead zero targets 1.75 seconds of the densest section of the authored timeline. It counts drawing starts using the header frame rate and actual holds. The adaptive ring is capped at 50 surfaces or 112 MiB of IOSurfaces, whichever limit is reached first. The cap can shorten the horizon. It excludes decoder scratch, game textures and CPU memory. Prefilling this larger ring takes longer. Use `prefetch` for a seek. Use `take(index)` to get a slot and `surface(slot)` to borrow its IOSurface. The consumer may hold at most two leases at a time. A third acquisition fails immediately. Return the slot through `release` only after the graphics consumer's fence signals. Retire all leases before destruction. An isolated preview has no trailing prefetch.
- Each record occupies four consecutive RGBA8 texels, 512 records per row. Surface storage is BGRA8Unorm, 2048 texels wide, without mipmaps. Sample the logical RGBA values with integer coordinates and nearest filtering. Use the current record count from the index. The surface height accommodates the largest drawing in the file. Blank padding is never drawn.
- `budget()` reports allocated Metal inputs, private scratch and IOSurfaces. Account separately for CPU workspace, the stream index, rendering textures, driver costs and any other scene assets. Memory for the image ring depends on peak drawing size and lead. The index still scales with the number of drawings.

## Optional Godot adapter

The sample bridge targets **macOS Compatibility OpenGL** with a current CGL context on the calling thread. Other renderers and separate render threads need their own integration. This path uses a native Metal queue and a GPU copy from the IOSurface rectangle into one of two ordinary Godot textures. The existing materials only see RGBA8. GL fences protect the source leases. The device copy costs bandwidth. There is no CPU upload of full decoded pages after initial texture allocation.

From the source root, with a local godot-cpp 4.5 checkout, run

```sh
cmake -S . -B build-bridge -DCMAKE_BUILD_TYPE=Release \
  -DWINDSPLAT_METAL=ON -DWINDSPLAT_GODOT_CPP=/absolute/path/to/godot-cpp \
  -DGODOTCPP_BUILD_PROFILE="$PWD/examples/metal_profile.json"
cmake --build build-bridge --target wind_metal --parallel 2
```

CMake stages the extension, shader and [registered viewer](Godot.md#registered-pond) under `build-bridge/pond-viewer`. To integrate the adapter into your own project, copy the built library and matching `reconstruct.metal` into it. Use `wind_metal_init` as the GDExtension entry point. For example, place this descriptor alongside the library and adjust the paths and target to your build.

```ini
[configuration]
entry_symbol = "wind_metal_init"
compatibility_minimum = "4.5"
reloadable = false
[libraries]
macos.debug.arm64 = "res://libwind_metal.dylib"
```

The following excerpts assume the extension has loaded, the current GL context belongs to the calling thread and the files are accessible outside a PCK. Check for an empty index or a null page and fall back to the normal player on error.

```gdscript
var feed = ClassDB.instantiate(&"WindMetal")
var page: ImageTexture
var timeline: Dictionary

func open_clip(file_path: String) -> bool:
    if feed == null:
        return false
    var kernel = ProjectSettings.globalize_path("res://reconstruct.metal")
    timeline = feed.start(file_path, kernel, 0, true)
    return not timeline.is_empty() and feed.prime(0)

func expose(first_tick: int, material: ShaderMaterial) -> bool:
    var entry = timeline[first_tick]
    var next = feed.gpu_page(entry[0], page)
    if next == null:
        return false
    page = next
    material.set_shader_parameter("records", page)
    # Also supply entry[1] as the active point count to your renderer.
    return true
```

Call `expose` once per new drawing. Each timeline entry holds its index, point count, lens and hold duration. Reuse the current page on held ticks. The two textures are a presentation ring. Keep the visible texture bound while staging at most one next page. Switch the binding before staging another. Never retain a history of the returned textures. For occasional seeks, prioritize the new drawing and refill in the background with `prefetch`. For short startup budgets, try an explicit lead of four. Use `ready` for nonblocking checks, and `stats` for producer waits, device time, copies and memory. Teardown should happen while the GL context is current.

Build the CPU adapter as well if offering a fallback. As with the normal reader, a file can be decoded exactly even when a slow scene misses its display deadline. Validate both in the target game.
