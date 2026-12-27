@echo off

if defined VSCMD_VER goto :vs_ready

rem Set Visual Studio variables
pushd .
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
    set "VSCMD=%%I\VC\Auxiliary\Build\vcvarsall.bat"
)
if not defined VSCMD (
    popd
    echo Error: Visual Studio C++ tools not found.
    exit /b 1
)
call "%VSCMD%" x86
set "RC=%ERRORLEVEL%"
popd
if not "%RC%"=="0" exit /b %RC%

:vs_ready

rem Build symphony dlls
setlocal
cd /d "%~dp0"
del /q symphony12.obj 2>nul

set BINDIR=..\__bin\Win32\Release
set CLARGS=/nologo /O2 /Z7 /W4 /MD /DNDEBUG /LD /TC
rem set LNARGS=/DEBUG:FULL /NOIMPLIB /NOEXP /INCREMENTAL:NO /MACHINE:X86 
set LNARGS=/DEBUG:FULL /INCREMENTAL:NO /MACHINE:X86 

set TARGDLL=%BINDIR%\symphony12.dll
echo(
del %TARGDLL%
cl %CLARGS% symphony12.c "/Fe:%TARGDLL%" /link %LNARGS%
if errorlevel 1 exit /b 1
echo    Created %TARGDLL%

set TARGDLL=%BINDIR%\philharmonic12.dll
echo(
del %TARGDLL%
cl %CLARGS% /DS12_PHILHARMONIC=1 symphony12.c "/Fe:%TARGDLL%" /link %LNARGS%
if errorlevel 1 exit /b 1
echo    Created %TARGDLL%

set TARGDLL=%BINDIR%\symphony12fast.dll
echo(
del %TARGDLL%
cl %CLARGS% /DS12_CLOCK_HZ=1789773 symphony12.c "/Fe:%TARGDLL%" /link %LNARGS%
if errorlevel 1 exit /b 1
echo    Created %TARGDLL%

del /q symphony12.obj 2>nul

endlocal

