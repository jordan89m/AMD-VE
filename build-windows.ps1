<#
.SYNOPSIS
  Build AMD Video Enhancer on Windows (Vulkan/NCNN + DirectML).

.DESCRIPTION
  Checks prerequisites, fetches the pinned ONNX Runtime DirectML NuGet
  package (vcpkg has no DirectML build of ONNX Runtime), configures
  with the "windows" CMake preset (vcpkg manifest in vcpkg.json),
  builds, runs the headless tests, and stages an install tree under
  dist\amd-video-enhancer-windows with Qt deployed.

  Prerequisites (see docs/WINDOWS.md):
    - Visual Studio 2022 with the "Desktop development with C++" workload
    - CMake 3.21+ and Ninja (both ship with Visual Studio)
    - git
    - Vulkan SDK (for glslc.exe, used by the Vulkan Compute backend)
    - AMD Adrenalin driver (Vulkan + AMF + DirectML on the GPU)

  vcpkg is taken from $env:VCPKG_ROOT when set; otherwise a checkout
  under .\deps\vcpkg is cloned and bootstrapped on first run.
#>
[CmdletBinding()]
param(
    [switch]$SkipTests,
    [switch]$Clean,
    # Build the MiGraphX (ROCm) backend against a Windows ROCm install
    # plus a source-built MIGraphX (see docs/WINDOWS.md). Off by
    # default; the default build is DirectML/Vulkan/NCNN only.
    [switch]$WithMigraphx,
    [string]$RocmPath = 'C:\AMD\ROCm',
    [string]$MigraphxPath = 'C:\AMD\MIGraphX'
)

$ErrorActionPreference = 'Stop'
$Root = $PSScriptRoot
Set-Location $Root

$OrtVersion = '1.24.4'
$DirectMlVersion = '1.15.4'
$DepsDir = Join-Path $Root 'deps'
$OrtDir = Join-Path $DepsDir "onnxruntime-directml-$OrtVersion"

function Fail($Message) {
    Write-Host "error: $Message" -ForegroundColor Red
    exit 1
}

function Find-Tool($Name, $Fallbacks) {
    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($candidate in $Fallbacks) {
        if ($candidate -and (Test-Path $candidate)) { return $candidate }
    }
    return $null
}

# --- Visual Studio / MSVC environment ---------------------------------
$vswhere = Join-Path ${env:ProgramFiles(x86)} `
    'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path $vswhere)) {
    Fail 'Visual Studio 2022 not found (vswhere.exe missing). Install VS 2022 with the "Desktop development with C++" workload.'
}
$vsPath = & $vswhere -latest -products * `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath
if (-not $vsPath) {
    Fail 'No Visual Studio install with the C++ x64 toolset was found.'
}
Write-Host "Visual Studio: $vsPath"

