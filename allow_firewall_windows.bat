@echo off
REM Allows RIFTFRAG multiplayer through Windows Firewall (UDP 27960 game + 27961 LAN discovery). Run once.
net session >nul 2>&1
if %errorlevel% neq 0 (
  echo Requesting administrator rights...
  powershell -Command "Start-Process -FilePath \"%~f0\" -Verb RunAs"
  exit /b
)
cd /d "%~dp0"
netsh advfirewall firewall delete rule name="RIFTFRAG" >nul 2>&1
netsh advfirewall firewall add rule name="RIFTFRAG" dir=in action=allow program="%~dp0riftfrag.exe" enable=yes profile=any protocol=UDP
netsh advfirewall firewall add rule name="RIFTFRAG ports" dir=in action=allow protocol=UDP localport=27960-27961 profile=any
echo.
echo Done. RIFTFRAG can now host and be discovered on your network.
pause
