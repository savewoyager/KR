@echo off
rem ============================================================
rem  Run all tests (tests\ok_*.txt, tests\err_*.txt)
rem  Uses existing Project1.exe from Visual Studio build (no build step)
rem ============================================================
chcp 65001 >nul
setlocal
cd /d "%~dp0"

rem ---- Locate exe ----
set "EXE="
for %%P in (
    "x64\Debug\Project1.exe"
    "x64\Release\Project1.exe"
    "Debug\Project1.exe"
    "Release\Project1.exe"
    "build\confgen.exe"
    "confgen.exe"
) do (
    if not defined EXE if exist "%%~P" set "EXE=%%~P"
)

if not defined EXE (
    echo ERROR: Project1.exe not found. Build the project in Visual Studio first.
    echo Looked in: x64\Debug, x64\Release, Debug, Release, build, .\
    exit /b 2
)
echo Using: %EXE%
echo.

if not exist build mkdir build

echo Running tests...
echo.
set PASS=0
set FAIL=0

echo --- Valid inputs: output must match tests\*.expected ---
for %%F in (tests\ok_*.txt) do (
    "%EXE%" < "%%F" > "build\%%~nF.out" 2> "build\%%~nF.err"
    if errorlevel 1 (
        echo [FAIL] %%~nF - unexpected error:
        type "build\%%~nF.err"
        set /a FAIL+=1
    ) else (
        fc /L "build\%%~nF.out" "tests\%%~nF.expected" >nul
        if errorlevel 1 (
            echo [FAIL] %%~nF - output differs from expected
            set /a FAIL+=1
        ) else (
            echo [ OK ] %%~nF
            set /a PASS+=1
        )
    )
)

echo.
echo --- Invalid inputs: must be rejected with a syntax error ---
for %%F in (tests\err_*.txt) do (
    "%EXE%" < "%%F" > "build\%%~nF.out" 2> "build\%%~nF.err"
    if errorlevel 1 (
        echo [ OK ] %%~nF
        type "build\%%~nF.err"
        set /a PASS+=1
    ) else (
        echo [FAIL] %%~nF - error was NOT detected
        set /a FAIL+=1
    )
)

echo.
echo --- Examples from three domains ---
for %%F in (tests\ok_example_*.txt) do (
    echo.
    echo ##### %%~nF #####
    type "%%F"
    echo ----- YAML -----
    type "build\%%~nF.out"
)

echo.
echo ============================================================
echo  Passed: %PASS%   Failed: %FAIL%
echo ============================================================
if %FAIL% gtr 0 exit /b 1
exit /b 0