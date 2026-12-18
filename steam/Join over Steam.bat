@echo off
rem Plays MM Online over Steam: joins a friend with MMSteamLink. See README-Steam.md.
rem A lobby id can follow: "Join over Steam.bat" 109775240917155841
cd /d "%~dp0"
MMSteamLink.exe join %*
pause
