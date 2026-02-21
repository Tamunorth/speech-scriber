@echo off
cd /d "%~dp0build\Release"
sermon_scribe.exe --model "C:\Users\davie\dev\sermon-scribe\third_party\whisper.cpp\models\ggml-large-v3-turbo.bin" --bibles "C:\Users\davie\dev\sermon-scribe\build\Release\bibles" --output "C:\Users\davie\dev\sermon-scribe\transcripts" --headless
pause
