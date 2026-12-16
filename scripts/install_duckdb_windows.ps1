#requires -Version 5.1
<#
.SYNOPSIS
    Install the pinned DuckDB release that Windows builds link and package.
.DESCRIPTION
    Downloads the official libduckdb and CLI archives of the pinned release, checks their SHA-256,
    and copies duckdb.dll, duckdb.lib, the headers, and duckdb.exe into -Destination. The pinned
    CLI installs the FTS extension into -Destination\extensions. The VSS extension is in Git; the
    script loads both extensions with the pinned CLI to check that they match the runtime.

    macOS CI (.github/workflows/cpp-ci.yml) and the Linux AppImage setup
    (scripts/setup_linux_appimage_build_ubuntu2204.sh) pin the same release. Project saves write
    DuckDB storage version v1.5.0, so the runtime must be 1.5.0 or later.

    Close Alcedo Studio and test executables first: Windows keeps a loaded duckdb.dll locked.
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File scripts/install_duckdb_windows.ps1
#>
param(
    [string]$Destination = "$PSScriptRoot\..\alcedo_studio\third_party\libduckdb-windows"
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

$duckDbVersion = 'v1.5.6'
$releaseUrl = "https://github.com/duckdb/duckdb/releases/download/$duckDbVersion"
$archives = @(
    @{ Name = 'libduckdb-windows-amd64.zip'; Sha256 = '44cf59583f9951d2cb09b1bf115a63ecb2d8901e363903029d86c7d8683fe96a' },
    @{ Name = 'duckdb_cli-windows-amd64.zip'; Sha256 = '798eae475d07c645ff3b914f7b0e676d06502b5412dd7552638fafed81f9e916' }
)
$runtimeFiles = @('duckdb.dll', 'duckdb.lib', 'duckdb.h', 'duckdb.hpp', 'duckdb_extension.h', 'duckdb.exe')

function ConvertTo-SqlLiteral([string]$Value) {
    return "'" + $Value.Replace('\', '/').Replace("'", "''") + "'"
}

function Invoke-DuckDbCli([string]$Cli, [string]$Sql) {
    $output = & $Cli -c $Sql 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "duckdb -c `"$Sql`" failed:`n$($output -join "`n")"
    }
    return $output
}

$Destination = [IO.Path]::GetFullPath($Destination)
$extensionDir = Join-Path $Destination 'extensions'
$workDir = Join-Path ([IO.Path]::GetTempPath()) ("alcedo-duckdb-$duckDbVersion-" + [Guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $workDir | Out-Null
try {
    foreach ($archive in $archives) {
        $archivePath = Join-Path $workDir $archive.Name
        Write-Host "Downloading $($archive.Name) $duckDbVersion" -ForegroundColor Gray
        Invoke-WebRequest -UseBasicParsing -Uri "$releaseUrl/$($archive.Name)" -OutFile $archivePath
        $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $archivePath).Hash.ToLowerInvariant()
        if ($actual -ne $archive.Sha256) {
            throw "SHA-256 of $($archive.Name) is $actual; expected $($archive.Sha256)."
        }
        Expand-Archive -LiteralPath $archivePath -DestinationPath (Join-Path $workDir 'release') -Force
    }

    $releaseDir = Join-Path $workDir 'release'
    $cli = Join-Path $releaseDir 'duckdb.exe'
    $cliVersion = (Invoke-DuckDbCli $cli 'SELECT version();' | Out-String)
    if ($cliVersion -notmatch [regex]::Escape($duckDbVersion)) {
        throw "The downloaded CLI reports a version other than ${duckDbVersion}:`n$cliVersion"
    }

    $ftsInstallDir = Join-Path $workDir 'extensions'
    Invoke-DuckDbCli $cli "SET extension_directory=$(ConvertTo-SqlLiteral $ftsInstallDir); INSTALL fts;" | Out-Null
    $ftsExtension = Get-ChildItem -LiteralPath $ftsInstallDir -Recurse -Filter 'fts.duckdb_extension' |
        Select-Object -First 1
    if (-not $ftsExtension) {
        throw "INSTALL fts did not write fts.duckdb_extension under $ftsInstallDir."
    }

    New-Item -ItemType Directory -Force -Path $extensionDir | Out-Null
    foreach ($file in $runtimeFiles) {
        Copy-Item -LiteralPath (Join-Path $releaseDir $file) -Destination (Join-Path $Destination $file) -Force
    }
    Copy-Item -LiteralPath $ftsExtension.FullName -Destination (Join-Path $extensionDir 'fts.duckdb_extension') -Force

    # The archives keep their release dates. The build copies duckdb.dll when it is newer than
    # the copy stamp of a target, so give the installed files the install time.
    $installTime = Get-Date
    foreach ($file in $runtimeFiles) {
        (Get-Item -LiteralPath (Join-Path $Destination $file)).LastWriteTime = $installTime
    }
    (Get-Item -LiteralPath (Join-Path $extensionDir 'fts.duckdb_extension')).LastWriteTime = $installTime

    # LOAD checks the extension signature and the DuckDB version the extension was built for.
    $installedCli = Join-Path $Destination 'duckdb.exe'
    foreach ($extension in @('vss', 'fts')) {
        $extensionPath = Join-Path $extensionDir "$extension.duckdb_extension"
        if (-not (Test-Path -LiteralPath $extensionPath)) {
            throw "$extensionPath is missing. Restore it with git checkout."
        }
        try {
            Invoke-DuckDbCli $installedCli "LOAD $(ConvertTo-SqlLiteral $extensionPath);" | Out-Null
        } catch {
            throw "$extensionPath does not load in DuckDB ${duckDbVersion}. $($_.Exception.Message)"
        }
    }
} finally {
    Remove-Item -LiteralPath $workDir -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host "DuckDB $duckDbVersion installed in $Destination" -ForegroundColor Green
Write-Host 'Rebuild the build tree: the targets copy duckdb.dll and the extensions after the build.' -ForegroundColor Gray
