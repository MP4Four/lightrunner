param([Parameter(Mandatory=$true)][string]$BinaryDir)
$ErrorActionPreference = 'Stop'
$exe = Join-Path $BinaryDir 'LightLauncher.exe'
$probe = Join-Path $BinaryDir 'launch_probe.exe'
$testRoot = Join-Path ([IO.Path]::GetTempPath()) ('LightLauncher-Integration-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $testRoot -Force | Out-Null
try {
 $work = Join-Path $testRoot '中文 工作目录'
 New-Item -ItemType Directory -Path $work -Force | Out-Null
 $output = Join-Path $testRoot 'result.json'
 # .NET ArgumentList preserves each boundary for the helper invocation.
 $start = [Diagnostics.ProcessStartInfo]::new($exe)
 $start.UseShellExecute = $false
 $start.CreateNoWindow = $true
 foreach ($arg in @('--launch',$probe,('"' + $output + '" "中文 参数" "value with spaces"'),$work,'open',$BinaryDir)) {
   $start.ArgumentList.Add($arg)
 }
 $process = [Diagnostics.Process]::Start($start)
 if (!$process.WaitForExit(10000)) { $process.Kill(); throw 'Launch helper timeout' }
 if ($process.ExitCode -ne 0) { throw 'Launch helper failed' }
 $deadline = [DateTime]::UtcNow.AddSeconds(10)
 while (!(Test-Path -LiteralPath $output) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 100 }
 if (!(Test-Path -LiteralPath $output)) { throw 'Target did not write result' }
 $data = Get-Content -Raw -LiteralPath $output | ConvertFrom-Json
 if ($data.args[0] -ne '中文 参数' -or $data.args[1] -ne 'value with spaces' -or $data.cwd -ne $work) { throw 'Argument or working directory mismatch' }

 $linkOutput = Join-Path $testRoot 'shortcut-result.json'
 $linkPath = Join-Path $testRoot '测试 快捷方式.lnk'
 $shell = New-Object -ComObject WScript.Shell
 $link = $shell.CreateShortcut($linkPath)
 $link.TargetPath = $probe
 $link.Arguments = '"' + $linkOutput + '" "来自快捷方式"'
 $link.WorkingDirectory = $work
 $link.Save()
 [void][Runtime.InteropServices.Marshal]::ReleaseComObject($link)
 [void][Runtime.InteropServices.Marshal]::ReleaseComObject($shell)
 $start.ArgumentList.Clear()
 foreach ($arg in @('--launch',$linkPath,'','','open',$BinaryDir)) { $start.ArgumentList.Add($arg) }
 $process = [Diagnostics.Process]::Start($start)
 if (!$process.WaitForExit(10000)) { $process.Kill(); throw 'Shortcut helper timeout' }
 $deadline = [DateTime]::UtcNow.AddSeconds(10)
 while (!(Test-Path -LiteralPath $linkOutput) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 100 }
 if (!(Test-Path -LiteralPath $linkOutput)) { throw 'Shortcut target did not write result' }
 $data = Get-Content -Raw -LiteralPath $linkOutput | ConvertFrom-Json
 if ($data.args[0] -ne '来自快捷方式' -or $data.cwd -ne $work) { throw 'Shortcut arguments lost' }
 'PASS: Unicode path, spaced arguments, working directory, native .lnk execution'
} finally {
 $resolved = [IO.Path]::GetFullPath($testRoot)
 $tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
 if ($resolved.StartsWith($tempRoot,[StringComparison]::OrdinalIgnoreCase) -and (Split-Path $resolved -Leaf).StartsWith('LightLauncher-Integration-')) {
   Remove-Item -LiteralPath $resolved -Recurse -Force
 }
}
