@echo off
setlocal
set "game=%~1"
if not defined game set "game=%VECTOR_GAME%"
if not defined game (
    echo Usage: Start-Mod.cmd "C:\path\to\Vector.exe" [profile]
    exit /b 2
)
set "resources=%~dp0data\mods\vector.multiplayer\resources"
set "prepare=%resources%\prepare"
"%prepare%\runtime\python.exe" -B "%prepare%\tools\prepare_local_content.py" --verify --output "%resources%" >nul 2>nul
if errorlevel 1 (
    "%prepare%\runtime\python.exe" -B "%prepare%\tools\prepare_local_content.py" --game "%game%" --output "%resources%"
    if errorlevel 1 exit /b 1
)
set "preview=%~dp0data\mods\vector.appearance\resources\preview.bin"
if not exist "%preview%" (
    "%~dp0bin\appearance-prepare-preview.exe" --game "%game%" --output "%preview%"
    if errorlevel 1 exit /b 1
)
set "profile=%~2"
if not defined profile set "profile=auto"
"%~dp0bin\vmod.exe" --data "%~dp0data" run --game "%game%" --profile "%profile%"
exit /b %errorlevel%