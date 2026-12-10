param(
    [Parameter(Mandatory = $true)]
    [string]$Version,

    [Parameter(Mandatory = $true)]
    [string]$FirmwareUrl,

    [string]$FirmwarePath = ".pio\build\esp32-s3-devkitc-1\firmware.bin",
    [string]$OutputPath = "ota-manifest.json"
)

$ErrorActionPreference = "Stop"

if (-not $FirmwareUrl.StartsWith("https://", [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "FirmwareUrl must use HTTPS."
}

$firmware = Get-Item -LiteralPath $FirmwarePath
$sha256 = (Get-FileHash -LiteralPath $firmware.FullName -Algorithm SHA256).Hash.ToLowerInvariant()

$manifest = [ordered]@{
    product = "ress-logger-esp32s3"
    version = $Version
    url = $FirmwareUrl
    size = $firmware.Length
    sha256 = $sha256
}

$json = $manifest | ConvertTo-Json
$absoluteOutput = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
$utf8WithoutBom = New-Object System.Text.UTF8Encoding($false)
[System.IO.File]::WriteAllText($absoluteOutput, $json + [Environment]::NewLine, $utf8WithoutBom)

Write-Output "Manifest written to $absoluteOutput"
Write-Output "Firmware size: $($firmware.Length) bytes"
Write-Output "SHA-256: $sha256"
