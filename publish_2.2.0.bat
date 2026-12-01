@echo off
setlocal EnableExtensions
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0publish_2.2.0.ps1" %*
set "RESULT=%ERRORLEVEL%"
if /I not "%~1"=="-DryRun" pause
exit /b %RESULT%
