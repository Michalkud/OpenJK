@echo off
rem Hosts a Jedi Academy coop game: new campaign on yavin1 (or the map given as the first argument).
set MAP=%1
if "%MAP%"=="" set MAP=yavin1
start "" "%~dp0openjk_sp.x86_64.exe" +set com_skipIntroVideo 1 +set coop_name "%USERNAME%" +coop_host +map %MAP%
