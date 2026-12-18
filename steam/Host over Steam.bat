@echo off
rem Plays MM Online over Steam: hosts a game with MMSteamLink. See README-Steam.md.
cd /d "%~dp0"
MMSteamLink.exe host %*
pause
