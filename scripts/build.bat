@echo off
rem Builds build\LightDataDiff.exe and its tests, runs them, and checks size and imported DLLs.
rem "build.bat app" stops after the program. "build.bat bench" also builds the benchmark, and
rem "build.bat window" the window with options to measure it and take pictures.
rem "build.bat asan" runs the tests with AddressSanitizer, if some Visual Studio has it for x64.
setlocal
for %%I in ("%~dp0..") do set "ROOT=%%~fI"
set "VCVARS="
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%V in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VCVARS=%%V\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo error: Visual Studio C++ build tools not found
    exit /b 1
)
call "%VCVARS%" >nul 2>&1
for %%D in (obj obj\ui test test\ui) do if not exist "%ROOT%\build\%%D" mkdir "%ROOT%\build\%%D"
cd /d "%ROOT%"
if /i "%~1"=="asan" goto asan

set "CORE=src\core\buffer.cpp src\core\text.cpp src\core\value.cpp src\core\table.cpp src\core\csv.cpp src\core\zip.cpp src\core\xml.cpp src\core\xlsx.cpp src\core\compare.cpp"
set "PLATFORM=src\platform\memory.cpp src\platform\files.cpp src\platform\load.cpp src\platform\language.cpp src\platform\messages.cpp src\platform\arguments.cpp"
set "UI=src\ui\canvas.cpp src\ui\theme.cpp src\ui\document.cpp src\ui\table.cpp src\ui\summary.cpp src\ui\settings.cpp src\ui\search.cpp src\ui\export.cpp src\ui\access.cpp src\ui\paint.cpp src\ui\window.cpp"
set "LIBS=kernel32.lib user32.lib gdi32.lib shell32.lib advapi32.lib"
set "COMMON=/nologo /MP /std:c++17 /utf-8 /W4 /WX /GL /Gy /GR- /GS /guard:cf /Zc:inline /DUNICODE /D_UNICODE /DNOMINMAX /DWIN32_LEAN_AND_MEAN /D_WIN32_WINNT=0x0A00"
set "RELEASE=%COMMON% /EHs-c- /D_HAS_EXCEPTIONS=0 /D_USE_STD_VECTOR_ALGORITHMS=0 /MT"
rem Outside of the core nothing is slow: 45 KB less.
set "SMALL=/O1 /Ob1"
rem The C library comes with Windows, except for the part that depends on the compiler.
set "LINKFLAGS=/nologo /LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO /guard:cf /CETCOMPAT /DEPENDENTLOADFLAG:0x800 /NODEFAULTLIB:libucrt.lib /DEFAULTLIB:ucrt.lib"

cl %RELEASE% /O2 /c %CORE% /Fo:build\obj\ || exit /b 1
cl %RELEASE% %SMALL% /c src\core\json.cpp src\core\xlsx_write.cpp %PLATFORM% src\platform\automatic.cpp /Fo:build\obj\ || exit /b 1
cl %RELEASE% %SMALL% /c %UI% src\main.cpp /Fo:build\obj\ui\ || exit /b 1
rc /nologo /fo build\obj\app.res resources\app.rc || exit /b 1
set "OBJ=build\obj\buffer.obj build\obj\text.obj build\obj\value.obj build\obj\table.obj build\obj\csv.obj build\obj\zip.obj build\obj\xml.obj build\obj\xlsx.obj build\obj\compare.obj build\obj\json.obj build\obj\xlsx_write.obj build\obj\memory.obj build\obj\files.obj build\obj\load.obj build\obj\language.obj build\obj\messages.obj build\obj\arguments.obj build\obj\automatic.obj"
link %LINKFLAGS% /SUBSYSTEM:WINDOWS /OUT:build\LightDataDiff.exe %OBJ% build\obj\ui\*.obj build\obj\app.res %LIBS% || exit /b 1

