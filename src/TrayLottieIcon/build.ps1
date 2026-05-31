# Build TrayLottieIcon — Lottie-driven state-transition tray icon (ThorVG), /MT.
# Links the vcpkg static thorvg-1.lib (x64-windows-static).
# Usage:  pwsh .\build.ps1   ->   out\TrayLottieIcon.exe
$ErrorActionPreference = 'Stop'
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$out  = Join-Path $here 'out'
New-Item -ItemType Directory -Force -Path $out | Out-Null

# --- locate vcpkg + thorvg (x64-windows-static) ---
$vcpkgRoot = if ($env:VCPKG_ROOT) { $env:VCPKG_ROOT } else { Join-Path $env:USERPROFILE 'vcpkg' }
$tri = Join-Path $vcpkgRoot 'installed\x64-windows-static'
$inc = Join-Path $tri 'include\thorvg-1'
$lib = Join-Path $tri 'lib\thorvg-1.lib'
if (-not (Test-Path $lib)) {
  throw "thorvg not found at $lib. Install it with: `n  & `"$vcpkgRoot\vcpkg.exe`" install thorvg:x64-windows-static"
}

# --- locate MSVC ---
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) { throw "vswhere not found; install Visual Studio Build Tools." }
$vsRoot = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vsRoot) { throw "MSVC toolset (VC.Tools.x86.x64) not found." }
$vcvars = Join-Path $vsRoot 'VC\Auxiliary\Build\vcvars64.bat'

$cl = "cl /nologo /std:c++17 /O2 /MT /EHsc /DUNICODE /D_UNICODE " +
      "/I `"$inc`" main.cpp /Fe:`"$out\TrayLottieIcon.exe`" /Fo:`"$out\main.obj`" " +
      "/link `"$lib`" /SUBSYSTEM:WINDOWS"
$cmd = "call `"$vcvars`" >nul && cd /d `"$here`" && $cl"
& $env:ComSpec /c $cmd
if ($LASTEXITCODE -ne 0) { throw "Build failed ($LASTEXITCODE)." }
Write-Host "Built $out\TrayLottieIcon.exe" -ForegroundColor Green
