. "$PSScriptRoot\env.ps1"
New-Item -ItemType Directory -Force "$PSScriptRoot\build\win" | Out-Null
cl /nologo /std:c++17 /O2 /EHa /MT /W3 /D_CRT_SECURE_NO_WARNINGS "/I$src" "$PSScriptRoot\wintest.cpp" "/Fo$PSScriptRoot\build\win\\" "/Fe$PSScriptRoot\build\win\wintest.exe" user32.lib | Select-String 'error|warning'
$x='C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game\DarkSoulsII.exe'; $w="$PSScriptRoot\build\win"
foreach($k in 'on','off'){ New-Item -ItemType Directory -Force "$w\$k\Early" | Out-Null; Copy-Item "$PSScriptRoot\build\early\DS2ConfiguratorEarly.dll" "$w\$k\Early" -Force }
$c=Get-Content ($x.Replace('DarkSoulsII.exe','DLLMods\DS2Configurator.txt')); $c | Set-Content "$w\on\DS2Configurator.txt" -Encoding ascii; $c -replace '^Borderless = True','Borderless = False' | Set-Content "$w\off\DS2Configurator.txt" -Encoding ascii
'== his settings, whole run'; & "$w\wintest.exe" $x "$w\on\Early\DS2ConfiguratorEarly.dll"
'== borderless off'; & "$w\wintest.exe" $x "$w\off\Early\DS2ConfiguratorEarly.dll" only
'== without the early part'; & "$w\wintest.exe" $x
