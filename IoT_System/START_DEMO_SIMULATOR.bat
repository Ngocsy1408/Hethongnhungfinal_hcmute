@echo off
chcp 65001 >nul
title HCMUTE Motorcycle Blackbox - Bo Gia Lap Hanh Trinh Xe May
cd /d "%~dp0"
echo ====================================================================
echo   CHAY BO GIA LAP ESP32-S3 + STM32 QUANH KHU VUC DH SPKT (HCMUTE)
echo ====================================================================
node simulator/esp32_simulator.js --auto-crash
pause
