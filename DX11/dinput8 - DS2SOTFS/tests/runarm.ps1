. "$PSScriptRoot\env.ps1"
$o="$PSScriptRoot\build\arm"; New-Item -ItemType Directory -Force $o | Out-Null
cl /nologo /std:c++17 /O2 /EHa /MT /W3 /D_CRT_SECURE_NO_WARNINGS "/DSOURCE=\`"firstperson.cpp\`"" "/I$src" "$PSScriptRoot\armtest.cpp" "/Fo$o\\" "/Fe$o\armtest.exe" user32.lib | Select-String 'error|warning C4[1-9]'
& "$o\armtest.exe"
"exit $LASTEXITCODE"
