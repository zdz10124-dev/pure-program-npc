@echo off
chcp 65001 >nul
cd /d "%~dp0"
if not exist "build\Release\npc_cli.exe" (
    echo 请先运行: python -m cmake --build build --config Release --parallel
    pause
    exit /b 1
)
"build\Release\npc_cli.exe" "content\village.json" "village-chief" %*
pause
