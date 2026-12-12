[CmdletBinding()]
param([string]$VendorRoot)
if (-not $VendorRoot) { $VendorRoot = Join-Path $PSScriptRoot '..\third_party\imgui' }
$ErrorActionPreference = 'Stop'
# Use Git text blobs to allow Windows checkouts with either LF or CRLF.
foreach ($line in Get-Content "$PSScriptRoot\..\dependencies\imgui-blobs.txt") {
    $expected, $relative = $line -split ' ', 2
    $path = Join-Path $VendorRoot $relative
    $actual = & git -c core.autocrlf=true hash-object --path=$relative -- $path
    if ($LASTEXITCODE -ne 0 -or $actual -ne $expected) { throw "ImGui source mismatch: $relative" }
}
Write-Output 'Pinned ImGui core, embedded stb headers, license and adapted DX12 backend verified.'
