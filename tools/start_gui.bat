@echo off
chcp 936 >nul
setlocal EnableDelayedExpansion
title MiniOS Studio 启动器
echo ==================================================================
echo   MiniOS Studio 专业剖析工作台（零侵入图形化仿真与自检工具）
echo ==================================================================

set "SCRIPT=%~dp0minios_studio.py"
if not exist "%SCRIPT%" (
    for %%F in ("%~dp0*minios*studio*.py") do (
        if not defined FOUND_SCRIPT set "FOUND_SCRIPT=%%~fF"
    )
    if defined FOUND_SCRIPT (
        set "SCRIPT=!FOUND_SCRIPT!"
    ) else (
        echo [错误] 未找到脚本文件: "%~dp0minios_studio.py"
        echo        请确认 start_gui.bat 与 minios_studio.py 位于同一 tools 目录中，且文件名拼写正确。
        echo.
        pause
        exit /b 1
    )
)

set "PY_CMD="
set "STORE_STUB=0"

:: 检测 python 是否被 Microsoft Store 别名占用
for /f "delims=" %%P in ('where python 2^>nul') do (
    echo "%%P" | findstr /i "WindowsApps" >nul && set "STORE_STUB=1"
)

:: 依次实测 python / py -3 / python3 是否真正可执行且版本 >= 3.7
python -c "import sys; raise SystemExit(0 if sys.version_info >= (3, 7) else 1)" >nul 2>nul
if %errorlevel% equ 0 (
    set "PY_CMD=python"
    goto :run_studio
)

py -3 -c "import sys; raise SystemExit(0 if sys.version_info >= (3, 7) else 1)" >nul 2>nul
if %errorlevel% equ 0 (
    set "PY_CMD=py -3"
    goto :run_studio
)

python3 -c "import sys; raise SystemExit(0 if sys.version_info >= (3, 7) else 1)" >nul 2>nul
if %errorlevel% equ 0 (
    set "PY_CMD=python3"
    goto :run_studio
)

echo.
echo [错误] 未检测到可用的 Python 3.7 及以上运行环境！
if "%STORE_STUB%"=="1" (
    echo.
    echo [原因定位] 当前系统的 python 命令被 Microsoft Store 占位别名占用（WindowsApps）。
    echo [解决方法]
    echo   1. 打开 Windows【设置】-【应用】-【高级应用设置】-【应用执行别名】，
    echo      关闭 "应用安装程序 (python.exe)" 与 "python3.exe"；
    echo   2. 前往 https://www.python.org/downloads/ 下载安装 Python 3.8~3.12，
    echo      安装界面底部务必勾选 "Add Python to PATH"，完成后重新双击本脚本。
) else (
    echo.
    echo [解决方法]
    echo   请前往 https://www.python.org/downloads/ 下载安装 Python 3.8~3.12，
    echo   安装界面底部务必勾选 "Add Python to PATH"，完成后重新双击本脚本。
)
echo.
pause
exit /b 1

:run_studio
echo [信息] 使用解释器: %PY_CMD%
echo [信息] 启动脚本  : "%SCRIPT%"
echo.
%PY_CMD% "%SCRIPT%" %*
set "RC=%errorlevel%"
if %RC% neq 0 (
    echo.
    echo [错误] MiniOS Studio 异常退出（退出码: %RC%），请查看上方报错信息。
    pause
    exit /b %RC%
)
pause
