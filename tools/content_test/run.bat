@echo off
rem Сборка и запуск стенда Content::Generate. Пример:
rem   run.bat "C:\Program Files (x86)\Steam\steamapps\common\Cossacks 3" %TEMP%\content_out examples\mods\anim_model_example
setlocal enabledelayedexpansion
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars32.bat" >nul
set ROOT=%~dp0..\..
set OUT=%TEMP%\content_test_build
if not exist "%OUT%" mkdir "%OUT%"
set PROJ=%ROOT%\Modloader For Cossacks 3
set LUA=%ROOT%\external\lua
set LUASRC=
for %%n in (lapi lauxlib lbaselib lcode lcorolib lctype ldblib ldebug ldo ldump lfunc lgc linit liolib llex lmathlib lmem loadlib lobject lopcodes loslib lparser lstate lstring lstrlib ltable ltablib ltm lundump lutf8lib lvm lzio) do set LUASRC=!LUASRC! "%LUA%\%%n.c"
cl /nologo /O1 /EHsc /std:c++20 /D_CRT_SECURE_NO_WARNINGS /I "%PROJ%" /I "%PROJ%\core" /I "%LUA%" /I "%ROOT%\external\minhook\include" /TP "%~dp0main.cpp" "%PROJ%\core\Content.cpp" "%PROJ%\core\ModelConvert.cpp" "%PROJ%\core\ScriptPatch.cpp" !LUASRC! /Fo"%OUT%\\" /Fe"%OUT%\content_test.exe" /link ole32.lib windowscodecs.lib user32.lib || exit /b 1
"%OUT%\content_test.exe" %*
