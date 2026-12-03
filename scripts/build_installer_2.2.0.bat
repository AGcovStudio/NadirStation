@echo off
setlocal EnableExtensions
cd /d "%~dp0.."
set "NADIR_RELEASE_ONLY=1"
set "NO_PAUSE=1"
call "%~dp0build_windows.bat" || goto :fail
call "%~dp0make_installer.bat" || goto :fail
if not exist "%~dp0..\dist\NADIR_Station_2.2.0_win10_x64_setup.exe" goto :fail
echo Built: "%~dp0..\dist\NADIR_Station_2.2.0_win10_x64_setup.exe"
if /I not "%~1"=="--no-pause" pause
exit /b 0
:fail
echo NADIR Station 2.2.0 packaging failed.
if /I not "%~1"=="--no-pause" pause
exit /b 1
