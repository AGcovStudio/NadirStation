param([Parameter(Mandatory)][string]$Build, [string]$Stage)
$ErrorActionPreference = 'Stop'
$kit = Join-Path $Build 'drivers/airspy'
$source = if ($env:NADIR_AIRSPY_RUNTIME) { $env:NADIR_AIRSPY_RUNTIME } else { $kit }
if (!$Stage -and !$env:NADIR_AIRSPY_RUNTIME -and !(Test-Path -LiteralPath (Join-Path $kit 'airspy.dll'))) {
    Write-Warning 'Airspy runtime not deployed. Set NADIR_AIRSPY_RUNTIME to the tested x64 runtime folder.'
    return
}
# SatDump x64 runtime set. Never package a driver directory wholesale.
$expected = @{
    'airspy.dll' = '41aea5fe93c4f7d9ae48572c3eaec3bb2753f86fef945d4a88a4536f4ac28cc0'
    'pthreadVC3.dll' = '0f9f80c482c6c96ed13f51075e461d147456512ee02ef8a6d2ca6d7a6aac052d'
    'libusb-1.0.dll' = '3bef9cc653f65c57404ef29fad44f5618ca9df1b4ddcedae6af00a04e33d98a4'
}
function Get-RuntimeDigest($Path) {
    $sha = [Security.Cryptography.SHA256]::Create()
    try { return [BitConverter]::ToString($sha.ComputeHash([IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Path).Path))).Replace("-", "") }
    finally { $sha.Dispose() }
}
foreach ($name in $expected.Keys) {
    $file = Join-Path $source $name
    if (!(Test-Path -LiteralPath $file -PathType Leaf) -or (Get-RuntimeDigest $file) -ne $expected[$name]) {
        throw "Missing or incompatible $name. Set NADIR_AIRSPY_RUNTIME to the tested x64 runtime folder."
    }
}
$target = if ($Stage) { $Stage } else { $Build }
$drivers = Join-Path $target 'drivers/airspy'
New-Item -ItemType Directory -Force -Path $drivers | Out-Null
foreach ($name in $expected.Keys) {
    $file = Join-Path $source $name
    $out = Join-Path $drivers $name
    if ([IO.Path]::GetFullPath($file) -ne [IO.Path]::GetFullPath($out)) {
        Copy-Item -LiteralPath $file -Destination $out -Force
    }
}
# libiio loads libusb before the optional receiver. Both must use the same DLL.
Copy-Item -LiteralPath (Join-Path $drivers 'libusb-1.0.dll') -Destination $target -Force
