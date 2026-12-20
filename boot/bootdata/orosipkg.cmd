@echo off
rem Installs the packages found on the attached volumes. Run once at the first logon (HKLM RunOnce);
rem a package is \OrosiPackages\<name>\install.cmd on any volume. Each package is installed once.
setlocal enabledelayedexpansion
set LOGDIR=%SystemRoot%\Logs
if not exist "%LOGDIR%" mkdir "%LOGDIR%" 2>nul
set LOG=%LOGDIR%\orosipkg.log
echo ==== %DATE% %TIME% package scan>>"%LOG%"
for %%V in (c d e f g h i j k l m n o p q r s t u v w x y z) do (
  if exist "%%V:\OrosiPackages\" (
    for /d %%P in ("%%V:\OrosiPackages\*") do (
      if exist "%%P\install.cmd" (
        reg query "HKLM\SOFTWARE\Orosi\Packages\%%~nxP" /v Installed >nul 2>&1
        if errorlevel 1 (
          echo installing %%~nxP from %%P>>"%LOG%"
          pushd "%%P"
          call install.cmd >>"%LOG%" 2>&1
          set RC=!ERRORLEVEL!
          popd
          echo %%~nxP exit !RC!>>"%LOG%"
          if "!RC!"=="0" reg add "HKLM\SOFTWARE\Orosi\Packages\%%~nxP" /v Installed /t REG_DWORD /d 1 /f >nul 2>&1
        ) else (
          echo %%~nxP already installed>>"%LOG%"
        )
      )
    )
  )
)
exit /b 0
