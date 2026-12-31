. "$PSScriptRoot\env.ps1"
$o="$PSScriptRoot\build\prompts"; New-Item -ItemType Directory -Force $o | Out-Null
cl /nologo /std:c++17 /O2 /EHa /MT /W3 /D_CRT_SECURE_NO_WARNINGS "/I$src" "$PSScriptRoot\prompttest.cpp" "$src\files\dcx.cpp" "$src\files\inflate.cpp" "/Fo$o\\" "/Fe$o\prompttest.exe" user32.lib /link /BASE:0x300000000 | Select-String 'error|warning'
$g='C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game'
& "$o\prompttest.exe" "$g\DarkSoulsII.exe" $g
"exit $LASTEXITCODE"