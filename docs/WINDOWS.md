# AMD-VE on Windows

AMD-VE is Linux-first: AMD does not ship MiGraphX for Windows, and
VAAPI does not exist there. The default Windows build
therefore uses the cross-platform parts of the stack:

| Path | Linux | Windows |
| --- | --- | --- |
| ONNX inference (primary) | MiGraphX | **DirectML** (ONNX Runtime) |
| ONNX inference (fallback) | ROCm/HIP EP | — |
| Vulkan compute shaders | Vulkan Compute | Vulkan Compute |
| NCNN models | NCNN Vulkan | NCNN Vulkan |
| Hardware encode | VAAPI (`h264_vaapi`) | **AMF** (`h264_amf`, `hevc_amf`, `av1_amf`) |
| GLSL shaders / VapourSynth | yes | yes (external tools permitting) |

Backend auto-selection on Windows is MiGraphX (only when built with
`-WithMigraphx`, see below) → DirectML → Vulkan Compute → NCNN
Vulkan. The CLI name for the DirectML
backend is `--backend directml`.

This port was developed and cross-checked on Linux (MinGW cross-compile
of the Windows branches plus the Linux build/test suite). The MSVC
build itself is verified by the `windows-latest` GitHub Actions
workflow (`.github/workflows/windows.yml`). DirectML inference on a
real AMD GPU still needs a first run on Windows hardware — an
RX 6800/6900 XT (gfx1030) with a current Adrenalin driver is the
reference target.

## Prerequisites

- Windows 10 1803+ or Windows 11, x64
- AMD Adrenalin driver (provides Vulkan, AMF and DirectML support)
- Visual Studio 2022 with the **Desktop development with C++** workload
  (MSVC x64 toolset; CMake and Ninja from the VS installer are used
  automatically when they are not on `PATH`)
- git (only needed if vcpkg has to be cloned for you)
- Vulkan SDK — optional for building, required at runtime for the
  Vulkan Compute backend, which shells out to `glslc.exe`
  (`%VULKAN_SDK%\Bin` is searched automatically)
- ~10 GB free disk for the vcpkg build tree on first configure

Dependencies are declared in `vcpkg.json` (FFmpeg with AMF/Vulkan/
x264/x265/libaom, curl, NCNN+Vulkan, Qt 6 Widgets, Vulkan
headers/loader). FFmpeg is pinned to 7.1.2, the API generation the
code targets; that port revision has no `network` or `svt-av1`
features, so the GUI's SVT-AV1 encoder option is unavailable in the
Windows build (AV1 via libaom still works). Note the x264/x265
features make the resulting FFmpeg GPL-licensed.

ONNX Runtime is the exception: vcpkg's `onnxruntime` port has no
DirectML feature, so the build uses the
`Microsoft.ML.OnnxRuntime.DirectML` NuGet package (pinned to 1.24.4),
plus `Microsoft.AI.DirectML` 1.15.4 if the ORT package does not bundle
`DirectML.dll`.

## Build

From a PowerShell prompt in the repository root:

```powershell
.\build-windows.ps1
```

That script checks prerequisites, clones/bootstraps vcpkg into
`.\deps\vcpkg` if `VCPKG_ROOT` is not set, downloads the pinned
DirectML NuGet packages into `.\deps`, configures with the `windows`
CMake preset, builds, runs the headless tests, and stages an install
tree (executables, runtime DLLs, `ffmpeg.exe`/`ffprobe.exe`, Qt
plugins via `windeployqt`) in `dist\amd-video-enhancer-windows`.
Use `-SkipTests` or `-Clean` as needed. The first configure builds
FFmpeg/Qt/NCNN from source via vcpkg and takes a while; later builds
reuse `build-windows\vcpkg_installed`.

Manual equivalent, if you prefer driving CMake yourself:

```powershell
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
$env:ONNXRUNTIME_ROOT = "C:\path\to\extracted\Microsoft.ML.OnnxRuntime.DirectML"
cmake --preset windows
cmake --build --preset windows
ctest --test-dir build-windows --output-on-failure
cmake --install build-windows --prefix dist\amd-video-enhancer-windows
```

