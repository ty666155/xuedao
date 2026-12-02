$j = 'D:\jlink\JLink_V632i\JLink.exe'
$sc = 'D:\my project\tools\flash_f407.jlink'
$o = 'D:\my project\tools\flash.log'
$p = Start-Process -FilePath $j -ArgumentList @('-CommanderScript', ('"' + $sc + '"')) -RedirectStandardOutput $o -RedirectStandardError ($o + '.err') -PassThru -NoNewWindow
if (-not $p.WaitForExit(120000)) { $p.Kill(); Write-Output 'TIMEOUT' }
Get-Content $o | Select-String -Pattern 'O.K.|Erasing|Error|FAILED' | Select-Object -Last 8
