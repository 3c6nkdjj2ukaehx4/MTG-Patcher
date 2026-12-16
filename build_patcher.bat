@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>nul
cd /d "%~dp0"
if not exist "..\build" mkdir "..\build"
cl /nologo /O2 /MT /EHsc /std:c++17 /DUNICODE /D_UNICODE mtg_patcher.cpp /Fe:..\build\MTGPatcher.exe /Fo:..\build\mtg_patcher.obj
if errorlevel 1 exit /b 1
del /q "..\build\mtg_patcher.obj" 2>nul
echo BUILD_OK
