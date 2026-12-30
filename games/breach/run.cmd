@echo off
rem Launch NEON BREACH (3D first-person wave shooter).
rem Must run with the repo root as CWD so the engine resolves its default font.
cd /d "%~dp0..\.."
if not exist "build-win-release\samples\player\maque_player.exe" (
  echo [run] building release player...
  cmake --build build-win-release --target maque_player || goto :fail
)
build-win-release\samples\player\maque_player.exe games\breach\menu.scn %*
goto :eof
:fail
echo [run] build failed
exit /b 1
