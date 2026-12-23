@echo off
rem Builds TouchBlock.exe from touchblock.c using the MSVC C++ Build Tools (Visual Studio 2022 or newer).
setlocal
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo Visual Studio Build Tools not found. Install them with:
  echo   winget install Microsoft.VisualStudio.2022.BuildTools --override "--passive --add Microsoft.VisualStudio.Workload.VCTools --includeRecommended"
  exit /b 1
)
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
  echo The C++ workload is not installed. Add "Desktop development with C++" in the Visual Studio Installer.
  exit /b 1
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0"
cl /nologo /O1 /Oi /GS- /W3 touchblock.c /Fe:TouchBlock.exe /link /SUBSYSTEM:WINDOWS /ENTRY:start /NODEFAULTLIB /OPT:REF /OPT:ICF kernel32.lib user32.lib gdi32.lib shell32.lib advapi32.lib cfgmgr32.lib ole32.lib
if errorlevel 1 exit /b 1
del /q touchblock.obj 2>nul
echo.
echo Built %~dp0TouchBlock.exe
