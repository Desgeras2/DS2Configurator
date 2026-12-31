. "$PSScriptRoot\env.ps1"
$o="$PSScriptRoot\build"; New-Item -ItemType Directory -Force $o,"$o\early" | Out-Null
$srcs=@('dllmain','firstperson','guarded','menu','hud','window','controls','mana','keycaps','prompts') | % { "$src\$_.cpp" }; $srcs += 'inflate','dcx','bnd','aes','ds2archive' | % { "$src\files\$_.cpp" }
$out = cl /nologo /c /std:c++17 /W3 /O2 /Oi /GL /Gy /MT /EHsc /MP /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /D_WINDOWS /D_USRDLL /DUNICODE /D_UNICODE "/I$src" "/Fo$o\\" @srcs
$out | Select-String 'error|warning' | Select-Object -First 30
if ($LASTEXITCODE) { 'COMPILE FAILED'; exit 1 }
link /nologo /DLL /LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS /MACHINE:X64 "/DEF:$src\dinput8.def" "/OUT:$o\DS2Configurator.dll" "/IMPLIB:$o\x.lib" "/MAP:$o\mod.map" (Get-ChildItem $o -Filter *.obj | % FullName) kernel32.lib user32.lib advapi32.lib | Select-String 'error|warning'
Get-Item "$o\DS2Configurator.dll" | % { "$($_.Name) $($_.Length)" }
dumpbin /exports "$o\DS2Configurator.dll" | Select-String 'LoaderMod|DirectInput'
cl /nologo /LD /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS "/I$src" "$src\early\early.cpp" "$src\keycaps.cpp" "/Fo$o\early\\" "/Fe$o\early\DS2ConfiguratorEarly.dll" /link user32.lib | Select-String "error|warning"
Get-Item "$o\early\DS2ConfiguratorEarly.dll" | % { "$($_.Name) $($_.Length)" }

