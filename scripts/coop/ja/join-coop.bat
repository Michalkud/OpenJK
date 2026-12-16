@echo off
rem Joins a Jedi Academy coop game: join-coop.bat <host IP>[:port]   (without an IP it asks)
set IP=%1
if "%IP%"=="" set /p IP=IP hostitele: 
start "" "%~dp0openjk_sp.x86_64.exe" +set com_skipIntroVideo 1 +set coop_name "%USERNAME%" +coop_connect %IP%
