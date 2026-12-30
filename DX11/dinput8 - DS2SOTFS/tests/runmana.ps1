param([string]$Spells)
. "$PSScriptRoot\env.ps1"
$o="$PSScriptRoot\build\mana"; New-Item -ItemType Directory -Force $o | Out-Null
cl /nologo /std:c++17 /O2 /EHa /MT /W3 /D_CRT_SECURE_NO_WARNINGS "/I$src" "$PSScriptRoot\manatest.cpp" "/Fo$o\\" "/Fe$o\manatest.exe" user32.lib /link /BASE:0x300000000 | Select-String 'error|warning C4[0-46-9]'
$x='C:\Program Files (x86)\Steam\steamapps\common\Dark Souls II Scholar of the First Sin\Game\DarkSoulsII.exe'
if ($Spells) { & "$o\manatest.exe" $x $Spells } else { & "$o\manatest.exe" $x }      # $Spells: a list made from the player's own files, one line a spell: number, slots, ten castings. It stays out of git
"exit $LASTEXITCODE"
