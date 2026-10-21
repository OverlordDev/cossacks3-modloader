@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
set OUT=%TEMP%\webtest_build
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /EHsc /std:c++20 /utf-8 /I "%~dp0." /TP "%~dp0main.cpp" /Fo"%OUT%\\" /Fe"%OUT%\webtest.exe" /link user32.lib || exit /b 1
"%OUT%\webtest.exe"
