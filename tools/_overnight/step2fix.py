import sys, os
sys.path.insert(0, os.path.dirname(__file__))
from pp import patch
os.chdir(os.path.join(os.path.dirname(__file__), '..', '..', 'Modloader For Cossacks 3', 'core'))
f = 'ScriptPatch.cpp'
patch(f, "line.back() == '\n' || line.back() == ' '", "line.back() == '\\r' || line.back() == ' '")
patch(f, 'last applied cleanly\n";', 'last applied cleanly\\n";')
patch(f, '<< "|" << v << "\n";', '<< "|" << v << "\\n";')
patch(f, '#include <fstream>\n#include <mutex>', '#include <fstream>\n#include <map>\n#include <mutex>')
print('ok')
