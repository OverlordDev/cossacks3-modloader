@echo off
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
set ROOT=%~dp0..\..\..
set PROJ=%ROOT%\Modloader For Cossacks 3
set OUT=%TEMP%\patchtest_build
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /O1 /EHsc /std:c++20 /utf-8 /D_CRT_SECURE_NO_WARNINGS /I "%PROJ%" /I "%PROJ%\core" /I "%ROOT%\external\lua" /I "%ROOT%\external\minhook\include" /TP "%~dp0main2.cpp" "%PROJ%\core\ScriptPatch.cpp" /Fo"%OUT%\\" /Fe"%OUT%\patchtest2.exe" /link user32.lib || exit /b 1
"%OUT%\patchtest2.exe"
