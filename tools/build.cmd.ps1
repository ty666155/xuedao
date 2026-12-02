$uv = 'C:\Keil_v5\UV4\UV4.exe'
$proj = 'D:\my project\MDK-ARM\my project.uvprojx'
$log = 'D:\my project\tools\build.log'
$q = [char]34
$a = @('-b', ($q + $proj + $q), '-j0', '-o', ($q + $log + $q))
$p = Start-Process -FilePath $uv -ArgumentList $a -Wait -PassThru -NoNewWindow
Write-Output ("UV4 exit=" + $p.ExitCode)
Get-Content $log -Tail 5
