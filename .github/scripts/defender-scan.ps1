# Fails when Windows Defender flags a release file, or when the scan could not run.
param([Parameter(Mandatory)][string]$Path)

$ErrorActionPreference = "Stop"
$defender = "$env:ProgramFiles\Windows Defender\MpCmdRun.exe"

# Runner images turn cloud checks off, and most false alarms come from the cloud.
Set-MpPreference -MAPSReporting Advanced -SubmitSamplesConsent NeverSend -DisableRealtimeMonitoring $false
& $defender -SignatureUpdate
& $defender -ValidateMapsConnection
Get-MpComputerStatus | Format-List AMRunningMode, AMEngineVersion, AntivirusSignatureVersion, RealTimeProtectionEnabled

$target = (Resolve-Path $Path).Path
$output = & $defender -Scan -ScanType 3 -File $target -DisableRemediation
$output
if ($LASTEXITCODE -ne 0 -or -not ($output -match "found no threats")) {
    throw "Windows Defender flagged a file in $Path, or the scan did not run."
}