# Import the x64 developer environment (cl.exe, INCLUDE, LIB, ...).
$vsDevCmd = Join-Path $vsPath 'Common7\Tools\VsDevCmd.bat'
$envDump = & cmd.exe /c "`"$vsDevCmd`" -arch=x64 -host_arch=x64 >nul 2>&1 && set"
foreach ($line in $envDump) {
    if ($line -match '^([^=]+)=(.*)$') {
        [Environment]::SetEnvironmentVariable($Matches[1], $Matches[2], 'Process')
    }
}
$cl = Get-Command cl.exe -ErrorAction SilentlyContinue
if (-not $cl) {
    Fail 'cl.exe is not on PATH after loading the VS developer environment.'
}
if (-not $env:INCLUDE -or -not $env:LIB) {
    Fail 'INCLUDE/LIB are not set after loading the VS developer environment; the VsDevCmd import did not take. Try running from a Developer PowerShell for VS 2022.'
}
$clPath = $cl.Source
Write-Host "MSVC: $clPath"

$cmake = Find-Tool 'cmake.exe' @(
    (Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'))
if (-not $cmake) { Fail 'cmake.exe not found. Install CMake 3.21+ or the VS CMake component.' }
$ninja = Find-Tool 'ninja.exe' @(
    (Join-Path $vsPath 'Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe'))
if (-not $ninja) { Fail 'ninja.exe not found. Install Ninja (winget install Ninja-build.Ninja) or the VS CMake component.' }
# The preset invokes the generator by name, so make sure both are on PATH.
$env:PATH = "$(Split-Path $cmake);$(Split-Path $ninja);$env:PATH"
Write-Host "CMake: $cmake"
Write-Host "Ninja: $ninja"

if ($env:VULKAN_SDK) {
    Write-Host "Vulkan SDK: $env:VULKAN_SDK"
    $env:PATH = "$env:VULKAN_SDK\Bin;$env:PATH"
} else {
    Write-Host 'warning: VULKAN_SDK is not set. The build works without it, but the Vulkan Compute backend needs glslc.exe from the Vulkan SDK at runtime.' -ForegroundColor Yellow
}

# --- vcpkg -------------------------------------------------------------
if ($env:VCPKG_ROOT -and (Test-Path (Join-Path $env:VCPKG_ROOT 'scripts\buildsystems\vcpkg.cmake'))) {
    Write-Host "vcpkg: $env:VCPKG_ROOT"
} else {
    $vcpkgDir = Join-Path $DepsDir 'vcpkg'
    if (-not (Test-Path (Join-Path $vcpkgDir 'vcpkg.exe'))) {
        if (-not (Get-Command git.exe -ErrorAction SilentlyContinue)) {
            Fail 'git.exe not found and VCPKG_ROOT is not set. Install git or set VCPKG_ROOT to an existing vcpkg checkout.'
        }
        Write-Host "Cloning vcpkg into $vcpkgDir ..."
        New-Item -ItemType Directory -Force $DepsDir | Out-Null
        git clone --depth 1 https://github.com/microsoft/vcpkg.git $vcpkgDir
        if ($LASTEXITCODE -ne 0) { Fail 'git clone of vcpkg failed.' }
        & (Join-Path $vcpkgDir 'bootstrap-vcpkg.bat') -disableMetrics
        if ($LASTEXITCODE -ne 0) { Fail 'vcpkg bootstrap failed.' }
    }
    $env:VCPKG_ROOT = $vcpkgDir
    Write-Host "vcpkg: $env:VCPKG_ROOT"
}

# --- ONNX Runtime DirectML (NuGet) -------------------------------------
function Get-NuGetPackage($Id, $Version, $Destination) {
    # A previous failed run can leave an empty destination behind; only
    # skip the download when extraction actually produced files.
    if ((Test-Path $Destination) -and
        (Get-ChildItem $Destination -Force | Select-Object -First 1)) { return }
    $lowerId = $Id.ToLowerInvariant()
    $url = "https://api.nuget.org/v3-flatcontainer/$lowerId/$Version/$lowerId.$Version.nupkg"
    # A .nupkg is a zip archive, but Expand-Archive only accepts a .zip
    # extension, so download under a .zip name.
    $archive = Join-Path $DepsDir "$lowerId.$Version.zip"
    New-Item -ItemType Directory -Force $DepsDir | Out-Null
    Write-Host "Downloading $Id $Version from NuGet ..."
    Invoke-WebRequest -Uri $url -OutFile $archive
    New-Item -ItemType Directory -Force $Destination | Out-Null
    Expand-Archive -Path $archive -DestinationPath $Destination -Force
}

Get-NuGetPackage 'Microsoft.ML.OnnxRuntime.DirectML' $OrtVersion $OrtDir
$ortNativeDir = Join-Path $OrtDir 'runtimes\win-x64\native'
if (-not (Test-Path (Join-Path $ortNativeDir 'onnxruntime.dll'))) {
    Fail "onnxruntime.dll not found under $ortNativeDir after extracting the NuGet package."
}
# The ORT package does not bundle DirectML.dll, and its
# dml_provider_factory.h needs DirectML.h, so the DirectML
# redistributable package is always fetched as well.
$dmlDir = Join-Path $DepsDir "directml-$DirectMlVersion"
Get-NuGetPackage 'Microsoft.AI.DirectML' $DirectMlVersion $dmlDir
if (-not (Test-Path (Join-Path $ortNativeDir 'DirectML.dll'))) {
    $dmlDll = Join-Path $dmlDir 'bin\x64-win\DirectML.dll'
    if (-not (Test-Path $dmlDll)) { Fail "DirectML.dll not found in the Microsoft.AI.DirectML $DirectMlVersion package." }
    Copy-Item $dmlDll $ortNativeDir
}
$env:DIRECTML_ROOT = $dmlDir
$env:ONNXRUNTIME_ROOT = $OrtDir
# Test/build-dir executables import onnxruntime.dll at load; vcpkg only
# copies its own DLLs next to them, and the NuGet ORT dir is outside vcpkg.
$env:PATH = "$ortNativeDir;$env:PATH"
Write-Host "ONNX Runtime DirectML: $OrtDir"

# --- Configure / build / test ------------------------------------------
if ($Clean -and (Test-Path (Join-Path $Root 'build-windows'))) {
    Remove-Item -Recurse -Force (Join-Path $Root 'build-windows')
}

# A configure that failed before finding a compiler leaves a cache with
# CMAKE_CXX_COMPILER-NOTFOUND, and a cache created without the vcpkg
# toolchain never picks it up on reconfigure (so FFmpeg/Qt/NCNN are not
# found). Drop either kind of stale cache so configure starts clean.
$cacheFile = Join-Path $Root 'build-windows\CMakeCache.txt'
if ((Test-Path $cacheFile) -and
    ((Select-String -Path $cacheFile -Pattern 'CMAKE_CXX_COMPILER:.*NOTFOUND' -Quiet) -or
     -not (Select-String -Path $cacheFile -Pattern 'CMAKE_TOOLCHAIN_FILE:.*vcpkg\.cmake' -Quiet))) {
    Write-Host 'Removing stale CMake cache (no compiler or no vcpkg toolchain last run) ...'
    Remove-Item -Force $cacheFile
    Remove-Item -Recurse -Force (Join-Path $Root 'build-windows\CMakeFiles') -ErrorAction SilentlyContinue
}

Write-Host 'Configuring (vcpkg will build FFmpeg/Qt/NCNN on first run; this takes a while) ...'
# Pass the compiler explicitly: with the Ninja generator CMake otherwise
# depends on cl.exe being discoverable through PATH alone.
$configureArgs = @('--preset', 'windows', "-DCMAKE_C_COMPILER=$clPath", "-DCMAKE_CXX_COMPILER=$clPath")
if ($WithMigraphx) {
    if (-not (Test-Path (Join-Path $RocmPath 'bin\amdhip64_7.dll'))) {
        Fail "ROCm not found at $RocmPath (expected bin\amdhip64_7.dll). Pass -RocmPath."
    }
    if (-not (Test-Path (Join-Path $MigraphxPath 'bin\migraphx.dll'))) {
        Fail "MIGraphX not found at $MigraphxPath (expected bin\migraphx.dll). Pass -MigraphxPath."
    }
    $env:ROCM_PATH = $RocmPath
    $env:MIGRAPHX_PATH = $MigraphxPath
    # Build/test executables import migraphx/amdhip64 DLLs at load;
    # migraphx.dll also needs sqlite3/zstd from the vcpkg install.
    $env:PATH = "$MigraphxPath\bin;$RocmPath\bin;$Root\build-windows\vcpkg_installed\x64-windows\bin;$env:PATH"
    $configureArgs += @(
        '-DAVE_HAVE_MIGRAPHX=ON', '-DAVE_HAVE_HIP=ON',
        "-DCMAKE_PREFIX_PATH=$MigraphxPath;$RocmPath"
    )
    Write-Host "MiGraphX backend: ROCm=$RocmPath MIGraphX=$MigraphxPath"
}
& $cmake @configureArgs
if ($LASTEXITCODE -ne 0) { Fail 'CMake configure failed.' }

Write-Host 'Building ...'
& $cmake --build --preset windows
if ($WithMigraphx) {
    # Windows DLL search checks System32 before PATH, and System32 may
    # carry an old Windows ML onnxruntime.dll; the NuGet ORT must sit
    # next to the build-dir executables to win.
    foreach ($dll in 'onnxruntime.dll','DirectML.dll') {
        $src = Join-Path $ortNativeDir $dll
        if (Test-Path $src) {
            Copy-Item $src (Join-Path $Root 'build-windows') -Force
        }
    }
}
if ($LASTEXITCODE -ne 0) { Fail 'Build failed.' }

if (-not $SkipTests) {
    Write-Host 'Running tests ...'
    Push-Location (Join-Path $Root 'build-windows')
    try {
        & ctest --output-on-failure
        if ($LASTEXITCODE -ne 0) { Fail 'Tests failed.' }
    } finally {
        Pop-Location
    }
}

# --- Stage install tree -------------------------------------------------
$stageDir = Join-Path $Root 'dist\amd-video-enhancer-windows'
Write-Host "Staging install tree in $stageDir ..."
& $cmake --install (Join-Path $Root 'build-windows') --prefix $stageDir
if ($LASTEXITCODE -ne 0) { Fail 'CMake install failed.' }

if ($WithMigraphx) {
    # MIGraphX + ROCm runtime DLLs next to the executables so the
    # staged tree runs without ROCm/MIGraphX on PATH. rocBLAS/MIOpen
    # kernel databases stay in the ROCm install (found via ROCM_PATH
    # or the C:\AMD\ROCm default probe).
    $stageBinEarly = Join-Path $stageDir 'bin'
    foreach ($dll in 'migraphx.dll','migraphx_c.dll','migraphx_device.dll',
                     'migraphx_gpu.dll','migraphx_onnx.dll','migraphx_ref.dll',
                     'migraphx-driver.exe','migraphx-hiprtc-driver.exe') {
        $src = Join-Path $MigraphxPath "bin\$dll"
        if (Test-Path $src) { Copy-Item $src $stageBinEarly -Force }
    }
    foreach ($dll in 'amdhip64_7.dll','MIOpen.dll','rocblas.dll',
                     'libhipblaslt.dll','hiprtc07013.dll','amd_comgr.dll') {
        $src = Join-Path $RocmPath "bin\$dll"
        if (Test-Path $src) { Copy-Item $src $stageBinEarly -Force }
    }
    # Transitive MIGraphX deps excluded from CMake dependency
    # resolution (conflicting vcpkg/build-dir copies); stage from vcpkg.
    foreach ($dll in 'sqlite3.dll','zstd.dll') {
        $src = Join-Path $Root "build-windows\vcpkg_installed\x64-windows\bin\$dll"
        if (Test-Path $src) { Copy-Item $src $stageBinEarly -Force }
    }
    Write-Host 'Staged MiGraphX/ROCm runtime DLLs into bin.'
}

$vcpkgInstalled = Join-Path $Root 'build-windows\vcpkg_installed'
$windeployqt = Get-ChildItem -Path $vcpkgInstalled `
    -Recurse -Filter 'windeployqt.exe' -ErrorAction SilentlyContinue |
    Select-Object -First 1
