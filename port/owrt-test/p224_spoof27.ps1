param(
  [string]$Action = 'status',
  [int]$IfIndex = 27,
  [string]$Key = '0019',
  [string]$SpoofHex = '021122334455',
  [string]$OriginalHex = '001631F0798D',
  [int]$TimeoutSec = 50
)
$ErrorActionPreference = 'Stop'
$base = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e972-e325-11ce-bfc1-08002be10318}\' + $Key
function NormHex([string]$m) { if (-not $m) { return '' }; return ($m -replace '[:-]', '').ToUpperInvariant() }
function Dash([string]$h) { return ($h -replace '(..)(?=.)', '$1-') }
function Emit([string]$s) { Write-Output $s }
function WaitUp([string]$wantHex) {
  $wantDash = Dash $wantHex
  $last = $null
  for ($i = 0; $i -lt ($TimeoutSec * 2); $i++) {
    Start-Sleep -Milliseconds 500
    $last = Get-NetAdapter -InterfaceIndex $IfIndex -ErrorAction SilentlyContinue
    if ($last -and $last.Status -eq 'Up' -and ((NormHex $last.MacAddress) -eq $wantHex)) { break }
  }
  return $last
}
function IpState() {
  $st = ''
  for ($i = 0; $i -lt 30; $i++) {
    $ip = Get-NetIPAddress -InterfaceIndex $IfIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -eq '192.168.1.101' } | Select-Object -First 1
    if ($ip) { $st = [string]$ip.AddressState; if ($st -eq 'Preferred') { break } }
    Start-Sleep -Milliseconds 500
  }
  return $st
}
try {
  $cur = (Get-ItemProperty -Path $base -ErrorAction Stop).NetworkAddress
  Emit ("SPOOF27_STATUS action=" + $Action + " ifIndex=" + $IfIndex + " regKey=" + $Key + " regNow=" + $cur + " curMac=" + (Get-NetAdapter -InterfaceIndex $IfIndex).MacAddress + " status=" + (Get-NetAdapter -InterfaceIndex $IfIndex).Status)
  if ($Action -eq 'set' -or $Action -eq 'restore') {
    $want = if ($Action -eq 'set') { $SpoofHex } else { $OriginalHex }
    Set-ItemProperty -Path $base -Name 'NetworkAddress' -Value $want -ErrorAction Stop
    $an = (Get-NetAdapter -InterfaceIndex $IfIndex).Name
    Restart-NetAdapter -Name $an -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
    $a = WaitUp $want
    $st = IpState
    Emit ("SPOOF27_DONE action=" + $Action + " want=" + $want + " mac=" + $a.MacAddress + " status=" + $a.Status + " speed=" + $a.LinkSpeed + " ip192.168.1.101=" + $st)
  }
} catch {
  Emit ("SPOOF27_ERROR action=" + $Action + " err=" + $_.Exception.Message)
  exit 1
}
