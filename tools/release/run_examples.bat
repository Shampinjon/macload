@echo off
setlocal EnableDelayedExpansion
cd /d "%~dp0"
for %%t in (hello formats args files callbacks misc threads tls libc2 dirs paths process unixapi dyltest crash missing) do (
  echo.
  echo ===== %%t =====
  macload.exe examples\%%t arg1 "arg 2"
  echo [exit code: !errorlevel!]
)
pause
