$msvc = "$env:LOCALAPPDATA\msvc"
$vc = (Get-ChildItem "$msvc\VC\Tools\MSVC" -Directory | Sort-Object { [version]$_.Name } | Select-Object -Last 1).FullName
$kits = "$msvc\sdk\Windows Kits\10"
$sdk = (Get-ChildItem "$kits\Include" -Directory | Sort-Object { [version]$_.Name } | Select-Object -Last 1).Name
$env:INCLUDE = (@("$vc\include") + ('ucrt','shared','um','winrt' | % { "$kits\Include\$sdk\$_" })) -join ';'
$env:LIB = "$vc\lib\x64;$kits\Lib\$sdk\ucrt\x64;$kits\Lib\$sdk\um\x64"
$env:PATH = "$vc\bin\Hostx64\x64;$kits\bin\$sdk\x64;" + $env:PATH
$src = "$(Split-Path $PSScriptRoot)\dinput8"
