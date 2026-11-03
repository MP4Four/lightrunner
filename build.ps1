param([switch]$Package, [string]$BuildDir = 'build')
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio/Installer/vswhere.exe'
if (!(Test-Path -LiteralPath $vswhere)) { throw '需要 Visual Studio 2022 C++ 桌面开发工具。' }
$vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$vs) { throw '未找到 Visual Studio C++ 工具。' }
$cmake = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
$ctest = Join-Path $vs 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/ctest.exe'
$buildPath = if ([IO.Path]::IsPathRooted($BuildDir)) {
 [IO.Path]::GetFullPath($BuildDir)
} else {
 [IO.Path]::GetFullPath((Join-Path $root $BuildDir))
}
$configureArgs = @('-S', $root, '-B', $buildPath, '-G', 'Visual Studio 17 2022', '-A', 'x64')
$cache = Join-Path $buildPath 'CMakeCache.txt'
if (Test-Path -LiteralPath $cache) {
 $cacheText = Get-Content -LiteralPath $cache -Raw
 $sourceMatch = [regex]::Match($cacheText, '(?m)^CMAKE_HOME_DIRECTORY:INTERNAL=(.+)\r?$')
 $buildMatch = [regex]::Match($cacheText, '(?m)^CMAKE_CACHEFILE_DIR:INTERNAL=(.+)\r?$')
 $sourceMoved = $sourceMatch.Success -and [IO.Path]::GetFullPath($sourceMatch.Groups[1].Value.Trim()) -ne [IO.Path]::GetFullPath($root)
 $buildMoved = $buildMatch.Success -and [IO.Path]::GetFullPath($buildMatch.Groups[1].Value.Trim()) -ne $buildPath
 if ($sourceMoved -or $buildMoved) {
  Write-Host '检测到项目或构建目录已迁移，重新生成 CMake 缓存。'
  $configureArgs += '--fresh'
 }
}
& $cmake @configureArgs
if ($LASTEXITCODE) { throw '配置失败' }
& $cmake --build $buildPath --config Release --parallel
if ($LASTEXITCODE) { throw '编译失败' }
& $ctest --test-dir $buildPath -C Release --output-on-failure
if ($LASTEXITCODE) { throw '测试失败' }
if ($Package) {
 $dist = Join-Path $root 'dist/LightLauncher-0.3.0'
 New-Item -ItemType Directory -Path $dist -Force | Out-Null
 Copy-Item -LiteralPath (Join-Path $buildPath 'Release/LightLauncher.exe') -Destination $dist -Force
 Copy-Item -LiteralPath (Join-Path $root 'vendor/pinyin.tsv') -Destination $dist -Force
 Copy-Item -LiteralPath (Join-Path $root 'themes') -Destination $dist -Recurse -Force
 Copy-Item -LiteralPath (Join-Path $root 'README.md') -Destination $dist -Force
 Copy-Item -LiteralPath (Join-Path $root 'docs') -Destination $dist -Recurse -Force
 New-Item -ItemType Directory -Path (Join-Path $dist 'licenses') -Force | Out-Null
 Get-ChildItem (Join-Path $root 'vendor/LICENSE*') | Copy-Item -Destination (Join-Path $dist 'licenses') -Force
 # An existing portable folder may contain user data; package only release assets.
 $packageFiles = @('LightLauncher.exe','pinyin.tsv','themes','licenses','README.md','docs') | ForEach-Object { Join-Path $dist $_ }
 Compress-Archive -Path $packageFiles -DestinationPath (Join-Path $root 'dist/LightLauncher-0.3.0-win64.zip') -Force
}
