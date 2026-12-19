#requires -Version 5.1
<#
.SYNOPSIS
    Verify that the Windows install tree contains the runtime payload needed on a clean user PC.
#>
param(
    [string]$InstallDir = "$PSScriptRoot\..\build\install",
    [switch]$SkipVulkanAssetCheck,
    [switch]$RequireFilmPrintResources
)

$ErrorActionPreference = 'Stop'

$installRoot = Resolve-Path $InstallDir
$binDir = Join-Path $installRoot 'bin'

function Assert-File {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        throw "Missing required file: $Path"
    }
}

function Assert-Directory {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) {
        throw "Missing required directory: $Path"
    }
}

function Assert-AnyFile {
    param(
        [string]$Directory,
        [string]$Filter
    )
    if (-not (Test-Path -LiteralPath $Directory -PathType Container)) {
        throw "Missing required directory: $Directory"
    }
    $matches = Get-ChildItem -LiteralPath $Directory -Filter $Filter -File -ErrorAction SilentlyContinue
    if (-not $matches) {
        throw "Missing required file matching '$Filter' in: $Directory"
    }
}

Assert-Directory $binDir

# Bundled gRPC/RE2 development files (headers, static libs, CMake/pkg-config, roots.pem)
# belong to the AlcedoGrpcDevelopment install component and must not reach the package.
foreach ($developmentDir in @('include', 'lib', 'share')) {
    $developmentPath = Join-Path $installRoot $developmentDir
    if (Test-Path -LiteralPath $developmentPath) {
        throw "Development files are in the install tree (install only the Unspecified component): $developmentPath"
    }
}

$requiredFiles = @(
    'alcedo_main.exe',
    'alcedo-cli.exe',
    'altraw_porcelain.ico',
    'alcedo_mind.exe',
    'DirectML.dll',
    'onnxruntime.dll',
    'onnxruntime_providers_shared.dll',
    'aria2c.exe',
    'duckdb.dll',
    'duckdb_extensions\fts.duckdb_extension',
    'duckdb_extensions\vss.duckdb_extension',
    'Qt6Core.dll',
    'Qt6Gui.dll',
    'Qt6Network.dll',
    'Qt6Qml.dll',
    'Qt6Quick.dll',
    'Qt6Widgets.dll',
    'vcruntime140.dll',
    'vcruntime140_1.dll',
    'vcomp140.dll',
    'msvcp140.dll',
    'fonts\main_Inter.ttf',
    'fonts\main_NotoSans_zh.ttf',
    'lensfun.dll',
    'config\icc\rec709_gamma22.icc',
    'config\lens_calib\lens_catalog.json',
    'config\nikon_lens\id_map.json',
    'config\models\bayer.safetensors',
    'config\models\xtrans.safetensors'
)

foreach ($file in $requiredFiles) {
    Assert-File (Join-Path $binDir $file)
}

function Assert-MinSize {
    param(
        [string]$Path,
        [long]$MinBytes
    )
    Assert-File $Path
    $size = (Get-Item -LiteralPath $Path).Length
    if ($size -lt $MinBytes) {
        throw "File too small ($size < $MinBytes bytes), likely incomplete: $Path"
    }
}

# Real bayer/xtrans safetensors are ~130–160 KiB; LFS pointers are ~130 bytes.
Assert-MinSize (Join-Path $binDir 'config\models\bayer.safetensors') 10240
Assert-MinSize (Join-Path $binDir 'config\models\xtrans.safetensors') 10240

