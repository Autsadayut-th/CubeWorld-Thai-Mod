@echo off
setlocal
cd /d "%~dp0"
if not exist build mkdir build
cl /nologo /std:c11 /O2 /MT /utf-8 /LD src\ThaiMod.c /Fo:build\ThaiMod.obj /Fe:build\ThaiMod.dll user32.lib gdi32.lib
exit /b %errorlevel%
