# Pond in Godot

This optional viewer reads the WSP2 sample directly using background decoding. The sample draws one camera-facing quad per splat. Drag to rotate, press Space to pause, use the arrow keys to step, press D to see individual splats and Escape to close. These controls work without changing the stream.

## Build

Use a Godot 4.5-compatible desktop editor and a matching godot-cpp 4.5 source checkout. The core library and CLI build independently. The optional target requires Python 3 for binding generation and a recent CMake. Supply an absolute path to your local godot-cpp checkout.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DWINDSPLAT_GODOT_CPP=/absolute/path/to/godot-cpp \
  -DGODOTCPP_BUILD_PROFILE="$PWD/examples/reader_profile.json"
cmake --build build --target wind_reader pond --parallel 2
build/pond make demo.wsp
godot --path build/pond-viewer --script res://pond.gd -- "$PWD/demo.wsp"
```

On macOS the last command may need `/Applications/Godot.app/Contents/MacOS/Godot` in place of `godot`. For Homebrew installs set `CMAKE_PREFIX_PATH` to your Zstandard prefix. The CMake target copies the library and project files to the build tree. Use the library with a compatible engine architecture. Redistribution of your compiled plugin must account for the separate godot-cpp and Zstandard licenses.

## Adapter

`WindStream.start(absolute_path, max_workers = 2)` opens a regular filesystem file and returns a dictionary keyed by start tick. Each value is an array of drawing index, count, Vector4 metadata and hold duration. `WindStream.page(index)` returns the binary records in a PackedByteArray. The same reader also accepts WSP3, WSP4, WSP5 and WSP6. Rebuild the extension after upgrading the codec. Supply a renderer for the 16-byte layout when using that profile.

Use `prefetch(index)` to hint at an upcoming seek. During loading, `prime(index)` waits for the bounded window to fill. Check `ready(index)` before staging a texture from the queue on an idle render tick. That check never advances the queue. Request a page only once per drawing, then reuse the texture for the whole hold. The `stats()` dictionary reports worker count, requests, waits, cumulative wait time and longest wait in microseconds. This counts main-thread condition waits, including startup and seeks. It excludes copying and GPU upload. Inspect errors before presenting a new page. Pass a real file path, outside a packed resource archive. A new instance is required for each stream.

The second argument caps the number of decoder workers. Pass 1 to keep one decoder on a memory-constrained player. Pass 2 or omit it to allow the second worker for dense shots. A limit outside 1–2 is invalid. Measure both paths on the target device, with the real holds and upload workload.

By default the adapter uses a single worker for small clips and all WSP2 and WSP3 files. WSP4 through WSP6 clips with at least two keys and at least one drawing of 131,072 or more points use two workers. Consecutive key groups alternate between workers so a decoder reuses its own key. Each worker needs its own index, read handle, anchor and scratch space. For WSP5 and WSP6, include the tree scratch and the optional reference tree in the memory budget. The additional worker increases working memory. Both workers publish to one ring and only the main thread creates Godot resources. See [the queue implementation](../examples/prefetch.hpp).

The queue covers up to six drawings with one worker or eight with two. It stops adding future pages when the total would exceed 32 MiB. A single larger requested drawing can still be served. The peak_queued_bytes counter excludes in-flight data, decoder scratch, the returned page and GPU copies. A miss waits for the requested page. The renderer pads each upload to a whole number of texture rows and reads 32-bit values from RGBA8 texels with nearest sampling. This keeps float bits out of color-space conversion. Scale and opacity can change in the shader without re-encoding.

The index stores 64 bytes per drawing on disk. Decoding keeps only one anchor and one working drawing per worker. Lattice decoders reserve their largest key and delta buffers from the validated index and reuse the predictor, frequency and tree buffers. There is still an index per decoder and an assignment byte per drawing in the queue. A single unusually dense shot can raise the working set for the whole stream.

In C++ use `Prefetch queue(path, 1)` and keep a `windsplat::Bytes page` on the consumer. Call `queue.get(index, page)` to return its previous storage and receive the next drawing. The value-returning `get(index)` remains available. Returned storage can be reused in the eight slots. Each slot retains at most the smaller of the largest drawing and 32 MiB divided by six after consumption. The consumer keeps its last returned page. The Godot binding uses this exchange internally. Measure peak process memory as well as the logical queue.

The example expects the 96-tick generator output at 24 fps and checks its layout. It uses isotropic splats, fixed submission order and orthographic projection. Transparency can change at extreme angles. The CPU example sorts by depth. For a general renderer handle nonuniform scale, quaternion rotation, visibility sorting, camera calibration and your own material model separately.
