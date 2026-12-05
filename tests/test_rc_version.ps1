param(
    [Parameter(Mandatory=$true)]
    [ValidateSet("Win32","x64")]
    [string] $Arch,
    [Parameter(Mandatory=$true)]
    [ValidateRange(0,65535)]
    [int] $ExpectedBuild,
    [ValidateRange(0,99)]
    [int] $ExpectedRC=1,
    [string] $BuildDirectory="build"
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"
if (($ExpectedRC -eq 0) -ne ($ExpectedBuild -eq 0)) {
    throw "Stable requires RC=0 and Build=0; Preview requires positive RC and Build"
}
# CMake is the source of truth: RC uses the next patch.
$projectText = Get-Content -LiteralPath (Join-Path $PSScriptRoot "../CMakeLists.txt") -Raw -Encoding UTF8
$matchesVersion = [regex]::Matches($projectText, '(?m)^project\(ISO_WCX VERSION (\d+)\.(\d+)\.(\d+) LANGUAGES C CXX\)\r?$')
if ($matchesVersion.Count -ne 1) { throw "Cannot uniquely identify CMake project version" }
$matched = $matchesVersion[0]
$major = [int]$matched.Groups[1].Value
$minor = [int]$matched.Groups[2].Value
$patch = [int]$matched.Groups[3].Value
if ($ExpectedRC -gt 0) { $patch++ }
if ($major -gt 65535 -or $minor -gt 65535 -or $patch -gt 65535) {
    throw "Project version exceeds VERSIONINFO field limit"
}
$numeric = "$major.$minor.$patch"
$expected = if ($ExpectedRC -eq 0) { "v$numeric" } else { "v$numeric RC$ExpectedRC (Build $ExpectedBuild)" }
$expectedLabel = if ($ExpectedRC -eq 0) { "$expected Stable" } else { $expected }
$binary = if ($Arch -eq "Win32") { "ISO-WCX.wcx" } else { "ISO-WCX.wcx64" }
$pluginPath = Join-Path $BuildDirectory "Release/$binary"
if (-not (Test-Path -LiteralPath $pluginPath -PathType Leaf)) {
    throw "Compiled WCX was not found: $pluginPath"
}
$info = [System.Diagnostics.FileVersionInfo]::GetVersionInfo(
    (Resolve-Path -LiteralPath $pluginPath).Path)
if ($info.FileVersion -cne $expected -or $info.ProductVersion -cne $expected) {
    throw "Invalid WCX version: $($info.FileVersion); expected: $expected"
}
if ($info.IsPreRelease -ne ($ExpectedRC -gt 0)) { throw "Incorrect prerelease flag" }
if ($info.OriginalFilename -cne $binary -or $info.ProductName -cne "ISO-WCX") {
    throw "Incorrect WCX identity"
}
if ($info.FileMajorPart -ne $major -or $info.FileMinorPart -ne $minor -or
    $info.FileBuildPart -ne $patch -or $info.FilePrivatePart -ne $ExpectedBuild) {
    throw "Incorrect file VS_FIXEDFILEINFO"
}
if ($info.ProductMajorPart -ne $major -or $info.ProductMinorPart -ne $minor -or
    $info.ProductBuildPart -ne $patch -or $info.ProductPrivatePart -ne $ExpectedBuild) {
    throw "Incorrect product VS_FIXEDFILEINFO"
}
$manifestPath = Join-Path $BuildDirectory "pluginst.inf"
$manifest = Get-Content -LiteralPath $manifestPath -Raw -Encoding UTF8
$descriptionPattern = '(?m)^description=[^\r\n]*' + [regex]::Escape($expectedLabel) + '(?=[: \r\n]|$)'
if ($manifest -cnotmatch "(?m)^version=$([regex]::Escape($numeric))\r?$" -or
    $manifest -cnotmatch $descriptionPattern -or
    $manifest -cnotmatch '(?m)^file=ISO-WCX\.wcx\r?$') {
    throw "Total Commander installer metadata does not match $expectedLabel"
}
Write-Host "PASS: $binary - $expected (DLL, VERSIONINFO and pluginst.inf agree)"