for %%F in (build\LightDataDiff.exe) do set "SIZE=%%~zF"
echo LightDataDiff.exe: %SIZE% bytes
if %SIZE% GTR 409600 (
    echo error: larger than 400 KB
    exit /b 1
)
dumpbin /nologo /dependents build\LightDataDiff.exe | findstr /i /r "\.dll$" | findstr /v /i "KERNEL32.dll USER32.dll SHELL32.dll GDI32.dll ADVAPI32.dll api-ms-win-crt-" && (
    echo error: imports a DLL that is not in the list
    exit /b 1
)
if /i "%~1"=="app" exit /b 0

if /i "%~1"=="window" (
    cl %RELEASE% %SMALL% /DLDD_MEASURE /D_CRT_SECURE_NO_WARNINGS /c %UI% src\ui\measure.cpp src\main.cpp /Fo:build\test\ui\ || exit /b 1
    link %LINKFLAGS% /SUBSYSTEM:WINDOWS /OUT:build\test\window.exe build\test\ui\*.obj %OBJ% build\obj\app.res %LIBS% || exit /b 1
    exit /b 0
)

if /i "%~1"=="bench" (
    cl %RELEASE% /O2 /D_CRT_SECURE_NO_WARNINGS /c src\tests\bench.cpp /Fo:build\test\ || exit /b 1
    link %LINKFLAGS% /SUBSYSTEM:CONSOLE /OUT:build\test\bench.exe build\test\bench.obj %OBJ% kernel32.lib legacy_stdio_definitions.lib || exit /b 1
    exit /b 0
)

rem The tests bring their own memory functions, so they can make any of them fail.
cl /nologo /MP /FS /std:c++17 /utf-8 /W4 /WX /O2 /EHsc /MT /Zi /DLDD_CHECK_BOUNDS /D_CRT_SECURE_NO_WARNINGS src\tests\tests.cpp src\tests\naive.cpp src\tests\workbook.cpp %CORE% src\core\json.cpp src\core\xlsx_write.cpp /Fo:build\test\ /Fd:build\test\ /Fe:build\test\tests.exe /link /INCREMENTAL:NO || exit /b 1
build\test\tests.exe || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\test-exe.ps1 || exit /b 1
echo TEST_OK
echo BUILD_OK
exit /b 0

:asan
set "ASANLIB="
if exist "%VSWHERE%" for /f "usebackq tokens=*" %%V in (`"%VSWHERE%" -all -products * -find VC\Tools\MSVC\*\bin\Hostx64\x64\clang_rt.asan_dynamic-x86_64.dll`) do set "ASANLIB=%%V"
if not defined ASANLIB (
    echo error: install "C++ AddressSanitizer" with Visual Studio Installer
    exit /b 1
)
rem That compiler may be older than the one of the program, so its folders go first.
for %%D in ("%ASANLIB%\..\..\..\..") do set "TOOLS=%%~fD"
set "INCLUDE=%TOOLS%\include;%INCLUDE%"
set "LIB=%TOOLS%\lib\x64;%LIB%"
set "PATH=%TOOLS%\bin\Hostx64\x64;%PATH%"
if not exist build\asan mkdir build\asan
copy /y "%ASANLIB%" build\asan\ >nul
cl /nologo /MP /FS /std:c++17 /utf-8 /O1 /EHsc /MT /Zi /fsanitize=address /DLDD_CHECK_BOUNDS /D_CRT_SECURE_NO_WARNINGS src\tests\tests.cpp src\tests\naive.cpp src\tests\workbook.cpp src\core\buffer.cpp src\core\text.cpp src\core\value.cpp src\core\table.cpp src\core\csv.cpp src\core\zip.cpp src\core\xml.cpp src\core\xlsx.cpp src\core\compare.cpp src\core\json.cpp src\core\xlsx_write.cpp /Fo:build\asan\ /Fd:build\asan\ /Fe:build\asan\tests.exe /link /INCREMENTAL:NO || exit /b 1
build\asan\tests.exe || exit /b 1
echo ASAN_OK
exit /b 0
