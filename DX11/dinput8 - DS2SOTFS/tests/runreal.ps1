. "$PSScriptRoot\env.ps1"
New-Item -ItemType Directory -Force "$PSScriptRoot\build\real" | Out-Null
cl /nologo /std:c++17 /O2 /EHa /MT /W3 /D_CRT_SECURE_NO_WARNINGS "/I$src" "$PSScriptRoot\realtest.cpp" "/Fo$PSScriptRoot\build\real\\" "/Fe$PSScriptRoot\build\real\realtest.exe" user32.lib /link /BASE:0x300000000 | Select-String 'error|warning C4[0-46-9]'
& "$PSScriptRoot\build\real\realtest.exe" 'C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game\DarkSoulsII.exe'
"exit $LASTEXITCODE"
