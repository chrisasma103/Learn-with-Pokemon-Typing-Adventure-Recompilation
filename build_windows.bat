@echo off
setlocal
cd /d "%~dp0"

where python >nul 2>&1
if %errorlevel%==0 (
    set "PY=python"
) else (
    where py >nul 2>&1
    if %errorlevel%==0 (
        set "PY=py -3"
    ) else (
        echo ERROR: Python 3 was not found in PATH.
        echo Install Python 3 from https://www.python.org/downloads/ and check "Add Python to PATH".
        pause
        exit /b 1
    )
)

%PY% tools\build_win.py %*
if errorlevel 1 (
    echo.
    echo Build failed. See error message above.
    pause
    exit /b 1
)

echo.
echo Done! Run build\pokemon_typing_adventure.exe to play.
pause
