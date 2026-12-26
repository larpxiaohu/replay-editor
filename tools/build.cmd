@echo off
setlocal
if defined REPLAY_BUILD_ROOT (set "BUILD_ROOT=%REPLAY_BUILD_ROOT%") else set "BUILD_ROOT=%~dp0..\build"
if not exist "%BUILD_ROOT%\tmp" mkdir "%BUILD_ROOT%\tmp" || exit /b 1
set "TEMP=%BUILD_ROOT%\tmp"
set "TMP=%TEMP%"
set "VCPKG_DISABLE_METRICS=1"
set "VCPKG_DEFAULT_BINARY_CACHE=%BUILD_ROOT%\vcpkg-cache"
if not exist "%VCPKG_DEFAULT_BINARY_CACHE%" mkdir "%VCPKG_DEFAULT_BINARY_CACHE%" || exit /b 1
set "REPLAY_VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%REPLAY_VSWHERE%" exit /b 2
for /f "usebackq tokens=*" %%i in (`"%REPLAY_VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 Microsoft.VisualStudio.Component.VC.CMake.Project -property installationPath`) do set "VS_INSTALL=%%i"
if not defined VS_INSTALL exit /b 2
set "PATH=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer;%PATH%"
call "%VS_INSTALL%\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 || exit /b 1
cmake -S "%~dp0.." -B "%BUILD_ROOT%" -G Ninja -DCMAKE_BUILD_TYPE=Release %* || exit /b 1
cmake --build "%BUILD_ROOT%" || exit /b 1
ctest --test-dir "%BUILD_ROOT%" --output-on-failure
exit /b %errorlevel%
