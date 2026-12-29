@echo off
chcp 65001 >nul
title BookShelf 3DS - WiFi 安装/更新服务 (端口 8000)
cd /d "%~dp0"
echo.
echo  ============================================================
echo    BookShelf 3DS  ·  WiFi 安装 / 更新服务
echo    保持本窗口打开；3DS：FBI -^> Remote Install -^> Scan QR Code
echo    扫码安装，或手动输入窗口中显示的 http://192.168.x.x:8000/xxx.cia
echo  ============================================================
echo.
"python" "%~dp0tools\serve_install.py" --port 8000
echo.
echo  [服务已结束] 如果上方有报错，请把窗口内容截图反馈。
pause
