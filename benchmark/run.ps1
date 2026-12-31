# Recreates the cx vs hx startup benchmark on Windows (PowerShell 5.1+).
# Run from the repository root:
#   powershell -ExecutionPolicy Bypass -File benchmark\run.ps1
param(
    [string]$Cx = "build\msvc-release\cx.exe",
    [string]$Hx = "",
    [int]$Runs = 40,
    [int]$Warmup = 3
)

$ErrorActionPreference = "Stop"

$repoRoot = Split-Path -Parent $PSScriptRoot
Push-Location $repoRoot
try {
    if (-not (Test-Path $Cx)) {
        $cmd = Get-Command cx -ErrorAction SilentlyContinue
        if ($cmd) {
            $Cx = $cmd.Source
        } else {
            throw "cx binary not found at '$Cx'. Build release first or pass -Cx <path>."
        }
    } else {
        $Cx = (Resolve-Path $Cx).Path
    }

    if (-not $Hx) {
        $cmd = Get-Command hx -ErrorAction SilentlyContinue
        if (-not $cmd) {
            throw "hx not found on PATH. Install Helix or pass -Hx <path>."
        }
        $Hx = $cmd.Source
    } else {
        $Hx = (Resolve-Path $Hx).Path
    }

    $outDir = Join-Path $repoRoot "build\benchmark"
    New-Item -ItemType Directory -Force -Path $outDir | Out-Null
    $ptyBench = Join-Path $outDir "pty_bench.exe"
    $ptyObj = Join-Path $outDir "pty_bench.obj"

    Write-Host "Building pty_bench.exe..."
    & tools\msvc.cmd cl /nologo /O2 /W4 "benchmark\pty_bench.c" "/Fe:$ptyBench" "/Fo:$ptyObj"
    if ($LASTEXITCODE -ne 0) { throw "Failed to compile benchmark\pty_bench.c" }

    Write-Host ""
    Write-Host "cx: $Cx ($('{0:N2}' -f ((Get-Item $Cx).Length / 1MB)) MB)"
    Write-Host "hx: $Hx ($('{0:N2}' -f ((Get-Item $Hx).Length / 1MB)) MB)"
    Write-Host ""
    Write-Host "=== ConPTY Time to First Rendered Frame (n=$Runs, warmup=$Warmup) ==="
    Write-Host -NoNewline "cx (empty):       "; & $ptyBench -n $Runs -w $Warmup -m "NOR" -- $Cx
    Write-Host -NoNewline "hx (empty):       "; & $ptyBench -n $Runs -w $Warmup -m "NOR" -- $Hx
    Write-Host -NoNewline "cx (LICENSE):     "; & $ptyBench -n $Runs -w $Warmup -m "Apache License" -- $Cx LICENSE
    Write-Host -NoNewline "hx (LICENSE):     "; & $ptyBench -n $Runs -w $Warmup -m "Apache License" -- $Hx LICENSE
    Write-Host -NoNewline "cx (command.c):   "; & $ptyBench -n $Runs -w $Warmup -m "editor/command.h" -- $Cx src\editor\command.c
    Write-Host -NoNewline "hx (command.c):   "; & $ptyBench -n $Runs -w $Warmup -m "editor/command.h" -- $Hx src\editor\command.c
    Write-Host -NoNewline "cx (README.md):   "; & $ptyBench -n $Runs -w $Warmup -m "selection-first" -- $Cx README.md
    Write-Host -NoNewline "hx (README.md):   "; & $ptyBench -n $Runs -w $Warmup -m "selection-first" -- $Hx README.md

    $startupBench = Join-Path $repoRoot "build\msvc-release\startup_bench.exe"
    if (Test-Path $startupBench) {
        Write-Host ""
        Write-Host "=== Process Exit Floor (--version, n=50) ==="
        & $startupBench -n 50 $Cx --version
        & $startupBench -n 50 $Hx --version
    }
} finally {
    Pop-Location
}
