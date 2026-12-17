@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0"
if not exist "..\build" mkdir "..\build"
cl /nologo /utf-8 /O2 /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE launcher.cpp /Fe:..\build\Launcher.exe /Fo:..\build\launcher.obj
if errorlevel 1 exit /b 1
del /q "..\build\launcher.obj" 2>nul
echo BUILD_OK
