@echo off
rem Runs a command inside the MSVC x64 build environment, so the msvc-*
rem presets work from any shell:
rem
rem   tools\msvc.cmd cmake --preset msvc-release
rem   tools\msvc.cmd cmake --build --preset msvc-release --target bench
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo msvc.cmd: vswhere.exe not found; install Visual Studio or the Build Tools 1>&2
  exit /b 1
)
set "VSROOT="
for /f "usebackq tokens=*" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT (
  echo msvc.cmd: no Visual Studio installation with the C++ tools was found 1>&2
  exit /b 1
)
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 exit /b 1
%*
exit /b %errorlevel%
