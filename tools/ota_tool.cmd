@echo off
setlocal
set SCRIPT=%~dp0ota_tool.py
if exist "%USERPROFILE%\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe" (
  "%USERPROFILE%\.dsh\dsh-runtimes\dsh-primary-runtime\dependencies\python\python.exe" -u "%SCRIPT%" %*
  exit /b %ERRORLEVEL%
)
where py >nul 2>nul
if %ERRORLEVEL%==0 (
  py -3 -u "%SCRIPT%" %*
  exit /b %ERRORLEVEL%
)
where python >nul 2>nul
if %ERRORLEVEL%==0 (
  python -u "%SCRIPT%" %*
  exit /b %ERRORLEVEL%
)
echo Python 3 not found. Install Python 3 or edit this file to point at python.exe.
exit /b 1
