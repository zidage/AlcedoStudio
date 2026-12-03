#requires -Version 5.1
<#
.SYNOPSIS
    Build Windows installer packages (WiX MSI / NSIS EXE) for Alcedo Studio.
.DESCRIPTION
    This script automates the CMake install + CPack workflow on Windows.
    It detects available packaging tools and prints installation hints if they are missing.
    Build numbers increment after each successful package. Pass -BuildNumber to override.
    Run from the repository root.
.EXAMPLE
    .\scripts\package_windows.ps1 -BuildDir build\release -Preset win_release
#>
param(
    [string]$BuildDir = "$PSScriptRoot\..\build\release",
    [string]$Preset = "win_release",
    [string]$QtPrefix = "D:/Qt/6.9.3/msvc2022_64/lib/cmake",
    [string]$PackageOutDir = "$PSScriptRoot\..\build\release\package",
    [string]$DuckDbVssExtension = $env:ALCEDO_DUCKDB_VSS_EXTENSION,
    [string]$DuckDbFtsExtension = $env:ALCEDO_DUCKDB_FTS_EXTENSION,
    [bool]$RequireOpenCLAssets = $true,
    [bool]$RequireVulkanAssets = $true,
    [ValidateRange(0, [long]::MaxValue)][long]$BuildNumber = 0,
    [ValidateSet('stable','beta')][string]$Channel = 'stable',
    # Output directory of build_product_resources.py of alcedo-film-lab. Required: the editor can
    # select the film print, and a render stops with an error when the resources are missing.
    # Default: ALCEDO_FILM_PRINT_RESOURCE_DIR, then the directory in the CMake cache of -BuildDir.
    [string]$FilmPrintResourceDir = $env:ALCEDO_FILM_PRINT_RESOURCE_DIR
)