$guiExe = Join-Path $stageDir 'bin\ave_gui.exe'
$stageBin = Join-Path $stageDir 'bin'
if ($windeployqt -and (Test-Path $guiExe)) {
    & $windeployqt.FullName --release --no-translations $guiExe
    if ($LASTEXITCODE -ne 0) {
        Write-Host 'warning: windeployqt failed; copying Qt plugins manually.' -ForegroundColor Yellow
    }
}
# Qt DLLs land in bin via dependency resolution, but the platform
# plugin (platforms\qwindows.dll) only comes from windeployqt, which
# does not reliably find the vcpkg Qt layout. Without it the GUI dies
# with "no Qt platform plugin could be initialized". Copy the plugin
# directories from vcpkg ourselves and verify.
if ((Test-Path $guiExe) -and
    -not (Test-Path (Join-Path $stageBin 'platforms\qwindows.dll'))) {
    $qwindows = Get-ChildItem -Path $vcpkgInstalled -Recurse `
        -Filter 'qwindows.dll' -ErrorAction SilentlyContinue |
        Where-Object { $_.FullName -notmatch '\\debug\\' } |
        Select-Object -First 1
    if ($qwindows) {
        $pluginsRoot = Split-Path (Split-Path $qwindows.FullName -Parent) -Parent
        foreach ($pluginDir in 'platforms', 'styles', 'imageformats', 'iconengines') {
            $source = Join-Path $pluginsRoot $pluginDir
            if (Test-Path $source) {
                Copy-Item $source (Join-Path $stageBin $pluginDir) -Recurse -Force
            }
        }
    }
}
if ((Test-Path $guiExe) -and
    -not (Test-Path (Join-Path $stageBin 'platforms\qwindows.dll'))) {
    Fail 'Qt platform plugin platforms\qwindows.dll missing from staged tree; ave_gui.exe will not start.'
}

Write-Host ''
Write-Host 'Build complete. Try it with:'
Write-Host "  $stageDir\bin\ave.exe --list-backends"
Write-Host "  $stageDir\bin\ave_gui.exe"
Write-Host 'DirectML should report ready on an AMD GPU with a current Adrenalin driver.'
