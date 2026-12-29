@echo off
chcp 936 >nul
echo ==================================================================
echo   MiniOS 学生端一键自检与性能剖析工具（W1~W4）
echo ==================================================================
where python >nul 2>nul
if %errorlevel% neq 0 (
    echo [错误] 未检测到 Python 3，请先安装 Python 或在命令行手动运行。
    pause
    exit /b 1
)
python "%~dp0accept.py"
pause
