# codec_vis

A Linux application for comparing codec output: inspect decoded images, vary encoder settings, and compare encoded size, quality scores, and encode/decode performance. Video codecs are used to encode individual images. Encoder families include H.264, HEVC, VVC, EVC, APV, AV1, AV2, VP8/VP9, JPEG, JPEG-LS, JPEG 2000, JPEG XL, JPEG XR, JPEG XS, PNG, and WebP.

WARNING: This entire codebase is 100% written by GPT-5.5 without any human review.

GPT-5.5 refuses to test the code it writes and did not bother hooking up many encoders, even after many requests to do so from my side. It literaly gave as an excuse once that the source image is a good enough apporximation and given its higher image quality it is likely improving the UX to not hook up the encoder. There are a lot of features that I requested but that GPT-5.5 ended up claiming that it is good enough to add bit depth and chroma subsampling configuration for only one encoder and that adding this to all the others is too much work. Due to the refusal to test the code, this code will crash often. Good luck getting this code to work on anything else but my machine. The UI sucks and you will likely not know how to use this tool correctly. I make no guarantee that this implementaion let's you compare codecs in good faith and that there are not any misconfigurations.

## Requirements

The GUI requires a native Wayland session with `color-management-v1` support for linear BT.2020, and a Vulkan driver that supports FP16 pass-through swapchains and storage-image rendering. It renders with compute shaders into a linear BT.2020 surface. The file picker uses the desktop portal.

**HDR preview limits.** The GUI preserves highlights above 1 and negative components in the submitted pixels. It leaves Wayland luminance metadata unset. The default color volume covers only the 0–1 BT.2020 range, so the appearance of those highlights and out-of-gamut colors is compositor-dependent. See [display limits](docs/GUI_FRAMEWORK.md).

To build, install:

- A C++23-capable compiler, a C11 compiler, Make, and `pkg-config`.
- `wayland-scanner`, Wayland protocol XML files including `color-management-v1` and `color-representation-v1`, and `glslc`.
- The development libraries listed in `CODEC_PKGS` and `GUI_PKGS` in the [Makefile](Makefile), plus Little CMS and jxrlib. The current build links all listed codec libraries.
- OpenAPV 1.1.4.0 (pkg-config module `oapv`). To build the pinned static library locally, run `make local-openapv` with Git, CMake, and Ninja before the normal build. The library stays under `build/`.
- XEVE and XEVD built in Main profile mode, which includes support for both EVC profiles. The tested versions are XEVE 0.7.1 and XEVD 0.8.0.
- libheif 1.23 or newer, with decoders for the container codecs you intend to import.
- Python 3 for the test and dependency-configuration scripts.

## Build and run

From the repository root:

```sh
make -j4 codec_vis_gui
./codec_vis_gui image.png
```

Run without a filename to import an image through the GUI, or pass multiple files:

```sh
./codec_vis_gui reference.avif candidate.vvic
```

The executable embeds its shaders, UI fonts, and energy helper. You can rename it and run it from any working directory.

AV2 uses SVT-AV2 v0.1 (`svtav2` via pkg-config) for 8- and 10-bit 4:2:0, 4:2:2 and 4:4:4 encoding and dav2d for preview and import. Lossless encoding and monochrome AV2 are unavailable. Early dav2d packages reject 4:2:2 and 4:4:4. Run `make local-dav2d` before the normal build to fetch and build the CI revision with Git, Meson, Ninja and NASM. This local copy lives under `build/` and is removed by `make clean`.

## Compare images

1. Import a source, choose an encoder implementation, adjust its settings, and encode.
2. Assign the source and retained results to panes A/B. Use linked navigation, wipe, blink, or difference views to inspect them.
3. Select results and compute quality metrics. The queue and plots compare size, scores, and timing; Configuration shows the recorded settings.
4. Use Decode to select a compatible decoder and measure repeated decoding attempts. Measurements keeps the individual attempts and session statistics.

Scroll over an image to zoom and drag it to pan. `0` fits the image, `1` selects actual pixels, `F` toggles focus mode, and holding Space temporarily shows A. Drag unused window space to move the window.

Zooming out uses trilinear mipmapping of the linear BT.2020 image. At 1:1 and when zooming in, the viewer fetches original level-zero texels with nearest-neighbor sampling. Mipmaps are rebuilt when a preview changes and count toward the GPU image cache budget.

Bit depth, chroma subsampling, and color conversion are part of the experiment. **Compare prepared input / decoded** in Metrics shows the application’s prepared image alongside the decoded result. The Metrics panel describes each score's reference and computation.

Select **XEVE EVC** to encode a single intra picture in the Main or Baseline profile. It supports 10-bit and 12-bit 4:2:0 and monochrome output, with controls for QP, preset, and encoder threads. XEVD decodes previews and is available for decoder measurements.

Select **OpenAPV** for 10-bit or 12-bit 4:2:2 and 4:4:4, or 10-bit monochrome. The default is 10-bit 4:2:2. An odd width in 4:2:2 repeats the last column. Choose CQP for a fixed quantizer or ABR for a target image size in decimal kB. ABR uses one frame per second and the actual size can vary. The preset and thread count control encoding effort and parallelism. OpenAPV decodes the saved bytes for previews. The Decode panel also offers FFmpeg’s APV decoder when available.

## Anamorphic images

Enter a sample width:height ratio in **Pixel AR** in the top bar. Valid ratios apply immediately to the selected source and subsequent imports. For example, use `4:3` for `image.nef`. Use `auto` to read embedded metadata (the default), or `1:1` to force square pixels. Existing encoded results retain their original interpretation; encode again to produce output with the changed SAR.

