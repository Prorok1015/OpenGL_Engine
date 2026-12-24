@echo off
rem Builds build\shipping\game.exe of this project. The argument: the folder of the unpacked Snake archive (with bin, lib).
setlocal
if "%~1"=="" (
	echo Usage: build_shipping.bat "C:\Snake\v0.3.0"
	goto failed
)
set "SNAKE_SDK_DIR=%~f1\lib\cmake\snake_sdk"
if not exist "%SNAKE_SDK_DIR%\snake_sdkConfig.cmake" (
	echo No Snake SDK in "%~f1"
	goto failed
)
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
	echo Visual Studio 2022 is not installed
	goto failed
)
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
	echo Visual Studio has no C++ tools
	goto failed
)
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul || goto failed
cd /d "%~dp0code" || goto failed
cmake --preset shipping || goto failed
cmake --build --preset shipping || goto failed
echo.
echo Done: "%~dp0build\shipping\game.exe"
if not defined CI pause
exit /b 0
:failed
if not defined CI pause
exit /b 1
