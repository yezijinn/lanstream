@echo off
setlocal
if "%~1"=="" exit /b 2
if not defined VCVARS set "VCVARS=D:\EXE\VisualStudioCommunity\VC\Auxiliary\Build\vcvars64.bat"
call "%VCVARS%" >nul
if errorlevel 1 exit /b 1
pushd "%~dp0.."
if not exist bin\checks mkdir bin\checks
cl /std:c++17 /EHsc /utf-8 /nologo /W4 /WX /MT /D_WIN32_WINNT=0x0A00 /Fobin\checks\ /Febin\checks\mcp_roundtrip.exe tests\mcp_roundtrip.cpp src\automation\*.cpp /link ws2_32.lib winhttp.lib gdi32.lib user32.lib winmm.lib ole32.lib windowscodecs.lib
if errorlevel 1 exit /b 1
python tests\mcp_roundtrip.py bin\checks\mcp_roundtrip.exe %1
exit /b %errorlevel%
