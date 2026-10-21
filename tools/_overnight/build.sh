#!/bin/bash
# Сборка ядра с замком build.lock (см. задание ночной сессии). Лог: tools/_overnight/build_<tag>.log
cd "C:/Users/illa/Desktop/Cossacks 3 Modloader/Modloader For Cossacks 3"
tag="${1:-x}"
while [ -e build.lock ]; do echo "build.lock есть, жду..."; sleep 20; done
echo "overnight $tag $(date)" > build.lock
"/c/Program Files/Microsoft Visual Studio/18/Community/MSBuild/Current/Bin/MSBuild.exe" "Modloader For Cossacks 3.slnx" -p:Configuration=Release -p:Platform=x86 -m -nologo -v:minimal > "tools/_overnight/build_$tag.log" 2>&1
rc=$?
rm -f build.lock
echo "msbuild rc=$rc"
grep -E "error|warning C4|Warn|Error" "tools/_overnight/build_$tag.log" | head -30
exit $rc
