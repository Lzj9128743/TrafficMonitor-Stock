$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dst = Join-Path $root 'third_party\webview2'

if ((Test-Path "$dst\include\WebView2.h") -and
    (Test-Path "$dst\x64\WebView2LoaderStatic.lib") -and
    (Test-Path "$dst\x86\WebView2LoaderStatic.lib")) {
    Write-Output 'WebView2 SDK already present.'
    exit 0
}

$tmpZip = Join-Path $env:TEMP 'Microsoft.Web.WebView2.1.0.2903.40.zip'
$tmpDir = Join-Path $env:TEMP 'Microsoft.Web.WebView2.1.0.2903.40'

Write-Output 'Downloading Microsoft.Web.WebView2 SDK...'
Invoke-WebRequest -Uri 'https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.2903.40' -OutFile $tmpZip -UseBasicParsing
if (Test-Path $tmpDir) { Remove-Item $tmpDir -Recurse -Force }
Expand-Archive -Path $tmpZip -DestinationPath $tmpDir -Force

New-Item -ItemType Directory -Force -Path "$dst\include", "$dst\x64", "$dst\x86" | Out-Null
Copy-Item "$tmpDir\build\native\include\WebView2.h" "$dst\include\WebView2.h" -Force
Copy-Item "$tmpDir\build\native\include\WebView2EnvironmentOptions.h" "$dst\include\WebView2EnvironmentOptions.h" -Force
Copy-Item "$tmpDir\build\native\x64\WebView2LoaderStatic.lib" "$dst\x64\WebView2LoaderStatic.lib" -Force
Copy-Item "$tmpDir\build\native\x86\WebView2LoaderStatic.lib" "$dst\x86\WebView2LoaderStatic.lib" -Force

Remove-Item $tmpZip -Force -ErrorAction SilentlyContinue
Remove-Item $tmpDir -Recurse -Force -ErrorAction SilentlyContinue
Write-Output 'WebView2 SDK prepared successfully.'
