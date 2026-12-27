#Requires -Version 5
<#
.SYNOPSIS
    Launch Crucible v0.59.0 (native Windows 11 + gfx1151) with NemoChonk Nano (Mistral 5 Nano).

.DESCRIPTION
    Starts the unified Rust `crucible.exe` server which dynamically loads
    `build\lib\crucible_nemochonk.dll` in-process (and uses `build\crucible_grammar_helper.exe`
    for structured output / tool-call grammar constraints).

    On first run without `-Ckpt`, Crucible automatically downloads the official
    `mistralai/NemoChonk-Nano-95B-A7B-Preview` safetensors checkpoint (~64 GB) into
    your Hugging Face cache (`$env:HF_HUB_CACHE` or `$env:USERPROFILE\.cache\huggingface\hub`).

.EXAMPLE
    .\run-nemochonk.ps1
    .\run-nemochonk.ps1 -Port 8790 -Streams 1 -NoVision
    .\run-nemochonk.ps1 -Ckpt C:\Models\NemoChonk-HF -Trunk C:\Models\NemoChonk-full-k54
#>
[CmdletBinding()]
param(
  [string]$Ckpt = "nemochonk",
  [string]$BindHost = "127.0.0.1",
  [int]$Port = 8790,
  [int]$Ctx = 0,
  [int]$Streams = 0,
  [string]$Trunk = "",
  [string]$Dflash = "",
  [switch]$DflashTree,
  [switch]$NoVision,
  [string]$RocmBin = "C:\opt\rocm\bin",
  [Parameter(ValueFromRemainingArguments = $true)][string[]]$ExtraArgs
)

$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
$exe = Join-Path $root "build\crucible.exe"
$dll = Join-Path $root "build\lib\crucible_nemochonk.dll"

if (-not (Test-Path -LiteralPath $exe)) {
  $fallback = Join-Path $root "rust\target\release\crucible.exe"
  if (Test-Path -LiteralPath $fallback) { $exe = $fallback }
  else { throw "crucible.exe not found at $exe; build the Rust server first." }
}
if (-not (Test-Path -LiteralPath $dll)) {
  throw "crucible_nemochonk.dll not found at $dll; run .\build.ps1 first."
}
if (Test-Path -LiteralPath $RocmBin) {
  if ($env:PATH -notlike "*$RocmBin*") {
    $env:PATH = "$RocmBin;$env:PATH"
  }
}

$env:CRUCIBLE_ROOT = $root
$env:CRUCIBLE_PLUGIN_DIR = Join-Path $root "build\lib"
$env:NO_PROXY = "127.0.0.1,localhost"

# Prevent Windows 11 Modern Standby (S0ix) GPU clock throttling while serving
try {
  Add-Type -MemberDefinition '[DllImport("kernel32.dll")] public static extern uint SetThreadExecutionState(uint esFlags);' -Name 'CrucibleWakeLock' -Namespace 'Win32' -ErrorAction SilentlyContinue | Out-Null
  [Win32.CrucibleWakeLock]::SetThreadExecutionState([uint32]0x80000003L) | Out-Null
} catch {}

$cli = New-Object System.Collections.Generic.List[string]
$cli.Add("serve")
$cli.Add($Ckpt)
$cli.Add("--host"); $cli.Add($BindHost)
$cli.Add("--port"); $cli.Add("$Port")
if ($Ctx -gt 0) { $cli.Add("--ctx"); $cli.Add("$Ctx") }
if ($Streams -gt 0) { $cli.Add("--streams"); $cli.Add("$Streams") }
if ($Trunk) { $cli.Add("--trunk"); $cli.Add($Trunk) }
if ($Dflash) { $cli.Add("--dflash"); $cli.Add($Dflash) }
if ($DflashTree) { $cli.Add("--dflash-tree") }
if ($NoVision) { $cli.Add("--no-vision") }
if ($ExtraArgs) {
  foreach ($a in $ExtraArgs) { $cli.Add($a) }
}

$verFile = Join-Path $root "VERSION"
$ver = if (Test-Path -LiteralPath $verFile) { (Get-Content -LiteralPath $verFile -Raw).Trim() } else { "0.61.0" }
Write-Host "Starting Crucible v${ver} (NemoChonk) on http://${BindHost}:${Port}" -ForegroundColor Cyan
Write-Host "  Binary : $exe"
Write-Host "  Plugin : $dll"
Write-Host "  Model  : $Ckpt"

$ErrorActionPreference = "Continue"
try {
  & $exe @($cli.ToArray())
  $rc = $LASTEXITCODE
} finally {
  try { [Win32.CrucibleWakeLock]::SetThreadExecutionState([uint32]0x80000000L) | Out-Null } catch {}
}
exit $rc
