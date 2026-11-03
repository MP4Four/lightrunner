param([Parameter(Mandatory=$true)][string]$BinaryDir)
$ErrorActionPreference = 'Stop'
$result = Join-Path $BinaryDir 'smoke-result.txt'
if (Test-Path -LiteralPath $result) { Remove-Item -LiteralPath $result -Force }
$process = Start-Process -FilePath (Join-Path $BinaryDir 'LightLauncher.exe') -ArgumentList '--smoke-test' -WindowStyle Hidden -PassThru
if (!$process.WaitForExit(15000)) { $process.Kill(); throw 'GUI smoke test timeout' }
if (!(Test-Path -LiteralPath $result)) { throw 'GUI smoke test produced no result' }
$text = Get-Content -Raw -LiteralPath $result
if (!$text.StartsWith('PASS:')) { throw $text }
$text
