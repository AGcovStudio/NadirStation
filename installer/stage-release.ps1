param([Parameter(Mandatory)][string]$Build)

$ErrorActionPreference = 'Stop'
$root = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$stage = [System.IO.Path]::GetFullPath((Join-Path $root 'dist\stage'))
$resolvedBuild = (Resolve-Path -LiteralPath $Build).Path
if (Test-Path -LiteralPath $stage) {
    $existing = Get-Item -LiteralPath $stage
    if ($existing.FullName -ne $stage -or ($existing.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw 'The installer staging directory must be a regular directory.'
    }
    Remove-Item -LiteralPath $stage -Recurse
}
New-Item -ItemType Directory -Path $stage | Out-Null

foreach ($name in 'NADIR_Station.exe', 'NadirStation_RegionalProducts.exe') {
    Copy-Item -LiteralPath (Join-Path $resolvedBuild $name) -Destination $stage
}
$dllNames = 'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6Network.dll', 'Qt6Svg.dll',
    'libstdc++-6.dll', 'libwinpthread-1.dll', 'libgcc_s_seh-1.dll', 'libiio.dll',
    'libiconv-2.dll', 'liblzma-5.dll', 'libserialport-0.dll', 'libusb-1.0.dll',
    'libxml2-2.dll', 'libxml2.dll', 'zlib1.dll', 'd3dcompiler_47.dll', 'dxcompiler.dll',
    'dxil.dll', 'opengl32sw.dll'
foreach ($name in $dllNames) {
    $file = Join-Path $resolvedBuild $name
    if (Test-Path -LiteralPath $file -PathType Leaf) { Copy-Item -LiteralPath $file -Destination $stage }
}
& (Join-Path $PSScriptRoot 'deploy-airspy.ps1') -Build $resolvedBuild -Stage $stage
foreach ($dir in 'platforms','styles','imageformats','iconengines','generic','networkinformation','tls') {
    $source = Join-Path $resolvedBuild $dir
    if (!(Test-Path -LiteralPath $source -PathType Container)) { continue }
    $target = (New-Item -ItemType Directory -Path (Join-Path $stage $dir)).FullName
    Get-ChildItem -LiteralPath $source -File -Filter 'q*.dll' |
        Where-Object { !$_.Name.EndsWith('d.dll') -or $_.Name.EndsWith('backend.dll') } | Copy-Item -Destination $target
}
foreach ($required in 'Qt6Core.dll', 'Qt6Gui.dll', 'Qt6Widgets.dll', 'Qt6Network.dll',
                      'platforms\qwindows.dll', 'imageformats\qjpeg.dll') {
    if (!(Test-Path -LiteralPath (Join-Path $stage $required) -PathType Leaf)) {
        throw "Required deployed file is missing: $required"
    }
}

$assets = 'brand/nadir_station_wordmark_ui@2x.png', 'fy2/svissr/lut.png', 'icon/nadirstation_icon_256.png',
    'maps/landmask.jpg', 'maps/ne_10m_admin_0_countries_chn.geojson', 'maps/world_relief.jpg',
    'models/nowcast_v1.txt', 'orbits/fy2.tle', 'orbits/fy2_calibration2_backup.bin',
    'orbits/fy2_olr_calibration.json', 'orbits/fy2_tle_metadata.json',
    'orbits/nadirstation_scan_calibration.json'
$assets += @(
    'inmarsat/bgan_stream.py'
    'inmarsat/channelize.py'
    'inmarsat/DecBGAN/bgan/__init__.py'
    'inmarsat/DecBGAN/bgan/annex.py'
    'inmarsat/DecBGAN/bgan/bctpdu.py'
    'inmarsat/DecBGAN/bgan/bctrl.py'
    'inmarsat/DecBGAN/bgan/beams.py'
    'inmarsat/DecBGAN/bgan/bulletin.py'
    'inmarsat/DecBGAN/bgan/carrier.py'
    'inmarsat/DecBGAN/bgan/decoder.py'
    'inmarsat/DecBGAN/bgan/findings.py'
    'inmarsat/DecBGAN/bgan/mod.py'
    'inmarsat/DecBGAN/bgan/pcapout.py'
    'inmarsat/DecBGAN/bgan/pipeline.py'
    'inmarsat/DecBGAN/bgan/recv.py'
    'inmarsat/DecBGAN/bgan/rtp.py'
    'inmarsat/DecBGAN/bgan/sip.py'
    'inmarsat/DecBGAN/bgan/spec.py'
    'inmarsat/DecBGAN/bgan/terminals.py'
    'inmarsat/DecBGAN/bgan/turbo.py'
    'inmarsat/DecBGAN/bgan/tx.py'
    'inmarsat/DecBGAN/bgan/update.py'
    'inmarsat/DecBGAN/LICENSE'
    'inmarsat/DecBGAN/NOTICE'
    'inmarsat/DecBGAN/requirements.txt'
    'inmarsat/DecBGAN/SOURCE.txt'
    'inmarsat/DecBGAN/tools/decode_wav.py'
    'inmarsat/DecBGAN/tools/scan_bearers.py'
    'inmarsat/DecBGAN/VERSION'
    'inmarsat/inmarsat_decode.py'
    'inmarsat/setup_annex.py'
)
foreach ($asset in $assets) {
    $source = Join-Path $root ("resources/" + $asset)
    $dest = Join-Path $stage ("resources/" + $asset)
    New-Item -ItemType Directory -Path (Split-Path $dest) -Force | Out-Null
    Copy-Item -LiteralPath $source -Destination $dest
}
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination (Join-Path $stage 'LICENSE.txt')
foreach ($file in 'README.md','THIRD_PARTY_NOTICES.md') {
    Copy-Item -LiteralPath (Join-Path $root $file) -Destination $stage
}
