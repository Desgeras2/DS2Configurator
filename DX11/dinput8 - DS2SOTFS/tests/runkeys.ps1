param([string]$Out = "$PSScriptRoot\build\keys")
. "$PSScriptRoot\env.ps1"
New-Item -ItemType Directory -Force "$PSScriptRoot\build\keys",$Out | Out-Null
cl /nologo /std:c++17 /O2 /EHsc /MT /W3 /D_CRT_SECURE_NO_WARNINGS "/I$src" "$PSScriptRoot\keytest.cpp" "$src\files\dcx.cpp" "$src\files\inflate.cpp" "/Fo$PSScriptRoot\build\keys\\" "/Fe$PSScriptRoot\build\keys\keytest.exe" user32.lib | Select-String 'error|warning'
& "$PSScriptRoot\build\keys\keytest.exe" 'C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game' $Out
"exit $LASTEXITCODE"