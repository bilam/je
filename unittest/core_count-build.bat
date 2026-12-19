@echo off
setlocal

if /i "%~1"=="clean" (
    del /f /q core_count-test.exe core_count.obj core_count-test.obj core_count.o core_count-test.o 2>nul
    echo Cleaned build artifacts.
    exit /b 0
)

where cl >nul 2>nul
if %errorlevel%==0 (
    echo Building with MSVC cl...
    cl /nologo /TC /O2 /W4 /I..\jsrc ..\jsrc\core_count.c core_count-test.c /Fe:core_count-test.exe
    goto :done
)

where clang-cl >nul 2>nul
if %errorlevel%==0 (
    echo Building with clang-cl...
    clang-cl /nologo /TC /O2 /W4 /I..\jsrc ..\jsrc\core_count.c core_count-test.c /Fe:core_count-test.exe
    goto :done
)

where gcc >nul 2>nul
if %errorlevel%==0 (
    echo Building with MinGW gcc...
    gcc -O2 -Wall -Wextra -std=c99 -I../jsrc ../jsrc/core_count.c core_count-test.c -o core_count-test.exe
    goto :done
)

echo Error: No C compiler (cl, clang-cl, or gcc) found in PATH.
exit /b 1

:done
if %errorlevel% neq 0 exit /b %errorlevel%
echo Built core_count-test.exe successfully.

if /i "%~1"=="test" (
    echo Running core_count-test.exe...
    .\core_count-test.exe
    exit /b %errorlevel%
)

