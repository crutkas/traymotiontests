# Build TrayNudge (POC 2) — native C++ + Direct2D, statically linked CRT (/MT).
# Usage:  pwsh .\build.ps1   ->   out\TrayNudge.exe
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out  = Join-Path $here 'out'
New-Item -ItemType Directory -Force -Path $out | Out-Null

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere not found; install Visual Studio Build Tools." }
$vsRoot = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw "MSVC toolset (VC.Tools.x86.x64) not found." }
$vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'

$cmd = "call `"$vcvars`" >nul && cd /d `"$here`" && cl /nologo /std:c++17 /O2 /MT /EHsc /DUNICODE /D_UNICODE main.cpp /Fe:`"$out\TrayNudge.exe`" /Fo:`"$out\main.obj`" /link /SUBSYSTEM:WINDOWS"
& $env:ComSpec /c $cmd
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)." }
Write-Host "Built $out\TrayNudge.exe" -ForegroundColor Green
