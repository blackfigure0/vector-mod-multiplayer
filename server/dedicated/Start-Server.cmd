@echo off
setlocal
set "prepare=%~dp0prepare"
"%prepare%\runtime\python.exe" -B "%prepare%\tools\prepare_local_content.py" --verify --server --output "%~dp0." >nul 2>nul
if errorlevel 1 (
    if not defined VECTOR_GAME (
        echo Set VECTOR_GAME to the directory containing your own Vector game files.
        exit /b 2
    )
    "%prepare%\runtime\python.exe" -B "%prepare%\tools\prepare_local_content.py" --server --game "%VECTOR_GAME%" --output "%~dp0."
    if errorlevel 1 exit /b 1
)
set "config=%~1"
if not defined config set "config=%~dp0server.json"
"%~dp0vector-game-server.exe" "%config%"
exit /b %errorlevel%