@echo off
rem Double-click to launch ThunderSkin. Builds first if the exe is missing.
cd /d "%~dp0"
if exist "build\thunderskin.exe" goto run

echo build\thunderskin.exe not found -- building first...
rem Plain "bash" resolves to the broken WSL stub (C:\Windows\System32\bash.exe, no distro).
rem Must use Git Bash explicitly (see AGENTS.md, same trap as from PowerShell).
if exist "C:\Program Files\Git\bin\bash.exe" (
    "C:\Program Files\Git\bin\bash.exe" build.sh app || exit /b 1
    goto run
)
if exist "%LOCALAPPDATA%\Programs\Git\bin\bash.exe" (
    "%LOCALAPPDATA%\Programs\Git\bin\bash.exe" build.sh app || exit /b 1
    goto run
)
echo Git Bash not found in the usual locations. Open "Git Bash" and run: bash build.sh
pause
exit /b 1

:run
start "" "build\thunderskin.exe" %*