`ONNXRUNTIME_ROOT` may also point at a plain prefix with `include\`
and `lib\`. A manual FFmpeg can be supplied with
`-DFFMPEG_ROOT=<prefix>` (with `include\` and `lib\`) instead of the
vcpkg one.

## Run

```powershell
dist\amd-video-enhancer-windows\bin\ave.exe --list-backends
dist\amd-video-enhancer-windows\bin\ave_gui.exe
```

`--list-backends` should report DirectML ready on an AMD GPU with a
current driver. A CLI job looks like:

```powershell
dist\amd-video-enhancer-windows\bin\ave.exe `
  --input in.mp4 --output out.mp4 `
  --backend directml --codec h264_amf
```

Environment variables:

- `AVE_ORT_DIRECTML_DEVICE_INDEX` — DXGI adapter index for DirectML
  (default 0; `AVE_GPU_INDEX` is the fallback). On a system with an
  iGPU plus the RX 6800/6900 XT, check `--list-backends` output and
  set this if DirectML lands on the wrong adapter.
- `AVE_GPU_INDEX` — generic GPU index fallback.

Paths on Windows:

- Config/settings: `%APPDATA%\ave` (`settings.ini`, job state)
- Models/cache/data: `%LOCALAPPDATA%\ave` (`models\`, `cache\`,
  `shaders\`, `spirv_cache\`)
- Temp files: `%TEMP%`

Model downloads work as on Linux (libcurl). Zip-packaged models are
extracted with the built-in `tar.exe` (bsdtar) — no `unzip` needed.

## Known limitations

- No VAAPI on Windows. MiGraphX/ROCm on Windows is opt-in and needs a
  source-built MIGraphX (below); without it `.mxr` compiled models and
  the MiGraphX compile sweep have nothing to compile for.
- GPU telemetry (`rocm-smi`) is Linux-only and reports unavailable.
- Shell commands run through `cmd.exe`. A literal `%VAR%` sequence in a
  file path will be expanded by cmd.exe inside quoted arguments —
  avoid `%` in input/output paths.
- The VapourSynth pipeline has no `pipefail` equivalent under
  cmd.exe, so a failing first stage can be masked by the second.
- NCNN model paths go through narrow (ANSI) strings in the NCNN API;
  keep NCNN model paths ASCII.
- The GUI is a console-subsystem executable for now, so a console
  window with logs stays attached. That is intentional while the port
  is being shaken out.

## Optional: MiGraphX backend on Windows (ROCm)

AMD does not ship MIGraphX for Windows, but it builds from source
against a Windows ROCm tarball (TheRock-style layout with HIP,
rocBLAS, hipBLASLt and MIOpen; verified with ROCm 7.13.0 at
`C:\AMD\ROCm` on an RX 6800 / gfx1030, MIGraphX develop
`14e18417369230abaaeb4c4efe88af184ee71937`, version 2.21.0).

Build MIGraphX with the tarball's clang-cl (host) + clang++ (HIP,
`--rocm-device-lib-path=<ROCm>\lib\llvm\amdgcn\bitcode`),
`GPU_TARGETS=gfx1030`, Python/MLIR/ComposableKernel off,
MIOpen/rocBLAS/hipBLASLt on; small deps (rocm-cmake, abseil,
protobuf, nlohmann-json, msgpack-cxx, eigen, sqlite3) go in a
separate prefix. Install to `C:\AMD\MIGraphX`, then:

```powershell
.\build-windows.ps1 -WithMigraphx
# or: .\build-windows.ps1 -WithMigraphx -RocmPath D:\ROCm -MigraphxPath D:\MIGraphX
```

That enables `AVE_HAVE_MIGRAPHX`/`AVE_HAVE_HIP`, stages the
MIGraphX/ROCm runtime DLLs into `dist\...\bin`, and MiGraphX becomes
the first auto-selected backend. `ave.exe --list-backends` should
report `MiGraphX (ROCm): available`. ROCm kernel databases
(rocBLAS/MIOpen) stay in the ROCm install and are found via
`ROCM_PATH` or the `C:\AMD\ROCm` default probe. No CK/rocMLIR:
convolutions go through MIOpen, GEMMs through rocBLAS/hipBLASLt.
