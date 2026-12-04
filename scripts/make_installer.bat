@echo off
setlocal EnableExtensions
rem ===========================================================================================
rem  NADIR Station - Windows installer. Run build_windows.bat first.
rem  Needs Inno Setup 6.3+ (https://jrsoftware.org/isdl.php). Output: dist\NADIR_Station_*_setup.exe
rem ===========================================================================================
cd /d "%~dp0.."
set "BUILD=%~dp0..\build"
set "STAGE=%~dp0..\dist\stage"
if not exist "%BUILD%\NADIR_Station.exe" (
  echo build\NADIR_Station.exe not found. Run build_windows.bat first.
  goto :fail
)
set "ISCC="
for %%I in ("%ProgramFiles%\Inno Setup 7\ISCC.exe" "%ProgramFiles(x86)%\Inno Setup 7\ISCC.exe" "%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe" "%ProgramFiles%\Inno Setup 6\ISCC.exe" "%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe") do if exist "%%~I" set "ISCC=%%~I"
if not defined ISCC (
  echo Inno Setup not found. Install it from https://jrsoftware.org/isdl.php
  goto :fail
)

echo [1/2] Stage the program files
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0..\installer\stage-release.ps1" -Build "%BUILD%" || goto :fail

echo [2/2] Compile the installer
"%ISCC%" /Q "installer\nadirstation.iss" || goto :fail
echo.
for %%F in ("%~dp0..\dist\NADIR_Station_*_setup.exe") do echo Installer: %%~fF
goto :end

:fail
echo.
echo *** INSTALLER FAILED - see the messages above. ***
if not defined NO_PAUSE pause
exit /b 1
:end
if not defined NO_PAUSE pause
exit /b 0
