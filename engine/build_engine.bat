@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if errorlevel 1 exit /b 1
if not exist "%~dp0build" mkdir "%~dp0build"
cl.exe /nologo /std:c++20 /O2 /W3 /EHsc /utf-8 /arch:AVX2 /MT ^
  /DWIN32_LEAN_AND_MEAN /DNOMINMAX /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE ^
  /I"%~dp0src" "%~dp0src\main.cpp" ^
  /Fe:"%~dp0build\win2110_out.exe" /Fo:"%~dp0build\main.obj" ^
  /link ws2_32.lib winmm.lib d3d11.lib dxgi.lib d3dcompiler.lib gdi32.lib user32.lib ole32.lib avrt.lib iphlpapi.lib uuid.lib
if errorlevel 1 exit /b 1
echo Build succeeded: %~dp0build\win2110_out.exe
