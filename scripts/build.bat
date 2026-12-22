@echo off
setlocal
for %%R in ("%~dp0..") do set "ROOT=%%~fR"

REM --- locate vcvars64.bat ---
set "VCVARS=%VCVARS%"
if not defined VCVARS (
  for %%F in (
    "D:\EXE\VisualStudioCommunity\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
    "%ProgramFiles(x86)%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
  ) do if exist "%%~F" set "VCVARS=%%~F"
)
if not defined VCVARS (
  echo [ERROR] vcvars64.bat not found. Set VCVARS to its full path and retry.
  exit /b 1
)
call "%VCVARS%" >nul 2>&1

REM --- locate Windows SDK ---
set "SDKINC="
set "SDKLIB="
for /d %%V in ("%ProgramFiles(x86)%\Windows Kits\10\Include\10.*") do set "SDKINC=%%~fV"
for /d %%V in ("%ProgramFiles(x86)%\Windows Kits\10\Lib\10.*") do if exist "%%~fV\um\x64" set "SDKLIB=%%~fV\um\x64"
if not defined SDKINC (
  echo [ERROR] Windows SDK Include directory not found.
  exit /b 1
)
if not defined SDKLIB (
  echo [ERROR] Windows SDK Lib\um\x64 directory not found.
  exit /b 1
)

set "TJ=%ROOT%\third_party\libjpeg-turbo"
set "EXTERNAL=/external:W0 /external:I"%SDKINC%\cppwinrt" /external:I"%SDKINC%" /external:I"%SDKINC%\um" /external:I"%SDKINC%\shared" /external:I"%TJ%\include""
set "CXXFLAGS=/std:c++17 /EHsc /O2 /utf-8 /W4 /WX /MT /nologo /DNDEBUG /D_WIN32_WINNT=0x0A00 /D_WINSOCK_DEPRECATED_NO_WARNINGS"
set "INCLUDES=/I"%ROOT%\src\common" /I"%ROOT%\src\automation" /I"%TJ%\include" /I"%SDKINC%\cppwinrt" /I"%SDKINC%" /I"%SDKINC%\um" /I"%SDKINC%\shared""
set "LIBPATHS=/LIBPATH:"%TJ%\lib" /LIBPATH:"%SDKLIB%""
set "LIBS=turbojpeg-static.lib d3d11.lib dxgi.lib dxguid.lib d2d1.lib dwrite.lib dwmapi.lib windowscodecs.lib user32.lib iphlpapi.lib gdi32.lib shell32.lib ole32.lib ws2_32.lib advapi32.lib comctl32.lib winmm.lib pdh.lib winhttp.lib comdlg32.lib"
set "SECLINK=/GUARD:CF /DYNAMICBASE /NXCOMPAT /HIGHENTROPYVA"

if not exist "%ROOT%\bin" mkdir "%ROOT%\bin"

echo [INFO] Building bin\LanStream.exe from gui + gui_main + sender + receiver ...
pushd "%ROOT%\src\gui"
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c gui.cpp /Fo:"%ROOT%\bin\gui.obj"
if errorlevel 1 ( popd & echo [ERROR] gui.cpp compile failed & exit /b 1 )
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c gui_main.cpp /Fo:"%ROOT%\bin\gui_main.obj"
if errorlevel 1 ( popd & echo [ERROR] gui_main.cpp compile failed & exit /b 1 )
popd

pushd "%ROOT%\src\sender"
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c sender.cpp /Fo:"%ROOT%\bin\sender.obj"
if errorlevel 1 ( popd & echo [ERROR] sender.cpp compile failed & exit /b 1 )
popd

pushd "%ROOT%\src\receiver"
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c receiver.cpp /Fo:"%ROOT%\bin\receiver.obj"
if errorlevel 1 ( popd & echo [ERROR] receiver.cpp compile failed & exit /b 1 )
popd

pushd "%ROOT%\src\hzbox"
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c hzbox.cpp /Fo:"%ROOT%\bin\hzbox.obj"
if errorlevel 1 ( popd & echo [ERROR] hzbox.cpp compile failed & exit /b 1 )
popd

pushd "%ROOT%\src\automation"
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c mcp_client.cpp /Fo:"%ROOT%\bin\mcp_client.obj"
if errorlevel 1 ( popd & echo [ERROR] mcp_client.cpp compile failed & exit /b 1 )
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c mcp_server.cpp /Fo:"%ROOT%\bin\mcp_server.obj"
if errorlevel 1 ( popd & echo [ERROR] mcp_server.cpp compile failed & exit /b 1 )
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c target_scene.cpp /Fo:"%ROOT%\bin\target_scene.obj"
if errorlevel 1 ( popd & echo [ERROR] target_scene.cpp compile failed & exit /b 1 )
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c calibrator.cpp /Fo:"%ROOT%\bin\calibrator.obj"
if errorlevel 1 ( popd & echo [ERROR] calibrator.cpp compile failed & exit /b 1 )
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c tuner.cpp /Fo:"%ROOT%\bin\tuner.obj"
if errorlevel 1 ( popd & echo [ERROR] tuner.cpp compile failed & exit /b 1 )
cl %CXXFLAGS% %EXTERNAL% %INCLUDES% /c automation.cpp /Fo:"%ROOT%\bin\automation.obj"
if errorlevel 1 ( popd & echo [ERROR] automation.cpp compile failed & exit /b 1 )
popd

pushd "%ROOT%\src\gui"
rc /nologo /fo "%ROOT%\bin\LanStream.res" LanStream.rc
if errorlevel 1 ( popd & echo [ERROR] resource compile failed & exit /b 1 )
link /nologo /OUT:"%ROOT%\bin\LanStream.exe" /SUBSYSTEM:WINDOWS /MACHINE:X64 /MANIFEST:EMBED /MANIFESTINPUT:LanStream.manifest %SECLINK% %LIBPATHS% "%ROOT%\bin\gui.obj" "%ROOT%\bin\gui_main.obj" "%ROOT%\bin\sender.obj" "%ROOT%\bin\receiver.obj" "%ROOT%\bin\hzbox.obj" "%ROOT%\bin\mcp_client.obj" "%ROOT%\bin\mcp_server.obj" "%ROOT%\bin\target_scene.obj" "%ROOT%\bin\calibrator.obj" "%ROOT%\bin\tuner.obj" "%ROOT%\bin\automation.obj" "%ROOT%\bin\LanStream.res" %LIBS%
if errorlevel 1 ( popd & echo [ERROR] LanStream.exe link failed & exit /b 1 )
popd

del /q "%ROOT%\bin\gui.obj" "%ROOT%\bin\gui_main.obj" "%ROOT%\bin\sender.obj" "%ROOT%\bin\receiver.obj" "%ROOT%\bin\hzbox.obj" "%ROOT%\bin\mcp_client.obj" "%ROOT%\bin\mcp_server.obj" "%ROOT%\bin\target_scene.obj" "%ROOT%\bin\calibrator.obj" "%ROOT%\bin\tuner.obj" "%ROOT%\bin\automation.obj" "%ROOT%\bin\LanStream.res" 2>nul
echo [OK] Built bin\LanStream.exe (single exe, no separate sender.exe / receiver.exe).
exit /b 0
