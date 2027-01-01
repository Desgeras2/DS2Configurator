. "$PSScriptRoot\env.ps1"
$t="$PSScriptRoot\build\ui"; New-Item -ItemType Directory -Force "$t\obj","$t\mods" | Out-Null
cl /nologo /LD /std:c++17 /O2 /MT /EHsc /D_CRT_SECURE_NO_WARNINGS "/I$src" "$PSScriptRoot\fakeloader.cpp" "/Fo$t\obj\\" "/Fe$t\d3d11.dll" | Select-String 'error'
$s=@("$PSScriptRoot\main_test.cpp","$PSScriptRoot\menu_test.cpp","$src\firstperson.cpp","$src\guarded.cpp","$src\hud.cpp","$PSScriptRoot\window_test.cpp","$src\controls.cpp","$src\mana.cpp","$src\keycaps.cpp","$src\prompts.cpp")+('inflate','dcx','bnd','aes','ds2archive'|%{"$src\files\$_.cpp"})
cl /nologo /LD /MP /std:c++17 /O2 /MT /EHsc /DUNICODE /D_UNICODE "/I$src" @s "/Fo$t\obj\\" "/Fe$t\mods\DS2Configurator.dll" user32.lib advapi32.lib /link "/DEF:$src\dinput8.def" "/OUT:$t\mods\DS2Configurator.dll" "/MAP:$t\mod.map" | Select-String 'error'
cl /nologo /LD /MT "$PSScriptRoot\fakepad.cpp" "/Fo$t\obj\\" "/Fe$t\XINPUT1_3.dll" /link "/DEF:$PSScriptRoot\fakepad.def" "/IMPLIB:$t\pad.lib" | Select-String error
cl /nologo /std:c++17 /O2 /MT /EHsc "$PSScriptRoot\uitest.cpp" "$t\pad.lib" "/Fo$t\obj\\" "/Fe$t\uitest.exe" | Select-String 'error'
cl /nologo /LD /MT /O2 "$PSScriptRoot\fakecampaigns.cpp" "/Fo$t\obj\\" "/Fe$t\DS2Campaigns.dll" | Select-String 'error'
$g='C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game'
Get-Content "$g\DLLMods\DS2Configurator.txt" | ? { $_ -notmatch "^HUD |^First Person Viewmodel FOV|^Keyboard Preset|^Crouch|^Swimming|^Real Jumping" } | Set-Content "$t\mods\DS2Configurator.txt" -Encoding ascii; Copy-Item "$t\mods\DS2Configurator.txt" "$t\before.txt" -Force
$log="$t\mods\DS2Configurator.log"; if(Test-Path $log){Clear-Content $log}
$env:DS2CONFIGURATOR_GAME=$g
& "$t\uitest.exe" "$t\d3d11.dll" "$t\mods\DS2Configurator.dll" "$t"
"--- log"; Get-Content $log
"--- what changed in the file"; Compare-Object (Get-Content "$t\before.txt") (Get-Content "$t\mods\DS2Configurator.txt") | % { "$($_.SideIndicator) $($_.InputObject)" }
Add-Type -AssemblyName System.Drawing
Get-ChildItem "$t\*.bmp" | % { $b=[Drawing.Image]::FromFile($_.FullName); $b.Save(($_.FullName -replace 'bmp$','png')); $b.Dispose(); Remove-Item $_.FullName }


