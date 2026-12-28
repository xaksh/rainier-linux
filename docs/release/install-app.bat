@echo off
rem SPDX-License-Identifier: MIT
rem Installs the Start Linux app on a rooted BlackBerry Q5 connected by USB (Windows 10, 11).
rem   install-app.bat [path of the SSH key that opens root on the phone]
rem The phone must run BB10, be unlocked and have its screen on.
setlocal
cd /d "%~dp0"
set "KEY=%~1"
if "%KEY%"=="" set "KEY=%USERPROFILE%\.ssh\id_rsa"
if not exist "%KEY%" echo No SSH key at "%KEY%". Run: install-app.bat PATH-OF-YOUR-KEY& goto :bad
rem BB10's SSH server is old and only knows old kinds of keys
set OPT=-i "%KEY%" -o ConnectTimeout=10 -o HostKeyAlgorithms=+ssh-rsa -o PubkeyAcceptedAlgorithms=+ssh-rsa root@169.254.0.1
ssh %OPT% "cat > /dev/shmem/q5.bar" < start-linux.bar
if errorlevel 1 echo The phone does not answer at 169.254.0.1. Is BB10 running and unlocked, and is the key right?& goto :bad
ssh %OPT% "sh -s" < install-job.sh > "%TEMP%\q5-install.txt"
type "%TEMP%\q5-install.txt"
findstr /c:"q5-installed" "%TEMP%\q5-install.txt" >nul || goto :bad
echo Installed. Open Start Linux and begin with Check only.
pause
exit /b 0
:bad
echo Nothing was installed.
pause
exit /b 1
