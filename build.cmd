@echo off
rem Builds reLoadISO.exe (reLoad ISO UI + the Rufus engine) with MinGW-w64 (WinLibs GCC).
rem Usage: build.cmd [path\to\mingw64\bin]
setlocal
if not "%~1"=="" set "PATH=%~1;%PATH%"
where g++ >nul 2>nul
if errorlevel 1 (
  for /d %%D in ("%LOCALAPPDATA%\Microsoft\WinGet\Packages\BrechtSanders.WinLibs*") do set "PATH=%%D\mingw64\bin;%PATH%"
)
where g++ >nul 2>nul || (echo g++ not found. Install: winget install BrechtSanders.WinLibs.POSIX.UCRT & exit /b 1)

cd /d "%~dp0"
if not exist rufus-master\src\iso.c (echo Rufus source not found in rufus-master\ & exit /b 1)
if not exist build mkdir build
if not exist res\reload.ico powershell -NoProfile -ExecutionPolicy Bypass -File tools\make-icon.ps1 || exit /b 1

rem 1) Rufus engine (libcdio, wimlib, bled, ms-sys, syslinux, iso/wue/hash/... + bridge). Needs Git's bash.
set "GITBASH="
for /f "delims=" %%G in ('where git 2^>nul') do if not defined GITBASH set "GITBASH=%%~dpG..\bin\bash.exe"
if not exist "%GITBASH%" (echo Git for Windows bash not found - needed to build the Rufus engine & exit /b 1)
"%GITBASH%" tools/build-rufus.sh || exit /b 1

rem 2) Resources: app icon/manifest/version + Rufus' embedded data under Rufus' resource IDs
windres -I res res\reload.rc -O coff -o build\reload.res || exit /b 1
windres -I res res\rufus_res.rc -O coff -o build\rufus_res.res || exit /b 1

rem MinGW links its own asInvoker "default-manifest.o"; shadow it with an empty object so only
rem our requireAdministrator/PerMonitorV2 manifest is embedded.
echo.> build\empty.c
gcc -c build\empty.c -o build\default-manifest.o || exit /b 1

rem 3) reLoad ISO + link. DLLs that are side-loading prone are delay-loaded (Rufus' approach).
set R=build\rufus
if "%OUTEXE%"=="" set "OUTEXE=reLoadISO.exe"
g++ -B build\ -std=c++17 -O2 -s -municode -mwindows -static -include %R%\pre.h ^
  -DUNICODE -D_UNICODE ^
  -Wall -Wno-unknown-pragmas -Wno-cast-function-type -fstack-protector-strong ^
  -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va ^
  src\common.cpp src\guard.cpp src\storage.cpp src\iso.cpp src\writer.cpp src\boot.cpp src\ui.cpp ^
  build\reload.res build\rufus_res.res ^
  %R%\librlbridge.a %R%\librcore.a %R%\libwim.a %R%\libiso9660.a %R%\libudf.a %R%\libdriver.a ^
  %R%\libbled.a %R%\libmssys.a %R%\libinstaller.a %R%\libfat.a %R%\libslwin.a ^
  -o %OUTEXE% -L%R% ^
  -lcrypt32-delaylib -ldwmapi-delaylib -lsetupapi-delaylib -luxtheme-delaylib -lversion-delaylib ^
  -lvirtdisk-delaylib -lwininet-delaylib -lwintrust-delaylib -lcfgmgr32-delaylib ^
  -lole32 -loleaut32 -lwbemuuid -luuid -lcomctl32 -lcomdlg32 -lshell32 -lshlwapi -lgdiplus -lgdi32 ^
  -luser32 -ladvapi32 -lntdll -lssp
if errorlevel 1 exit /b 1
echo.
echo Built reLoadISO.exe