$ErrorActionPreference = 'Stop'
$repoRoot = Resolve-Path "$PSScriptRoot\.."
$BuildDir = [IO.Path]::GetFullPath($BuildDir)
$PackageOutDir = [IO.Path]::GetFullPath($PackageOutDir)
if (-not $FilmPrintResourceDir) {
    # The directory of the last configure of this build tree. The verification below reads its
    # schema, so an outdated directory stops the script.
    $cachePath = Join-Path $BuildDir 'CMakeCache.txt'
    if (Test-Path -LiteralPath $cachePath) {
        $cacheLine = Select-String -LiteralPath $cachePath `
            -Pattern '^ALCEDO_FILM_PRINT_RESOURCE_DIR:[A-Z]+=(.+)$' | Select-Object -First 1
        if ($cacheLine) {
            $FilmPrintResourceDir = $cacheLine.Matches[0].Groups[1].Value.Trim()
            Write-Host "Film print resources of the CMake cache of ${BuildDir}: $FilmPrintResourceDir"
        }
    }
}
if (-not $FilmPrintResourceDir) {
    throw "Film print resources are required: pass -FilmPrintResourceDir DIR or set ALCEDO_FILM_PRINT_RESOURCE_DIR. build_product_resources.py of alcedo-film-lab makes the directory."
}
Set-Location -LiteralPath $repoRoot

& (Join-Path $repoRoot 'scripts\msvc_env.cmd') "-DALCEDO_FILM_PRINT_RESOURCE_DIR=$FilmPrintResourceDir" `
    -P (Join-Path $repoRoot 'scripts\cmake\verify_film_print_resources.cmake')
if ($LASTEXITCODE -ne 0) { throw 'Input film print resource verification failed.' }

function Invoke-BuildNumberState {
    param([ValidateSet('resolve','commit')][string]$Mode)

    $stateScript = Join-Path $repoRoot "scripts\update\build_number_state.cmake"
    $cmakeArgs = @(
        "-DALCEDO_BUILD_NUMBER_MODE=$Mode",
        "-DALCEDO_REPO_ROOT=$($repoRoot.Path.Replace('\', '/'))",
        "-DALCEDO_BUILD_DIR=$($BuildDir.Replace('\', '/'))",
        "-DALCEDO_BUILD_PLATFORM=windows",
        "-DALCEDO_BUILD_NUMBER_OVERRIDE=$BuildNumber",
        '-P',
        $stateScript
    )
    & (Join-Path $repoRoot "scripts\msvc_env.cmd") @cmakeArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to $Mode the Windows package build number."
    }
}

# publish_update.py refuses a package whose recorded commit differs from the manifest commit,
# so a package from another checkout or from uncommitted changes cannot be published.
$packagedCommit = (& git -C $repoRoot.Path rev-parse HEAD).Trim()
if ($LASTEXITCODE -ne 0) {
    throw "git rev-parse HEAD failed."
}
if (& git -C $repoRoot.Path status --porcelain) {
    $packagedCommit = "$packagedCommit-dirty"
}

Invoke-BuildNumberState -Mode resolve
$pendingBuildNumberFile = Join-Path $repoRoot "build\tmp\update-build-number\windows.pending.txt"
$resolvedBuildNumberText = (Get-Content -LiteralPath $pendingBuildNumberFile -Raw).Trim()
$resolvedBuildNumber = 0L
if (-not [long]::TryParse($resolvedBuildNumberText, [ref]$resolvedBuildNumber) -or
    $resolvedBuildNumber -lt 1) {
    throw "Resolved Windows package build number is invalid: '$resolvedBuildNumberText'"
}

function Test-CommandAvailable {
    param([string]$Name)
    return ($null -ne (Get-Command $Name -ErrorAction SilentlyContinue))
}

$hasWix = (Test-CommandAvailable "candle.exe") -and (Test-CommandAvailable "light.exe")
$hasNsis = Test-CommandAvailable "makensis.exe"
if (-not $hasNsis) {
    throw "NSIS is required to create the Windows .exe used by automatic updates. Install NSIS and ensure makensis.exe is on PATH. ZIP fallback packages are disabled."
}

function Resolve-DuckDbExtension {
    param(
        [Parameter(Mandatory = $true)][string]$ExtensionName,
        [Parameter(Mandatory = $true)][string]$FileName,
        [string]$ConfiguredPath,
        [string]$FallbackPath
    )

    if (-not [string]::IsNullOrWhiteSpace($ConfiguredPath)) {
        if (-not (Test-Path -LiteralPath $ConfiguredPath -PathType Leaf)) {
            throw "$ExtensionName DuckDB extension path does not exist: $ConfiguredPath"
        }
        return (Resolve-Path -LiteralPath $ConfiguredPath).Path
    }

    if (-not [string]::IsNullOrWhiteSpace($FallbackPath) -and
        (Test-Path -LiteralPath $FallbackPath -PathType Leaf)) {
        return (Resolve-Path -LiteralPath $FallbackPath).Path
    }

    if (-not (Test-CommandAvailable "duckdb")) {
        throw "DuckDB CLI is required to prepare the $ExtensionName extension. Install DuckDB or pass -DuckDb$($ExtensionName.Substring(0,1).ToUpper())$($ExtensionName.Substring(1))Extension."
    }

    $extensionRoot = Join-Path $BuildDir "duckdb_extensions"
    New-Item -ItemType Directory -Force -Path $extensionRoot | Out-Null

    $sqlExtensionRoot = $extensionRoot.Replace("'", "''")
    & duckdb -c "SET extension_directory='$sqlExtensionRoot'; INSTALL $ExtensionName;" | Out-Null
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to install DuckDB $ExtensionName extension."
    }

    $installed = Get-ChildItem -Path $extensionRoot -Filter $FileName -Recurse -File |
        Select-Object -First 1
    if (-not $installed) {
        throw "Failed to locate installed $FileName under $extensionRoot."
    }

    return $installed.FullName
}

Write-Host "========================================" -ForegroundColor Cyan
Write-Host "  Alcedo Studio Windows Packager" -ForegroundColor Cyan
Write-Host "========================================" -ForegroundColor Cyan
Write-Host ""

$repoDuckDbExtensionDir = Join-Path $repoRoot "alcedo_studio\third_party\libduckdb-windows\extensions"
$repoVssExtension = Join-Path $repoDuckDbExtensionDir "vss.duckdb_extension"
$repoFtsExtension = Join-Path $repoDuckDbExtensionDir "fts.duckdb_extension"
$resolvedDuckDbVssExtension = Resolve-DuckDbExtension `
    -ExtensionName "vss" `
    -FileName "vss.duckdb_extension" `
    -ConfiguredPath $DuckDbVssExtension `
    -FallbackPath $repoVssExtension
$resolvedDuckDbFtsExtension = Resolve-DuckDbExtension `
    -ExtensionName "fts" `
    -FileName "fts.duckdb_extension" `
    -ConfiguredPath $DuckDbFtsExtension `
    -FallbackPath $repoFtsExtension

