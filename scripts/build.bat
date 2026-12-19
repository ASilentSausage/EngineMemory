@echo off
rem Build wrapper for Windows cmd.exe. Prefer calling build.ps1 directly for
rem full option support; all arguments are forwarded to PowerShell.
setlocal
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1" %*
exit /b %ERRORLEVEL%
