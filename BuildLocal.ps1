param(
    [string]$UpstreamRemote = "upstream",
    [string]$UpstreamBranch = "main",
    [string]$EwdkRoot = "D:\CODING\SDKs\EWDK",
    [string]$OutputDir = "Output\LocalRelease",
    [switch]$SkipFetch,
    [switch]$KeepBranch
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location -LiteralPath $repoRoot

$origBranch = (git branch --show-current).Trim()
$tempRoot = Join-Path $env:TEMP ("nanazip-zar-local-" + [guid]::NewGuid().ToString("N").Substring(0, 8))
$patchStash = Join-Path $tempRoot "patches"
$releaseStash = Join-Path $tempRoot "zar-release"

try {
    New-Item -ItemType Directory -Force -Path $patchStash, $releaseStash | Out-Null
    Copy-Item -LiteralPath (Join-Path $repoRoot "patches\zar\*.patch") -Destination $patchStash
    Copy-Item -LiteralPath (Join-Path $repoRoot ".github\zar-release\install.cmd") -Destination $releaseStash
    Copy-Item -LiteralPath (Join-Path $repoRoot ".github\zar-release\README.md") -Destination $releaseStash

    if (-not $SkipFetch) {
        git fetch --no-tags $UpstreamRemote $UpstreamBranch
        if ($LASTEXITCODE -ne 0) { throw "git fetch failed" }
    }

    git checkout -B build-local "$UpstreamRemote/$UpstreamBranch"
    if ($LASTEXITCODE -ne 0) { throw "git checkout build-local failed" }

    $patches = Get-ChildItem -LiteralPath $patchStash -Filter '*.patch' | Sort-Object Name
    git am --3way @($patches.FullName)
    if ($LASTEXITCODE -ne 0) { throw "git am failed while applying patches/zar/*.patch" }

    Write-Host "Build source: $(git log -1 --format='%h %s')"

    $ewdkSetup = Join-Path $EwdkRoot "BuildEnv\SetupBuildEnv.cmd"
    $sdkRoot = Join-Path $EwdkRoot "Program Files\Windows Kits\10"
    $sdkVer = (Get-ChildItem -LiteralPath (Join-Path $sdkRoot "Include") -Directory |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' } |
        Sort-Object Name -Descending |
        Select-Object -First 1).Name
    if (-not $sdkVer) { throw "Windows SDK not found under $sdkRoot\Include" }

    $fallbackDir = Join-Path $env:USERPROFILE ".nuget\packages"
    New-Item -ItemType Directory -Force -Path $fallbackDir | Out-Null

    $cmdLine = @(
        "call `"$ewdkSetup`" amd64 >nul",
        "set `"NUGET_FALLBACK_PACKAGES=$fallbackDir`"",
        "MSBuild BuildAllTargets.proj -restore -p:RestoreSources=https://api.nuget.org/v3/index.json -p:WindowsTargetPlatformVersion=$sdkVer -p:WindowsSdkDir=`"$sdkRoot\\`" -p:UniversalCRTSdkDir=`"$sdkRoot\\`" -p:UCRTVersion=$sdkVer -p:WindowsSDK_IncludePath=`"$sdkRoot\Include\$sdkVer\um;$sdkRoot\Include\$sdkVer\shared;$sdkRoot\Include\$sdkVer\winrt;$sdkRoot\Include\$sdkVer\cppwinrt;$sdkRoot\Include\$sdkVer\ucrt`" -p:WindowsSDK_LibraryPath_x64=`"$sdkRoot\Lib\$sdkVer\um\x64;$sdkRoot\Lib\$sdkVer\ucrt\x64`" -m -v:minimal"
    ) -join " && "

    cmd.exe /c $cmdLine
    if ($LASTEXITCODE -ne 0) { throw "MSBuild BuildAllTargets.proj failed with exit code $LASTEXITCODE" }

    $bundle = Get-ChildItem -LiteralPath "Output\Binaries\AppPackages" -Recurse -Filter "*.msixbundle" |
        Where-Object { $_.Name -notlike "*Debug*" } |
        Select-Object -First 1
    if (-not $bundle) { throw "No Release .msixbundle was produced." }

    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [System.IO.Compression.ZipFile]::OpenRead($bundle.FullName)
    $inner = @($zip.Entries | Where-Object { $_.FullName -match '\.(msix|appx)$' } | ForEach-Object { $_.FullName })
    $zip.Dispose()
    if ($inner | Where-Object { $_ -match 'Debug' }) {
        throw "Bundle $($bundle.Name) contains a Debug package."
    }

    $manifest = [xml](Get-Content -LiteralPath "NanaZipPackage\Package.appxmanifest" -Raw)
    $version = $manifest.Package.Identity.Version

    $outPath = Join-Path $repoRoot $OutputDir
    New-Item -ItemType Directory -Force -Path $outPath | Out-Null
    $zipStage = Join-Path $tempRoot "zip-stage"
    New-Item -ItemType Directory -Force -Path $zipStage | Out-Null

    Copy-Item -LiteralPath $bundle.FullName -Destination (Join-Path $zipStage "NanaZipZar.msixbundle")
    Copy-Item -LiteralPath (Join-Path $releaseStash "install.cmd") -Destination $zipStage
    Copy-Item -LiteralPath (Join-Path $releaseStash "README.md") -Destination $zipStage

    $destZip = Join-Path $outPath "NanaZipZar-$version-local.zip"
    Compress-Archive -Path (Join-Path $zipStage "*") -DestinationPath $destZip -Force
    Write-Host "Local package ready (unsigned): $destZip"
}
finally {
    if (-not $KeepBranch -and $origBranch) {
        git checkout $origBranch | Out-Null
    }
    Remove-Item -LiteralPath $tempRoot -Recurse -Force -ErrorAction SilentlyContinue
}