if ($RequireFilmPrintResources) {
    $filmPrintDir = Join-Path $binDir 'config\film_print'
    & (Join-Path $PSScriptRoot 'msvc_env.cmd') "-DALCEDO_FILM_PRINT_RESOURCE_DIR=$filmPrintDir" `
        -P (Join-Path $PSScriptRoot 'cmake\verify_film_print_resources.cmake')
    if ($LASTEXITCODE -ne 0) { throw 'Installed film print resource verification failed.' }
}

# Vulkan is the only backend (#1408). The package holds no file of the CUDA and OpenCL backends,
# which the build leaves out since #1413: no first-party backend DLL, no CUDA or OpenCL runtime
# library, no OpenCV CUDA module, and no OpenCL program source, in any folder of the tree.
$retiredBackendPatterns = @(
    '*cuda*',
    'cublas*.dll',
    'cufft*.dll',
    'curand*.dll',
    'cusolver*.dll',
    'cusparse*.dll',
    'nvrtc*.dll',
    'nvjpeg*.dll',
    'npp*64_*.dll',
    'OpenCL.dll',
    'OpenClContext.dll',
    'OpenClProgramLibrary.dll',
    '*.cl'
)
$retiredBackendFiles = @(
    Get-ChildItem -LiteralPath $installRoot -File -Recurse -ErrorAction SilentlyContinue | Where-Object {
        $name = $_.Name
        @($retiredBackendPatterns | Where-Object { $name -like $_ }).Count -gt 0
    }
)
if ($retiredBackendFiles) {
    throw "Files of the CUDA or OpenCL backend are in the install tree: $($retiredBackendFiles.FullName -join ', ')"
}
$openClSourceDir = Join-Path $binDir 'opencl'
if (Test-Path -LiteralPath $openClSourceDir) {
    throw "The OpenCL program sources are in the install tree: $openClSourceDir"
}

if (-not $SkipVulkanAssetCheck) {
    # The kernel folder next to the executable must have its asset list: without it the
    # application reads the kernel folder of the build computer, which a user PC does not have.
    Assert-File (Join-Path $binDir 'VulkanContext.dll')
    $vulkanKernelDir = Join-Path $binDir 'vulkan'
    Assert-File (Join-Path $vulkanKernelDir 'runtime-assets.sha256')
    Assert-AnyFile -Directory $vulkanKernelDir -Filter '*.spv'
    Assert-AnyFile -Directory $vulkanKernelDir -Filter '*.kernels'
    # The application runs this program as the Vulkan start check (#1302) before a Vulkan start.
    $gpuCheck = Join-Path $binDir 'alcedo-gpu-check.exe'
    Assert-File $gpuCheck

    # The Vulkan loader (vulkan-1.dll) comes with the GPU driver; the package does not ship it.
    $systemVulkanLoader = Join-Path $env:SystemRoot 'System32\vulkan-1.dll'
    if (-not (Test-Path -LiteralPath $systemVulkanLoader -PathType Leaf)) {
        Write-Host "[alcedo] Warning: vulkan-1.dll not found in System32. This computer cannot run the Vulkan check; a user PC without it cannot start AltRaw." -ForegroundColor Yellow
    } else {
        $savedGpuPath = $env:Path
        try {
            $env:Path = "$env:SystemRoot\System32;$env:SystemRoot"
            # stdout only: Windows PowerShell 5.1 turns redirected stderr lines into errors under Stop.
            $vulkanOutput = & $gpuCheck --vulkan
            $vulkanExit = $LASTEXITCODE
        } finally {
            $env:Path = $savedGpuPath
        }
        $vulkanText = ($vulkanOutput | Out-String)
        if ($vulkanExit -ne 0) { throw "Installed Vulkan kernel check failed: $vulkanText" }
        # The check must have read the packaged folder, not the build folder of this computer.
        $expectedFolder = "kernels=$vulkanKernelDir"
        if ($vulkanText.IndexOf($expectedFolder, [StringComparison]::OrdinalIgnoreCase) -lt 0) {
            throw "Installed Vulkan kernel check did not use the packaged kernel folder ($expectedFolder): $vulkanText"
        }
        Write-Host (($vulkanText -split "`n") | Where-Object { $_ -match 'Vulkan device=|gpu.kernels.ok' })
    }
}

