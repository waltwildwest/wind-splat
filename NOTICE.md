# Credits and licenses

WindSplat, the procedural koi, their sample data and the demo code use the [MIT license](LICENSE). The native build links to the locally installed [Zstandard](https://github.com/facebook/zstd) library. The optional Godot adapter uses a separate [godot-cpp](https://github.com/godotengine/godot-cpp) checkout. Their respective licenses apply when distributing builds.

The [Showa stream](docs/showa/showa.wsp) and rendered previews are included in the MIT sample release to the extent of the author's rights. An original keyframe created with OpenAI image generation was animated in Kling 4.5 Preview. The fitter, shot-specific tail treatment and renderer are part of this repository. The source footage and audio are excluded. No affiliation or endorsement by the model providers is implied.

The website serves the following files directly from this repository. It has no analytics, remote font requests or runtime package installer.

| Component | Source | License |
|---|---|---|
| [Showa decoder](docs/showa/player.wasm) and [JavaScript glue](docs/showa/player.mjs) | Emscripten 4.0.23 and its runtime components | [License notices](docs/vendor/emscripten-LICENSE.txt) |
| Zstandard embedded in the Showa decoder | [Zstandard 1.5.7](https://github.com/facebook/zstd/releases/tag/v1.5.7) | [BSD 3-Clause](docs/vendor/zstd-LICENSE.txt) |
| [fzstd](docs/vendor/fzstd.mjs) | `fzstd@0.1.1`, `esm/index.mjs` by Arjun Barrett | [MIT](docs/vendor/fzstd-LICENSE.txt) |
| [Manrope](docs/vendor/manrope.woff2) | `@fontsource-variable/manrope@6.0.0`, Latin variable normal | [SIL OFL 1.1](docs/vendor/manrope-LICENSE.txt) |
| [Fraunces](docs/vendor/fraunces.woff2) | `@fontsource-variable/fraunces@6.0.2`, Latin variable italic | [SIL OFL 1.1](docs/vendor/fraunces-LICENSE.txt) |

The GitHub mark identifies links to GitHub and remains its owner's trademark.
