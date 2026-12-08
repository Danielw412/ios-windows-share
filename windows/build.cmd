@echo off
setlocal
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
for /f "usebackq delims=" %%i in (`"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSROOT=%%i"
if not defined VSROOT exit /b 1
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul || exit /b 1
cd /d "%~dp0.."
if not exist build mkdir build
cd build
rc /nologo /fo share.res ..\windows\share.rc || exit /b 1
cl /nologo /EHsc /std:c++20 /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /O1 /Gy /Gw /MT /W4 ..\windows\main.cpp ..\windows\network.cpp ..\windows\clipboard.cpp share.res /Fe:ios-windows-share.exe /link /subsystem:windows /opt:ref /opt:icf windowsapp.lib winhttp.lib advapi32.lib shell32.lib user32.lib ole32.lib windowscodecs.lib uuid.lib
if errorlevel 1 exit /b 1
if /i not "%~1"=="test" exit /b 0
cl /nologo /EHsc /std:c++20 /utf-8 /DUNICODE /D_UNICODE /D_WIN32_WINNT=0x0A00 /O1 /Gy /MT /W4 ..\windows\clipboard_test.cpp main.obj network.obj clipboard.obj /Fe:clipboard-test.exe /link /subsystem:console /opt:ref windowsapp.lib winhttp.lib advapi32.lib shell32.lib user32.lib ole32.lib windowscodecs.lib uuid.lib || exit /b 1
.\clipboard-test.exe