# The app icon is the hand-made ICO of the Porcelain package: the EXE resource and the sidecar of
# the shortcuts must hold it unchanged. A sidecar of a retired mark means a stale install tree.
$exeIconScript = Join-Path $PSScriptRoot 'verify_windows_exe_icon.ps1'
$committedIco = (Resolve-Path -LiteralPath (
    Join-Path $PSScriptRoot '..\altraw\src\config\ICON\AltRaw-Porcelain\Windows\AltRaw.ico'
)).Path
& $exeIconScript -Exe (Join-Path $binDir 'alcedo_main.exe') -Ico $committedIco
if ($LASTEXITCODE -ne 0) {
    throw "Windows EXE PE icon does not match the committed ICO."
}
$shortcutIco = Join-Path $binDir 'altraw_porcelain.ico'
if ((Get-FileHash -LiteralPath $shortcutIco).Hash -ne (Get-FileHash -LiteralPath $committedIco).Hash) {
    throw "The shortcut icon is not the committed ICO: $shortcutIco"
}
foreach ($retiredIco in @('alcedo_studio_ao.ico', 'alcedo_studio_or.ico', 'alcedo_icon.ico')) {
    $retiredPath = Join-Path $binDir $retiredIco
    if (Test-Path -LiteralPath $retiredPath) {
        throw "A retired app icon is in the install tree: $retiredPath"
    }
}

function Assert-FileContains {
    param(
        [string]$Path,
        [string]$Needle
    )
    Assert-File $Path
    $text = Get-Content -LiteralPath $Path -Raw -Encoding UTF8
    if ($null -eq $text -or $text.IndexOf($Needle) -lt 0) {
        throw "Required notice text '$Needle' is missing from: $Path"
    }
}

$noticeDir = Join-Path $binDir 'third_party_licenses'
Assert-File (Join-Path $binDir 'LICENSE')
Assert-File (Join-Path $binDir 'NOTICE')
Assert-File (Join-Path $binDir 'THIRD_PARTY_NOTICE.txt')
Assert-Directory $noticeDir
Assert-FileContains -Path (Join-Path $binDir 'NOTICE') -Needle 'QuickQanava'
Assert-FileContains -Path (Join-Path $binDir 'THIRD_PARTY_NOTICE.txt') -Needle 'QuickQanava'
Assert-FileContains -Path (Join-Path $binDir 'THIRD_PARTY_NOTICE.txt') -Needle 'bezier'
Assert-FileContains `
    -Path (Join-Path $noticeDir 'QuickQanava-licence.txt') `
    -Needle 'Redistributions in binary form must reproduce'
Assert-FileContains `
    -Path (Join-Path $noticeDir 'QuickQanava-bezier-LICENSE.txt') `
    -Needle 'MIT License'
Assert-FileContains `
    -Path (Join-Path $noticeDir 'QuickQanava-bezier-LICENSE.txt') `
    -Needle 'Permission is hereby granted'

Assert-FileContains -Path (Join-Path $binDir 'NOTICE') -Needle 'Tabler Icons'
Assert-FileContains -Path (Join-Path $binDir 'THIRD_PARTY_NOTICE.txt') -Needle 'Tabler Icons'
Assert-FileContains `
    -Path (Join-Path $binDir 'THIRD_PARTY_NOTICE.txt') `
    -Needle 'third_party_licenses/Tabler-Icons-LICENSE.txt'
Assert-FileContains -Path (Join-Path $noticeDir 'Tabler-Icons-LICENSE.txt') -Needle 'MIT License'
Assert-FileContains `
    -Path (Join-Path $noticeDir 'Tabler-Icons-LICENSE.txt') `
    -Needle 'Copyright (c) 2020-2026 Pawe'
Assert-FileContains `
    -Path (Join-Path $noticeDir 'Tabler-Icons-LICENSE.txt') `
    -Needle 'The above copyright notice and this permission notice shall be included'
Assert-FileContains `
    -Path (Join-Path $noticeDir 'Tabler-Icons-LICENSE.txt') `
    -Needle 'THE SOFTWARE IS PROVIDED "AS IS"'

$mainExe = Join-Path $binDir 'alcedo_main.exe'
$qmlStdoutPath = Join-Path $installRoot 'qml_import_probe_stdout.txt'
$qmlStderrPath = Join-Path $installRoot 'qml_import_probe_stderr.txt'
$qmlProbe = Start-Process -FilePath $mainExe -ArgumentList '--verify-qml-imports' `
    -WorkingDirectory $binDir -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $qmlStdoutPath `
    -RedirectStandardError $qmlStderrPath
