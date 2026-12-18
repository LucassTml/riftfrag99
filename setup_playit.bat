@echo off
REM Downloads the official playit.gg agent next to riftfrag.exe (for internet play without port forwarding).
cd /d "%~dp0"
powershell -NoProfile -Command "Invoke-WebRequest -Uri https://github.com/playit-cloud/playit-agent/releases/latest/download/playit-windows-x86_64-signed.exe -OutFile playit.exe"
if exist playit.exe (echo Done! Now in-game: SERVERS -^> [1-CLICK PLAYIT.GG TUNNEL]) else (echo Download failed.)
pause
