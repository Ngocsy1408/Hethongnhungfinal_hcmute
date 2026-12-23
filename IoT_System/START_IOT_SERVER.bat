@echo off
chcp 65001 >nul
title HCMUTE Motorcycle Blackbox - IoT Cloud Server & MQTT Broker
cd /d "%~dp0"
echo ====================================================================
echo   KHOI DONG IOT CLOUD SERVER, MQTT BROKER ^& WEB DASHBOARD (PORT 3000)
echo ====================================================================
start "" "http://localhost:3000"
node server/index.js
pause