The viewer displays rectangular pixels without resampling the imported image. Fit, actual-pixel view, zoom, pan, and pixel inspection account for the ratio; the stored width, height, and sample planes remain intact. Source cards show the applied SAR. Ratios are reduced to relatively prime integers and must fit 16-bit signaling fields.

SAR is written and read back for x264 H.264, x265/kvazaar HEVC, VVenC/uvg266 VVC, XEVE EVC, JPEG (JFIF density), and PNG (pHYs). Both VVC paths signal H.274 clause 7 Extended_SAR with the aspect-ratio-present and constant flags set and `aspect_ratio_idc = 255`. Other encoder paths show a warning before encoding and record the loss of aspect-ratio signaling in the result configuration. This warning describes the current encoder implementation, including formats whose metadata support has not yet been implemented here.

Run `make test_anamorphic` to check bitstream signaling and re-import, including the five explicit VVC VUI fields.

## Input formats

| Input | Support |
| --- | --- |
| Still images | PNG, JPEG, JPEG-LS, JPEG 2000, JPEG XL, JPEG XR, JPEG XS, WebP, and Nikon NEF |
| HEIF containers | HEIF/HEIC/HIF, AVIF, and VVIC; imports the primary image using libheif. Grid primary images are rejected. Codec support depends on installed libheif decoders. |
| Elementary video streams | H.264, HEVC, and VVC Annex B; imports the first decoded frame |
| APV raw streams | The first primary frame in the first length-prefixed `.apv` access unit. Supports 10/12-bit 4:2:2 and 4:4:4 and 10-bit monochrome. |
| EVC elementary streams | Length-prefixed `.evc` files in 10-bit or 12-bit 4:2:0 or monochrome. Imports the first decoded frame. |
| IVF | AV1, AV2, VP8, and VP9; imports the first decoded frame |

Import notes and Configuration describe color interpretation and conversions. Alpha is not retained.

Hardware codec support varies by device, profile, bit depth, chroma format, and driver. HEVC SCC decoding is experimental and requires a compatible Vulkan Video driver.

## Command line

```sh
make -j4 codec_vis_cli
./codec_vis_cli --help
```

The CLI is an encoding harness. Its default run executes a preset codec batch and writes fixed output filenames in the current directory, including `file.evc` from XEVE and `file.apv` from OpenAPV. Its help lists the dedicated VA-API AV1 mode and parameters.

## Tests

```sh
make -j4 test
```

Some integration tests require compatible hardware and drivers. Individual test targets are listed in the Makefile.

## Downloadable single executable

The [Linux executable workflow](https://github.com/NoNaeAbC/codec_vis/actions/workflows/linux-executable.yml) builds in a digest-pinned Arch image using the regular-repository snapshot from 2026-10-24 and a C++26-capable compiler. The executable requires x86-64 Linux with glibc 2.44 or newer. Debian 13 ships glibc 2.41 and cannot run this build. Validated preview builds and tagged releases provide a direct `codec_vis-linux-x86_64` download on [Releases](https://github.com/NoNaeAbC/codec_vis/releases).

Download that file, make it executable, and run it from any directory. No compiler, build tree, launcher, extraction step, sibling libraries, or external asset files are needed. Rename it freely. `--check-assets` verifies the embedded shaders and fonts without a display.

Software codecs and their runtimes are linked from static archives, including SVT-AV2 and VVdeC. Fonts and SPIR-V are embedded with `objcopy` in aligned, read-only ELF sections. Energy authorization dispatches to a helper mode in the same executable. The host must provide the Vulkan loader, libdrm, libva, and libva-drm at startup. The SVT-VP9 backend also needs `libgcc_s.so.1`, which glibc loads for thread cancellation. The GUI needs a working Vulkan driver. Only hardware video acceleration requires a VA-API driver. The GUI retains its requirement for color-management-v1 and FP16 pass-through presentation on Wayland. Polkit is optional for privileged energy measurements.

CI audits ELF dependencies and rejects a codec shared library or an RPATH/RUNPATH. It tests the renamed executable outside the checkout with system fonts disabled, and runs software codec round-trips including APV, EVC, VVC, and AV2. The build manifest records the compiler, distro packages, source revisions, and checksum. Dependency source builds are cached incrementally. The publishing job runs only after those checks pass.

The [tested development versions](packaging/ci/tested-system-versions.txt) are the reference for dependency selection. In particular, CI uses FFmpeg 9.0.2 to match the tested system and pins the SVT-AV2 v0.1 revision. Local builds continue to discover installed dependencies through `pkg-config`; the CI manifest does not override them.

To reproduce the CI build in a disposable Arch environment with the same pinned image and snapshot:

```sh
bash packaging/ci/install-build-packages.sh
bash packaging/ci/build-dependencies.sh
bash packaging/ci/build-release.sh
bash packaging/ci/test-release.sh
```

The install step modifies the build environment, so use a container rather than running it on your workstation. The resulting file is `dist/codec_vis-linux-x86_64`.

## Directory bundle (development alternative)

```sh
make portable-bundle
```

This creates a directory and a `.tar.zst` archive under `dist/`. Packaging requires `ldd`, `patchelf`, `readelf`, `pkg-config`, `tar`, and `zstd`. The bundle includes libraries, libheif plugins, fonts, and shaders; the target system still needs a compatible Wayland compositor and graphics driver.
