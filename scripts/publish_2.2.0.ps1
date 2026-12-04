param([switch]$DryRun)

$ErrorActionPreference = 'Stop'
$repo = 'AGcovStudio/NadirStation'
$tag = 'v2.2.0'
$sourceRef = 'refs/heads/codex/nadir-2.2.0'
$root = $PSScriptRoot
$remote = "https://github.com/$repo.git"
$bundle = 'nadirstation-2.2.0-source.bundle'
$notes = 'RELEASE_NOTES_2.2.0.md'
$assets = 'NADIR_Station_2.2.0_win10_x64_setup.exe', 'nadirstation_2.2.0_amd64.deb', 'SHA256SUMS.txt'

function Get-Sha256([string]$Path) {
    $file = [IO.File]::OpenRead($Path)
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try {
        return [BitConverter]::ToString($algorithm.ComputeHash($file)).Replace('-', '').ToLowerInvariant()
    } finally {
        $algorithm.Dispose()
        $file.Dispose()
    }
}

$expected = @{}
foreach ($line in Get-Content -LiteralPath (Join-Path $root 'PACKAGE_SHA256.txt')) {
    if ($line -notmatch '^([0-9a-fA-F]{64})  ([A-Za-z0-9._-]+)$') { throw 'Invalid package checksum manifest.' }
    if ($expected.ContainsKey($Matches[2])) { throw 'Duplicate name in checksum manifest.' }
    $expected[$Matches[2]] = $Matches[1]
}
foreach ($name in @($bundle, $notes, 'SOURCE_COMMIT.txt') + $assets) {
    $path = Join-Path $root $name
    if (!$expected.ContainsKey($name) -or !(Test-Path -LiteralPath $path -PathType Leaf) -or
        (Get-Sha256 $path) -ine $expected[$name]) {
        throw "Missing or changed release file: $name"
    }
}
$commit = (Get-Content -LiteralPath (Join-Path $root 'SOURCE_COMMIT.txt') -Raw).Trim()
if ($commit -notmatch '^[0-9a-f]{40}$') { throw 'Invalid approved source commit.' }
$git = (Get-Command git.exe -ErrorAction Stop).Source
$bundlePath = Join-Path $root $bundle
$bundleHead = & $git bundle list-heads $bundlePath $sourceRef
if ($LASTEXITCODE -ne 0 -or $bundleHead -cne "$commit $sourceRef") {
    throw 'The source bundle does not contain the approved 2.2.0 commit.'
}
if ($DryRun) {
    Write-Host "Verified the Windows installer, Linux package, release notes and source commit $commit."
    Write-Host "Publishing will update $repo main and create $tag with the verified assets."
    exit 0
}