$qmlStdout = Get-Content -LiteralPath $qmlStdoutPath -Raw -ErrorAction SilentlyContinue
$qmlStderr = Get-Content -LiteralPath $qmlStderrPath -Raw -ErrorAction SilentlyContinue
$qmlOutput = "$qmlStdout`n$qmlStderr"
if ($qmlProbe.ExitCode -ne 0) {
    throw "Installed alcedo_main.exe --verify-qml-imports exited $($qmlProbe.ExitCode): $qmlOutput"
}
if ($qmlOutput -notmatch 'qml\.imports\.ok=QuickQanava') {
    throw "Installed alcedo_main.exe did not report a QuickQanava QML import: $qmlOutput"
}

# alcedo-cli must run with only the Windows directories on PATH, so that it and alcedo_main.exe
# load their DLLs from the install tree. `session start` finds alcedo_main.exe beside alcedo-cli.
$cliExe = Join-Path $binDir 'alcedo-cli.exe'
$cliProbeDir = Join-Path ([System.IO.Path]::GetTempPath()) "alcedo_cli_probe_$PID"
$cliSessionDir = Join-Path $cliProbeDir 'sessions'
$cliSettingsDir = Join-Path $cliProbeDir 'settings'
$cliProjectDir = Join-Path $cliProbeDir 'project'
New-Item -ItemType Directory -Force -Path $cliProjectDir | Out-Null
$cliSessionArgs = @('--session-dir', $cliSessionDir, '--session', 'install_probe')
$savedPath = $env:Path
# Windows PowerShell 5.1 turns stderr lines of a native program into errors; read them as text.
$savedErrorAction = $ErrorActionPreference
try {
    $ErrorActionPreference = 'Continue'
    $env:Path = "$env:SystemRoot\System32;$env:SystemRoot"
    $cliHelp = & $cliExe help 2>&1 | Out-String
    $cliHelpExit = $LASTEXITCODE
    $cliStart = & $cliExe @cliSessionArgs session start --headless `
        --create "$cliProjectDir,install_probe" --settings-dir $cliSettingsDir 2>&1 | Out-String
    $cliStartExit = $LASTEXITCODE
    $cliStop = ''
    $cliStopExit = 0
    $cliFilmExit = 0
    $cliFilm = ''
    if ($cliStartExit -eq 0) {
        if ($RequireFilmPrintResources) {
            $cliFilm = & $cliExe @cliSessionArgs --json call film.list 2>&1 | Out-String
            $cliFilmExit = $LASTEXITCODE
        }
        $cliStop = & $cliExe @cliSessionArgs session stop 2>&1 | Out-String
        $cliStopExit = $LASTEXITCODE
    }
} finally {
    $env:Path = $savedPath
    $ErrorActionPreference = $savedErrorAction
}
if ($cliHelpExit -ne 0 -or $cliHelp -notmatch 'Usage: alcedo-cli') {
    throw "Installed alcedo-cli.exe help exited $cliHelpExit with a clean PATH: $cliHelp"
}
if ($cliStartExit -ne 0) {
    throw "Installed alcedo-cli.exe could not start a headless session (exit $cliStartExit): $cliStart"
}
if ($cliStopExit -ne 0) {
    throw "Installed alcedo-cli.exe could not stop the headless session (exit $cliStopExit): $cliStop"
}
if ($RequireFilmPrintResources) {
    if ($cliFilmExit -ne 0) { throw "Installed film.list failed: $cliFilm" }
    $filmList = $cliFilm | ConvertFrom-Json
    if ($filmList.total -lt 1 -or $null -eq $filmList.warnings -or $filmList.warnings.Count -ne 0) {
        throw "Installed film.list did not load the film resources: $cliFilm"
    }
    Write-Host "[alcedo] Installed film resources loaded: $($filmList.total) catalog entries."
}
Remove-Item -LiteralPath $cliProbeDir -Recurse -Force -ErrorAction SilentlyContinue

Write-Host "[alcedo] Windows install tree verification passed: $binDir" -ForegroundColor Green