Write-Host "DuckDB VSS extension: $resolvedDuckDbVssExtension" -ForegroundColor Gray
Write-Host "DuckDB FTS extension: $resolvedDuckDbFtsExtension" -ForegroundColor Gray
Write-Host "Update build number: $resolvedBuildNumber" -ForegroundColor Gray
Write-Host ""

# ------------------------------------------------------------------
# 1. Configure (re-run to pick up new packaging tools like WiX/NSIS)
# ------------------------------------------------------------------
Write-Host "Configuring CMake with preset '$Preset' ..." -ForegroundColor Yellow
$configureCmd = "cmd /c `"$repoRoot\scripts\msvc_env.cmd`" --preset $Preset -B `"$BuildDir`" -DCMAKE_INSTALL_PREFIX=`"$repoRoot\build\install`" -DCMAKE_PREFIX_PATH=`"$QtPrefix`" -DALCEDO_DUCKDB_VSS_EXTENSION=`"$resolvedDuckDbVssExtension`" -DALCEDO_DUCKDB_FTS_EXTENSION=`"$resolvedDuckDbFtsExtension`" -DALCEDO_UPDATE_ALLOW_INSTALL=ON -DALCEDO_UPDATE_CHANNEL=$Channel -DALCEDO_BUILD_NUMBER=$resolvedBuildNumber -DALCEDO_FILM_PRINT_RESOURCE_DIR=`"$FilmPrintResourceDir`""
Write-Host "> $configureCmd"
Invoke-Expression $configureCmd
if ($LASTEXITCODE -ne 0) {
    throw "CMake configuration failed."
}

# ------------------------------------------------------------------
# 2. Build, then install the application component into a fresh tree
# ------------------------------------------------------------------
Write-Host "Building ..." -ForegroundColor Yellow
$buildCmd = "cmd /c `"$repoRoot\scripts\msvc_env.cmd`" --build $BuildDir --parallel 4"
Write-Host "> $buildCmd"
Invoke-Expression $buildCmd
if ($LASTEXITCODE -ne 0) {
    throw "Build failed."
}

# Verify exactly what CPack packages: the application component (bundled gRPC/RE2
# development files are a separate component), installed without stale files left
# by earlier installs.
$installDir = Join-Path $repoRoot "build\install"
if (Test-Path -LiteralPath $installDir) {
    Write-Host "Removing previous install tree: $installDir" -ForegroundColor Gray
    Remove-Item -LiteralPath $installDir -Recurse -Force
}
Write-Host "Installing application component ..." -ForegroundColor Yellow
$installCmd = "cmd /c `"$repoRoot\scripts\msvc_env.cmd`" --install $BuildDir --component Unspecified"
Write-Host "> $installCmd"
Invoke-Expression $installCmd
if ($LASTEXITCODE -ne 0) {
    throw "Install failed."
}

# ------------------------------------------------------------------
# 3. Verify install tree
# ------------------------------------------------------------------
Write-Host "Verifying install tree ..." -ForegroundColor Yellow
$verifyScript = Join-Path $repoRoot "scripts\verify_windows_install_tree.ps1"
function Invoke-InstallTreeVerification {
    param([string]$Directory)
    $verifyArgs = @('-ExecutionPolicy', 'Bypass', '-File', $verifyScript, '-InstallDir', $Directory)
    if (-not $RequireOpenCLAssets) { $verifyArgs += '-SkipOpenCLAssetCheck' }
    if (-not $RequireVulkanAssets) { $verifyArgs += '-SkipVulkanAssetCheck' }
    $verifyArgs += '-RequireFilmPrintResources'
    & powershell @verifyArgs
    if ($LASTEXITCODE -ne 0) { throw "Install tree verification failed: $Directory" }
}
Invoke-InstallTreeVerification -Directory $installDir

# ------------------------------------------------------------------
# 4. Run CPack
# ------------------------------------------------------------------
New-Item -ItemType Directory -Force -Path $PackageOutDir | Out-Null
$legacyZipPackages = Get-ChildItem -LiteralPath $PackageOutDir `
    -Filter "AlcedoStudio-*-Windows-*.zip" -File -ErrorAction SilentlyContinue
