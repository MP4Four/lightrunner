param([Parameter(Mandatory=$true)][string]$BinaryDir,
      [string]$TerminalPath = (Get-Command wt.exe).Source,
      [string]$ShellPath = (Get-Command pwsh.exe).Source,
      [switch]$CustomCommand)
$ErrorActionPreference = 'Stop'
$exe = Join-Path ([IO.Path]::GetFullPath($BinaryDir)) 'LightLauncher.exe'
$testRoot = Join-Path ([IO.Path]::GetTempPath()) ('LauncherTerminal-' + [guid]::NewGuid().ToString('N'))
$testRoot = Join-Path $testRoot "中文 空格;'&目录"
New-Item -ItemType Directory -Path $testRoot -Force | Out-Null
$script = Join-Path $testRoot "测试;'&脚本.py"
$result = Join-Path $testRoot 'result.json'
$payload = @'
import os,sys,json
with open(sys.argv[1], 'w', encoding='utf-8') as f:
    json.dump({'args':sys.argv[2:],'cwd':os.getcwd(),'parent':os.getppid()},f,ensure_ascii=False)
'@
[IO.File]::WriteAllText($script, $payload, [Text.UTF8Encoding]::new($false))
try {
 $start = [Diagnostics.ProcessStartInfo]::new($exe)
 $start.UseShellExecute = $false
 $start.CreateNoWindow = $true
 $args = '"' + $result + '" "中文 参数" "literal ; & $HOME"'
 foreach ($arg in @('--launch',$script,$args,$testRoot,'terminal',$BinaryDir,$TerminalPath,$ShellPath)) { $start.ArgumentList.Add($arg) }
 if ($CustomCommand) {
   $command = "python %FILE% '" + $result.Replace("'", "''") + "' '中文 参数' 'literal ; & `$HOME'"
   $start.ArgumentList.Add($command)
   $start.ArgumentList.Add('-w 0 new-tab %SHELL% %SHELL_ARGS%')
 }
 $worker = [Diagnostics.Process]::Start($start)
 if (!$worker.WaitForExit(10000)) { $worker.Kill(); throw 'Terminal helper timeout' }
 if ($worker.ExitCode -ne 0) { throw 'Terminal helper failed' }
 $deadline = [DateTime]::UtcNow.AddSeconds(20)
 while (!(Test-Path -LiteralPath $result) -and [DateTime]::UtcNow -lt $deadline) { Start-Sleep -Milliseconds 100 }
 if (!(Test-Path -LiteralPath $result)) { throw 'Windows Terminal did not run Python probe' }
 $data = Get-Content -Raw -LiteralPath $result | ConvertFrom-Json
 if ($data.cwd -ne $testRoot -or $data.args[0] -ne '中文 参数' -or $data.args[1] -ne 'literal ; & $HOME') { throw 'Terminal argv/cwd mismatch' }
 # Close only the pwsh process created for this exact test payload. Existing tabs stay open.
 $parent = Get-CimInstance Win32_Process -Filter "ProcessId=$($data.parent)"
 if ($parent.Name -ne 'pwsh.exe' -or $parent.CommandLine -notmatch '-EncodedCommand\s+(\S+)') { throw 'Unexpected terminal parent' }
 $decoded = [Text.Encoding]::Unicode.GetString([Convert]::FromBase64String($Matches[1]))
 if (!$decoded.Contains($script.Replace("'", "''"))) { throw 'Parent does not match test script' }
 Stop-Process -Id $data.parent
 'PASS: real Windows Terminal new tab -> Python; Unicode/metacharacter arguments; cwd; closed test tab'
} finally {
 $root = [IO.Path]::GetFullPath((Split-Path $testRoot -Parent))
 $temp = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
 if ($root.StartsWith($temp,[StringComparison]::OrdinalIgnoreCase) -and (Split-Path $root -Leaf).StartsWith('LauncherTerminal-')) {
   Remove-Item -LiteralPath $root -Recurse -Force
 }
}
