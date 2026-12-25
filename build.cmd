@echo off
setlocal

set "ROOT=%~dp0"
if "%ROOT:~-1%"=="\" set "ROOT=%ROOT:~0,-1%"

set "VCVARS="

rem Prefer vswhere if available
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%I in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
        if exist "%%I\VC\Auxiliary\Build\vcvars32.bat" set "VCVARS=%%I\VC\Auxiliary\Build\vcvars32.bat"
    )
)

rem Fallback common paths (VS 2022 / 2019) without expanding parentheses inside a block
if not defined VCVARS call :try_vcvars "%ProgramFiles%\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles%\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles%\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles%\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles(x86)%\Microsoft Visual Studio\2019\Community\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles(x86)%\Microsoft Visual Studio\2019\Professional\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles(x86)%\Microsoft Visual Studio\2019\Enterprise\VC\Auxiliary\Build\vcvars32.bat"
if not defined VCVARS call :try_vcvars "%ProgramFiles(x86)%\Microsoft Visual Studio\2019\BuildTools\VC\Auxiliary\Build\vcvars32.bat"

if not defined VCVARS (
    echo ERROR: Could not locate Visual Studio vcvars32.bat ^(MSVC x86 build tools^).
    exit /b 1
)

echo Using: "%VCVARS%"
call "%VCVARS%" >nul
if errorlevel 1 (
    echo ERROR: vcvars32.bat failed.
    exit /b 1
)

if not exist "%ROOT%\build" mkdir "%ROOT%\build"
if not exist "%ROOT%\dist"  mkdir "%ROOT%\dist"

echo.
echo === Building dist\boot.exe (XP x86 zero-CRT) ===
cl /nologo /O2 /GS- /Zl /W3 "%ROOT%\src\boot\gc_prime.c" ^
   /Fo:"%ROOT%\build\gc_prime.obj" ^
   /Fe:"%ROOT%\dist\boot.exe" ^
   /link /NODEFAULTLIB /SUBSYSTEM:CONSOLE,5.01 /ENTRY:mainCRTStartup ^
   kernel32.lib ws2_32.lib advapi32.lib
if errorlevel 1 (
    echo ERROR: boot.exe build failed.
    exit /b 1
)

echo.
echo === Building dist\gc_server.exe (XP x86 zero-CRT) ===
cl /nologo /O2 /GS- /Zl /W3 "%ROOT%\src\server\gc_server.c" ^
   /Fo:"%ROOT%\build\gc_server.obj" ^
   /Fe:"%ROOT%\dist\gc_server.exe" ^
   /link /NODEFAULTLIB /SUBSYSTEM:CONSOLE,5.01 /ENTRY:mainCRTStartup ^
   kernel32.lib ws2_32.lib secur32.lib crypt32.lib advapi32.lib
if errorlevel 1 (
    echo ERROR: gc_server.exe build failed.
    exit /b 1
)

where python >nul 2>&1
if not errorlevel 1 (
    echo.
    echo === Auditing PE headers and Windows XP imports ===
    python "%ROOT%\scripts\verify_pe.py" "%ROOT%\dist\boot.exe" "%ROOT%\dist\gc_server.exe"
    if errorlevel 1 (
        echo ERROR: PE verification failed.
        exit /b 1
    )
) else (
    echo.
    echo NOTE: python not found in PATH; skipping scripts\verify_pe.py.
)

echo.
echo === Running boot.exe --selftest ===
"%ROOT%\dist\boot.exe" --selftest
if errorlevel 1 (
    echo ERROR: boot.exe --selftest failed.
    exit /b 1
)

echo.
echo BUILD AND VERIFICATION SUCCEEDED.
echo Outputs:
echo   %ROOT%\dist\boot.exe
echo   %ROOT%\dist\gc_server.exe
exit /b 0

:try_vcvars
if exist "%~1" set "VCVARS=%~1"
exit /b 0
