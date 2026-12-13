@echo off
setlocal EnableDelayedExpansion

set "MSVC=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC\14.44.35207"
set "SDK=C:\Program Files (x86)\Windows Kits\10"
set "SDKV=10.0.26100.0"
set "SATDUMP=C:\Program Files\SatDump"

set "PATH=%MSVC%\bin\Hostx64\x64;%SDK%\bin\%SDKV%\x64;%PATH%"
set "INCLUDE=%MSVC%\include;%SDK%\Include\%SDKV%\ucrt;%SDK%\Include\%SDKV%\um;%SDK%\Include\%SDKV%\shared;%SDK%\Include\%SDKV%\winrt"
set "LIB=%MSVC%\lib\x64;%SDK%\Lib\%SDKV%\ucrt\x64;%SDK%\Lib\%SDKV%\um\x64"

cd /d "%~dp0"
if not exist "build\obj" mkdir "build\obj"

echo [1/4] Compiling Gpredict SGP4/SDP4 orbital engine (C)...
cl.exe /nologo /O2 /MD /MP /W0 /c ^
  /D_CRT_SECURE_NO_WARNINGS /D_USE_MATH_DEFINES /DWIN32_LEAN_AND_MEAN ^
  /Ithird_party\gpredict_sgpsdp /Ithird_party\compat ^
  /Fobuild\obj\ ^
  third_party\gpredict_sgpsdp\sgp4sdp4.c ^
  third_party\gpredict_sgpsdp\sgp_in.c ^
  third_party\gpredict_sgpsdp\sgp_math.c ^
  third_party\gpredict_sgpsdp\sgp_obs.c ^
  third_party\gpredict_sgpsdp\sgp_time.c ^
  third_party\gpredict_sgpsdp\solar.c
if errorlevel 1 exit /b 1

echo [2/4] Compiling MeteorTrack Core + SatDump Integration (C++17)...
cl.exe /nologo /std:c++17 /O2 /MD /MP /EHsc /bigobj /utf-8 /c ^
  /D_CRT_SECURE_NO_WARNINGS /D_USE_MATH_DEFINES /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DBUILD_ZIQ /DSOURCE_PATH_SIZE=0 ^
  /DSATDUMP_SDK_ROOT="\"C:/Program Files/SatDump\"" ^
  /Isrc /Ithird_party\compat /Ithird_party\gpredict_sgpsdp ^
  /I"%SATDUMP%\include\satdump" /I"%SATDUMP%\include\satdump\imgui" ^
  /Fobuild\obj\ ^
  src\app_config.cpp ^
  src\gpredict_tracker.cpp ^
  src\meteor_receiver.cpp ^
  src\safe_file_source.cpp ^
  src\spectrum_waterfall.cpp ^
  src\tests\test_engine.cpp
if errorlevel 1 exit /b 1

echo [3/4] Compiling MeteorTrack Unified Mission Control UI + ImGui Backends...
cl.exe /nologo /std:c++17 /O2 /MD /MP /EHsc /bigobj /utf-8 /c ^
  /D_CRT_SECURE_NO_WARNINGS /D_USE_MATH_DEFINES /DNOMINMAX /DWIN32_LEAN_AND_MEAN /DBUILD_ZIQ /DSOURCE_PATH_SIZE=0 ^
  /DSATDUMP_SDK_ROOT="\"C:/Program Files/SatDump\"" ^
  /Isrc /Ithird_party\imgui_backends /Ithird_party\compat /Ithird_party\gpredict_sgpsdp ^
  /I"%SATDUMP%\include\satdump" /I"%SATDUMP%\include\satdump\imgui" ^
  /Fobuild\obj\ ^
  src\main.cpp ^
  src\ui_dashboard.cpp ^
  src\comm_pipeline_viz.cpp ^
  third_party\imgui_backends\imgui_impl_win32.cpp ^
  third_party\imgui_backends\imgui_impl_opengl3.cpp
if errorlevel 1 exit /b 1

echo [4/4] Linking MeteorTrack.exe and MeteorTrackTests.exe...
link.exe /nologo /MANIFEST:NO /OUT:build\MeteorTrack.exe ^
  build\obj\sgp4sdp4.obj build\obj\sgp_in.obj build\obj\sgp_math.obj ^
  build\obj\sgp_obs.obj build\obj\sgp_time.obj build\obj\solar.obj ^
  build\obj\app_config.obj build\obj\gpredict_tracker.obj build\obj\meteor_receiver.obj build\obj\safe_file_source.obj build\obj\spectrum_waterfall.obj ^
  build\obj\main.obj build\obj\ui_dashboard.obj build\obj\comm_pipeline_viz.obj ^
  build\obj\imgui_impl_win32.obj build\obj\imgui_impl_opengl3.obj ^
  "%SATDUMP%\bin\satdump_core.lib" ^
  opengl32.lib gdi32.lib user32.lib shell32.lib comdlg32.lib imm32.lib dwmapi.lib winhttp.lib ole32.lib
if errorlevel 1 exit /b 1

link.exe /nologo /MANIFEST:NO /OUT:build\MeteorTrackTests.exe ^
  build\obj\sgp4sdp4.obj build\obj\sgp_in.obj build\obj\sgp_math.obj ^
  build\obj\sgp_obs.obj build\obj\sgp_time.obj build\obj\solar.obj ^
  build\obj\app_config.obj build\obj\gpredict_tracker.obj build\obj\meteor_receiver.obj build\obj\safe_file_source.obj build\obj\spectrum_waterfall.obj ^
  build\obj\test_engine.obj ^
  "%SATDUMP%\bin\satdump_core.lib" ^
  winhttp.lib comdlg32.lib
if errorlevel 1 exit /b 1

echo.
echo === BUILD SUCCEEDED ===
echo   App:   build\MeteorTrack.exe
echo   Tests: build\MeteorTrackTests.exe