$temp = Join-Path $root ('.publish-work-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    $gh = Get-Command gh.exe -ErrorAction SilentlyContinue
    if ($gh) {
        $cli = $gh.Source
    } else {
        $zip = Join-Path $temp 'gh.zip'
        $uri = 'https://github.com/cli/cli/releases/download/v2.106.0/gh_2.106.0_windows_amd64.zip'
        Invoke-WebRequest -UseBasicParsing -Uri $uri -OutFile $zip
        if ((Get-Sha256 $zip) -ine 'd406f442ca0baa3d3e9c695e9cded1aa48e67dad3294b8947e5ab84f980b4844') {
            throw 'GitHub CLI download failed its checksum.'
        }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [IO.Compression.ZipFile]::ExtractToDirectory($zip, $temp)
        $cli = Join-Path $temp 'bin\gh.exe'
        if (!(Test-Path -LiteralPath $cli -PathType Leaf)) { throw 'GitHub CLI archive did not contain gh.exe.' }
    }
    $env:Path = "$(Split-Path $cli);$env:Path"
    & $cli auth status --hostname github.com 2>$null | Out-Null
    if ($LASTEXITCODE -ne 0) {
        & $cli auth login --hostname github.com --git-protocol https --web
        if ($LASTEXITCODE -ne 0) { throw 'GitHub login did not finish.' }
    }
    $login = & $cli api user --hostname github.com --jq .login
    if ($LASTEXITCODE -ne 0 -or $login -ine 'AGcovStudio') { throw 'Sign in to GitHub as AGcovStudio before publishing.' }

    $source = Join-Path $temp 'source'
    & $git init -q $source
    if ($LASTEXITCODE -ne 0) { throw 'Could not initialise the publishing repository.' }
    & $git -C $source fetch -q --no-tags $remote 'refs/heads/main:refs/remotes/origin/main'
    if ($LASTEXITCODE -ne 0) { throw 'Could not fetch the public main branch.' }
    & $git -C $source bundle verify $bundlePath
    if ($LASTEXITCODE -ne 0) { throw 'The source bundle failed verification.' }
    & $git -C $source fetch -q $bundlePath ($sourceRef + ':refs/heads/release')
    if ($LASTEXITCODE -ne 0) { throw 'Could not load the approved source.' }

    $list = & $cli release list --repo $repo --limit 100 --json 'tagName,isDraft'
    if ($LASTEXITCODE -ne 0) { throw 'Could not check existing GitHub releases.' }
    $existing = $list | ConvertFrom-Json | Where-Object tagName -eq $tag
    if ($existing -and !$existing.isDraft) { throw "$tag is already published. Check the existing release on GitHub." }

    & $git -C $source -c credential.helper= -c 'credential.helper=!gh auth git-credential' push $remote ($commit + ':refs/heads/main')
    if ($LASTEXITCODE -ne 0) { throw 'The main branch push failed. The script will not overwrite newer commits.' }

    $releaseAssets = @($assets | ForEach-Object { Join-Path $root $_ })
    if (!$existing) {
        & $cli release create $tag @releaseAssets --repo $repo --target $commit --draft --title 'NADIR Station 2.2.0' --notes-file (Join-Path $root $notes)
        if ($LASTEXITCODE -ne 0) { throw 'Could not create or upload the draft release.' }
    }
    $details = & $cli release view $tag --repo $repo --json 'databaseId,targetCommitish,isDraft,assets'
    if ($LASTEXITCODE -ne 0) { throw 'Could not verify the draft release.' }
    $release = $details | ConvertFrom-Json
    if (!$release.isDraft -or $release.targetCommitish -cne $commit) {
        throw 'The draft does not point at the approved commit.'
    }
    foreach ($name in $assets) {
        if (!($release.assets | Where-Object name -ceq $name)) {
            & $cli release upload $tag (Join-Path $root $name) --repo $repo
            if ($LASTEXITCODE -ne 0) { throw "Could not upload $name." }
        }
    }
    if ($release.databaseId -le 0) { throw 'Could not identify the GitHub draft release.' }
    $details = & $cli api "repos/$repo/releases/$($release.databaseId)"
    if ($LASTEXITCODE -ne 0) { throw 'Could not verify uploaded assets.' }
    $release = $details | ConvertFrom-Json
    foreach ($name in $assets) {
        $asset = $release.assets | Where-Object name -ceq $name
        $hash = Get-Sha256 (Join-Path $root $name)
        if (!$asset -or $asset.digest -ine "sha256:$hash") {
            throw "GitHub did not report the expected SHA-256 for $name. The release remains a draft."
        }
    }
    & $cli release edit $tag --repo $repo --draft=false --latest
    if ($LASTEXITCODE -ne 0) { throw 'Could not publish the verified draft.' }
    Write-Host "Published https://github.com/$repo/releases/tag/$tag"
} finally {
    $working = Get-Item -LiteralPath $temp -ErrorAction SilentlyContinue
    if ($working -and $working.FullName -eq $temp -and
        !($working.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        Remove-Item -LiteralPath $temp -Recurse -Force
    }
}
