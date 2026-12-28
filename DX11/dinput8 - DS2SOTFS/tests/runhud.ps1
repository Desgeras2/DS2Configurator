. "$PSScriptRoot\env.ps1"
New-Item -ItemType Directory -Force "$PSScriptRoot\build\hud" | Out-Null
cl /nologo /std:c++17 /O2 /EHa /MT /W3 "/I$src" "$PSScriptRoot\hudtest.cpp" "$src\hud.cpp" "/Fo$PSScriptRoot\build\hud\\" "/Fe$PSScriptRoot\build\hud\hudtest.exe" user32.lib | Select-String 'error|warning'
& "$PSScriptRoot\build\hud\hudtest.exe" 'C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game\DarkSoulsII.exe'
