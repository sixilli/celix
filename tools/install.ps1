<#
.SYNOPSIS
Downloads, verifies, and installs a celix release archive on Windows.

.DESCRIPTION
Fetches the latest (or specified) celix release zip for Windows x86_64 from
GitHub Releases, verifies its SHA-256 checksum, unpacks it into
%LOCALAPPDATA%\Programs\celix (or -Prefix), and adds that directory to the
user's PATH (unless -NoPath is passed). User settings in %APPDATA%\celix are
left untouched.

.EXAMPLE
irm https://raw.githubusercontent.com/sixilli/celix/main/tools/install.ps1 | iex

.EXAMPLE
.\tools\install.ps1 -Version 0.0.1 -Prefix "$env:LOCALAPPDATA\Programs\celix"
#>
[CmdletBinding()]
param(
    [string]$Version = $env:CELIX_VERSION,
    [string]$Prefix = $env:CELIX_PREFIX,
    [string]$Repo = $env:CELIX_REPO,
    [switch]$NoPath
)

$ErrorActionPreference = 'Stop'

if (-not $Repo) { $Repo = 'sixilli/celix' }
if (-not $Prefix) { $Prefix = Join-Path $env:LOCALAPPDATA 'Programs\celix' }

if (-not [Environment]::Is64BitOperatingSystem -or $env:PROCESSOR_ARCHITECTURE -ne 'AMD64') {
    throw "Prebuilt Windows archives are published for x86_64 (AMD64); build from source on $env:PROCESSOR_ARCHITECTURE."
}

# Ensure TLS 1.2+ on Windows PowerShell 5.1.
try {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 -bor [Net.SecurityProtocolType]::Tls13
} catch {
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
}

function Resolve-LatestVersion([string]$Repository) {
    $url = "https://github.com/$Repository/releases/latest"
    $req = [System.Net.HttpWebRequest]::Create($url)
    $req.AllowAutoRedirect = $false
    $req.UserAgent = 'celix-installer'
    $resp = $req.GetResponse()
    try {
        $loc = $resp.Headers['Location']
    } finally {
        $resp.Close()
    }
    if ($loc -match '/tag/v?([^/]+)$') {
        return $Matches[1]
    }
    throw "Could not determine latest release from $url (pass -Version <ver>)."
}

if (-not $Version) {
    $Version = Resolve-LatestVersion $Repo
} else {
    $Version = $Version.TrimStart('v')
}

$archive = "celix-$Version-windows-x86_64.zip"
$baseUrl = "https://github.com/$Repo/releases/download/v$Version"
$tmp = Join-Path ([System.IO.Path]::GetTempPath()) ("celix-install-" + [Guid]::NewGuid().ToString('N'))

try {
    New-Item -ItemType Directory -Force -Path $tmp | Out-Null
    $zipPath = Join-Path $tmp $archive
    $shaPath = Join-Path $tmp "$archive.sha256"

    Write-Host "Downloading $archive..."
    Invoke-WebRequest -UseBasicParsing -Uri "$baseUrl/$archive" -OutFile $zipPath
    Invoke-WebRequest -UseBasicParsing -Uri "$baseUrl/$archive.sha256" -OutFile $shaPath

    Write-Host "Verifying SHA-256 checksum..."
    $expected = ((Get-Content -Raw $shaPath).Trim() -split '\s+')[0].ToLowerInvariant()
    $actual = (Get-FileHash -Algorithm SHA256 -Path $zipPath).Hash.ToLowerInvariant()
    if (-not $expected -or $actual -ne $expected) {
        throw "SHA-256 mismatch for $archive (expected $expected, got $actual)."
    }

    $stage = Join-Path $tmp 'unpacked'
    Expand-Archive -Path $zipPath -DestinationPath $stage -Force
    $inner = Get-ChildItem -Path $stage -Directory | Select-Object -First 1
    if (-not $inner) {
        throw "Unexpected archive layout in $archive."
    }

    Write-Host "Installing into $Prefix..."
    if (Test-Path $Prefix) {
        Remove-Item -Recurse -Force $Prefix
    }
    New-Item -ItemType Directory -Force -Path $Prefix | Out-Null
    Copy-Item -Path (Join-Path $inner.FullName '*') -Destination $Prefix -Recurse -Force

    if (-not $NoPath) {
        $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
        $entries = @()
        if ($userPath) {
            $entries = $userPath -split ';' | Where-Object { $_ }
        }
        $normPrefix = $Prefix.TrimEnd('\')
        $already = $entries | Where-Object { $_.TrimEnd('\') -ieq $normPrefix }
        if (-not $already) {
            $newUserPath = if ($userPath) { "$userPath;$Prefix" } else { $Prefix }
            [Environment]::SetEnvironmentVariable('Path', $newUserPath, 'User')
            Write-Host "Added $Prefix to your user PATH."
        }
        if (-not (($env:Path -split ';') | Where-Object { $_.TrimEnd('\') -ieq $normPrefix })) {
            $env:Path = "$env:Path;$Prefix"
        }
    }

    & (Join-Path $Prefix 'cx.exe') --version
    Write-Host 'Installed! Run "cx --health" to check optional tools (open a new terminal if PATH was updated).'
} finally {
    if (Test-Path $tmp) {
        Remove-Item -Recurse -Force -ErrorAction SilentlyContinue $tmp
    }
}