foreach ($legacyZipPackage in $legacyZipPackages) {
    Write-Host "Removing legacy Windows ZIP: $($legacyZipPackage.Name)" -ForegroundColor Gray
    Remove-Item -LiteralPath $legacyZipPackage.FullName -Force
}
$cpackConfig = Get-Content -LiteralPath "$BuildDir\CPackConfig.cmake" -Raw
if ($cpackConfig -notmatch '(?m)^set\(CPACK_PACKAGE_FILE_NAME "([^"]+)"\)') {
    throw "CPACK_PACKAGE_FILE_NAME was not found in $BuildDir\CPackConfig.cmake."
}
$updatePackage = Join-Path $PackageOutDir "$($Matches[1]).exe"
$packagedCommitFile = "$updatePackage.commit"
Remove-Item -LiteralPath $packagedCommitFile -Force -ErrorAction SilentlyContinue
$stagingRoot = [IO.Path]::GetFullPath((Join-Path $PackageOutDir '_CPack_Packages'))
if ([IO.Path]::GetDirectoryName($stagingRoot).TrimEnd('\', '/') -ne $PackageOutDir.TrimEnd('\', '/')) {
    throw "CPack staging path is outside the package output directory: $stagingRoot"
}
if (Test-Path -LiteralPath $stagingRoot) {
    Remove-Item -LiteralPath $stagingRoot -Recurse -Force
}
Write-Host "Running CPack ..." -ForegroundColor Yellow
$cpackCmd = "cpack --config `"$BuildDir\CPackConfig.cmake`" -B `"$PackageOutDir`""
Write-Host "> $cpackCmd"
Invoke-Expression $cpackCmd
if ($LASTEXITCODE -ne 0) {
    throw "CPack failed."
}

# CPack runs its own install step. Verify that payload as well as build/install.
$stagedExecutables = @(Get-ChildItem -LiteralPath $stagingRoot `
    -Filter 'alcedo_main.exe' -Recurse -File)
if ($stagedExecutables.Count -eq 0) { throw 'CPack produced no application staging tree.' }
foreach ($stagedExe in $stagedExecutables) {
    Invoke-InstallTreeVerification -Directory $stagedExe.Directory.Parent.FullName
}

# ------------------------------------------------------------------
# 5. Report results
# ------------------------------------------------------------------
Write-Host ""
Write-Host "========================================" -ForegroundColor Green
Write-Host "  Packaging Complete" -ForegroundColor Green
Write-Host "========================================" -ForegroundColor Green

$packages = Get-ChildItem -Path "$PackageOutDir\*" -Include *.msi,*.exe
if ($packages) {
    foreach ($pkg in $packages) {
        $sizeMB = [math]::Round($pkg.Length / 1MB, 2)
        Write-Host "  Generated: $($pkg.Name) ($sizeMB MB)" -ForegroundColor Green
    }
} else {
    throw "No package files were generated in $PackageOutDir."
}

if ((& git -C $repoRoot.Path rev-parse HEAD).Trim() -ne ($packagedCommit -replace '-dirty$', '')) {
    throw "HEAD changed while packaging from $packagedCommit; package again."
}
if (Test-Path -LiteralPath $updatePackage) {
    Set-Content -LiteralPath $packagedCommitFile -Value $packagedCommit -Encoding ascii
} else {
    Write-Warning "NSIS update package not generated ($updatePackage); publish_update.py needs it."
}
Write-Host "  Packaged commit: $packagedCommit" -ForegroundColor Green
if ($packagedCommit.EndsWith('-dirty')) {
    Write-Warning "The worktree had uncommitted changes. publish_update.py will refuse this package."
}

# Only consume the number after configure, build, install verification, CPack,
# and package discovery all succeeded. A failed run keeps the pending number so
# a retry rebuilds the same package identity.
Invoke-BuildNumberState -Mode commit

Write-Host ""

# ------------------------------------------------------------------
# 6. Tooling hints
# ------------------------------------------------------------------
if (-not $hasWix) {
    Write-Host "Optional WiX MSI package was skipped. To enable it, install:" -ForegroundColor Yellow
    Write-Host "  WiX Toolset v3.11 (MSI):" -ForegroundColor White
    Write-Host "    https://github.com/wixtoolset/wix3/releases/tag/wix3112rtm"
    Write-Host "    Install and ensure candle.exe / light.exe are on PATH."
} else {
    Write-Host "WiX detected   : MSI package enabled" -ForegroundColor Green
}
Write-Host "NSIS detected  : EXE package enabled" -ForegroundColor Green

Write-Host ""
