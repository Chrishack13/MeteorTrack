@echo off
setlocal
set "PATH=C:\Program Files\SatDump\bin;%PATH%"
cd /d "%~dp0"
if exist "build\Release\MeteorTrack.exe" (
    start "" "build\Release\MeteorTrack.exe" %*
) else if exist "build\MeteorTrack.exe" (
    start "" "build\MeteorTrack.exe" %*
) else (
    echo MeteorTrack.exe not found in build\Release or build\. Please build first.
    pause
)
