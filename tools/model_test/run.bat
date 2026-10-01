@echo off
rem Сборка и запуск стенда ModelConvert. Пример: run.bat osm examples\mods\model_example\models\box.glb %TEMP%\out
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
set OUT=%TEMP%\model_test_build
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /O2 /EHsc /std:c++20 /I "%~dp0." "%~dp0main.cpp" /Fo"%OUT%\\" /Fe"%OUT%\model_test.exe" ole32.lib windowscodecs.lib || exit /b 1
"%OUT%\model_test.exe" %*
