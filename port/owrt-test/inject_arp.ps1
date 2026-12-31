param(
  [string]$TargetIp = '192.168.1.254',
  [string]$SourceIp = '192.168.1.100',
  [int]$IfIndex = 0,
  [string]$MacAddress = '',
  [int]$CompId = 0,
  [int]$Repeat = 3,
  [int]$TimeoutMs = 500,
  [int]$DelayMs = 300,
  [string]$OutDir = 'C:\temp\m7-arp',
  [string]$ExpectMac = '',
  [switch]$NoPktmon,
  [switch]$SkipPing,
  [switch]$SkipSendArp
)

# Host-side ARP/ICMP trigger + pktmon evidence for BGW320 M7.
# ASCII-only script (Windows PowerShell 5.1 reads BOM-less .ps1 as ANSI).
# It injects ARP requests toward TargetIp through the selected Windows NIC,
# independent of Windows firewall inbound ICMP. Evidence:
#   - pktmon ETL + decoded UTF-16 text (+ UTF-8 copy) filtered to ARP
#   - arp -a <SourceIp>, Get-NetNeighbor, SendARP rc/MAC, ping rc
#   - adapter/route/filter state before/after; temporary /32 route and
#     pktmon filter are cleaned up in finally; prior IP filters restored.

$ErrorActionPreference = 'Stop'
if ($ExpectMac -eq 'none' -or $ExpectMac -eq '-') { $ExpectMac = '' }
try {
  $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
  [Console]::OutputEncoding = $utf8NoBom
  $OutputEncoding = $utf8NoBom
} catch { }
$script:Report = New-Object System.Collections.Generic.List[string]
$script:PktmonStarted = $false
$script:FilterAdded = $false
$script:FiltersBefore = ''
$script:RouteCreated = $false
$script:RoutePrefix = ''
$script:RouteIfIndex = 0
$script:ReportPath = ''

function Add-Report {
  param([string]$Line)
  $script:Report.Add($Line)
  Write-Output $Line
}

function Normalize-Mac {
  param([string]$Mac)
  if (-not $Mac) { return '' }
  return ($Mac.Trim() -replace '[:-]', '-').ToUpperInvariant()
}

function Get-PktmonExe {
  $p = Join-Path $env:SystemRoot 'System32\pktmon.exe'
  if (Test-Path $p) { return $p }
  return 'pktmon.exe'
}

function Invoke-Pktmon {
  param([string[]]$Arguments)
  $out = (& (Get-PktmonExe) @Arguments 2>&1 | Out-String).Trim()
  return @{ Rc = $LASTEXITCODE; Text = $out }
}

function Save-Report {
  if (-not $script:ReportPath) { return }
  try {
    $text = ($script:Report -join "`r`n") + "`r`n"
    [System.IO.File]::WriteAllText($script:ReportPath, $text, (New-Object System.Text.UTF8Encoding($false)))
  } catch {
    Write-Output ("WARN: could not write report: " + $_.Exception.Message)
  }
}

$reportFile = Join-Path $OutDir 'host-report.txt'
$script:ReportPath = $reportFile
try {
  if (-not (Test-Path -Path $OutDir -PathType Container)) {
    New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
  }
} catch {
  Write-Error ("Cannot create OutDir " + $OutDir + ": " + $_.Exception.Message)
  exit 1
}

$targetObj = $null
$sourceObj = $null
if (-not [System.Net.IPAddress]::TryParse($TargetIp, [ref]$targetObj) -or
    $targetObj.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
  Add-Report "ERROR: invalid IPv4 TargetIp=$TargetIp"
  Save-Report
  exit 2
}
if (-not [System.Net.IPAddress]::TryParse($SourceIp, [ref]$sourceObj) -or
    $sourceObj.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
  Add-Report "ERROR: invalid IPv4 SourceIp=$SourceIp"
  Save-Report
  exit 2
}
if ($Repeat -lt 1) { $Repeat = 1 }
if ($TimeoutMs -lt 50) { $TimeoutMs = 50 }

$exitCode = 0
try {
  Add-Report ("HOST_INJECT_START=" + (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'))
  Add-Report ("TARGET_IP=" + $TargetIp + " SOURCE_IP=" + $SourceIp + " REPEAT=" + $Repeat + " TIMEOUT_MS=" + $TimeoutMs + " DELAY_MS=" + $DelayMs)

  # Resolve adapter: explicit IfIndex > MacAddress > SourceIp address owner.
  $nic = $null
  if ($IfIndex -gt 0) {
    $nic = Get-NetAdapter -InterfaceIndex $IfIndex -ErrorAction Stop
  } elseif ($MacAddress) {
    $wantedMac = Normalize-Mac $MacAddress
    $nic = Get-NetAdapter | Where-Object { (Normalize-Mac $_.MacAddress) -eq $wantedMac } | Select-Object -First 1
    if (-not $nic) { throw ("No adapter with MAC " + $MacAddress) }
  } else {
    $addr = Get-NetIPAddress -AddressFamily IPv4 -IPAddress $SourceIp -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $addr) { throw ("No IPv4 address " + $SourceIp + " found on host; pass -IfIndex or -MacAddress") }
    $nic = Get-NetAdapter -InterfaceIndex $addr.InterfaceIndex -ErrorAction Stop
  }
  if (-not $nic) { throw "Could not resolve adapter" }
  $IfIndex = [int]$nic.ifIndex

  $adapterMac = Normalize-Mac $nic.MacAddress
  $adapterIps = @(Get-NetIPAddress -InterfaceIndex $IfIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue | ForEach-Object { $_.IPAddress + "/" + $_.PrefixLength + "(" + $_.AddressState + ")" })
  Add-Report ("ADAPTER ifIndex=" + $IfIndex + " mac=" + $adapterMac + " status=" + $nic.Status + " media=" + $nic.MediaConnectionState + " linkSpeed=" + $nic.LinkSpeed + " desc=" + $nic.InterfaceDescription)
  Add-Report ("ADAPTER_IPV4=" + ($adapterIps -join ','))
  $sourceAssigned = @(Get-NetIPAddress -InterfaceIndex $IfIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -eq $SourceIp }).Count -gt 0
  Add-Report ("SOURCE_IP_ASSIGNED=" + $sourceAssigned)
  if (-not $sourceAssigned) {
    Add-Report ("WARN: SourceIp " + $SourceIp + " is not assigned to ifIndex " + $IfIndex)
  }
  if ($nic.Status -ne 'Up') {
    Add-Report ("WARN: adapter status is " + $nic.Status + "; frames may not leave the host")
  }

  $allArpBefore = (& arp.exe -a 2>&1 | Out-String).Trim()
  Add-Report "ARP_ALL_BEFORE_BEGIN"
  foreach ($line in ($allArpBefore -split '\r?\n')) { if ($line.Trim()) { Add-Report ("  " + $line) } }
  Add-Report "ARP_ALL_BEFORE_END"

  # Selected-interface neighbor state before cleaning.
  $nbBefore = @(Get-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -ErrorAction SilentlyContinue)
  if ($nbBefore.Count -eq 0) {
    Add-Report "NEIGHBOR_SELECTED_BEFORE none"
  } else {
    foreach ($n in $nbBefore) {
      Add-Report ("NEIGHBOR_SELECTED_BEFORE ifIndex=" + $n.InterfaceIndex + " ip=" + $n.IPAddress + " mac=" + $n.LinkLayerAddress + " state=" + $n.State)
    }
  }

  $stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
  $baseName = "m7-arp-" + $stamp + "-" + $PID
  $etlPath = Join-Path $OutDir ($baseName + '.etl')
  $txtPath = Join-Path $OutDir ($baseName + '.txt')
  $utf8Path = Join-Path $OutDir ($baseName + '.utf8.txt')

  # Resolve pktmon component.
  $compToken = 'nics'
  $compResolved = 0
  if (-not $NoPktmon -and $CompId -gt 0) {
    $compToken = [string]$CompId
    $compResolved = $CompId
  } elseif (-not $NoPktmon) {
    $listRes = Invoke-Pktmon @('list')
    $macPkt = $adapterMac
    $hits = @()
    foreach ($line in ($listRes.Text -split '\r?\n')) {
      if ($line -match ('^\s*(\d+)\s+(' + [regex]::Escape($macPkt) + ')\s+(.*)$')) { $hits += $line }
    }
    if ($hits.Count -eq 1) {
      if ($hits[0] -match '^\s*(\d+)\s') {
        $compResolved = [int]$Matches[1]
        $compToken = [string]$compResolved
      }
    } elseif ($hits.Count -gt 1) {
      $preferred = $hits | Where-Object { $_ -match 'vEthernet|Hyper-V' } | Select-Object -First 1
      if (-not $preferred -and ($nic.InterfaceDescription -match 'vEthernet|Hyper-V')) { $preferred = $hits[0] }
      if ($preferred -and ($preferred -match '^\s*(\d+)\s')) {
        $compResolved = [int]$Matches[1]
        $compToken = [string]$compResolved
      }
    }
  }
  Add-Report ("PKTMON_COMP=" + $compToken + " resolvedId=" + $compResolved + " noPktmon=" + $NoPktmon.IsPresent)

  # Track pktmon state and filters.
  $statusBefore = (Invoke-Pktmon @('status')).Text
  Add-Report "PKTMON_STATUS_BEFORE_BEGIN"
  foreach ($line in ($statusBefore -split '\r?\n')) { if ($line.Trim()) { Add-Report ("  " + $line) } }
  Add-Report "PKTMON_STATUS_BEFORE_END"

  if (-not $NoPktmon) {
    $script:FiltersBefore = (Invoke-Pktmon @('filter', 'list')).Text
    Add-Report "PKTMON_FILTERS_BEFORE_BEGIN"
    foreach ($line in ($script:FiltersBefore -split '\r?\n')) { if ($line.Trim()) { Add-Report ("  " + $line) } }
    Add-Report "PKTMON_FILTERS_BEFORE_END"
    $rmRes = Invoke-Pktmon @('filter', 'remove')
    Add-Report ("PKTMON_FILTER_REMOVE_RC=" + $rmRes.Rc)
    $addRes = Invoke-Pktmon @('filter', 'add', 'm7_arp', '-d', 'ARP')
    if ($addRes.Rc -ne 0) { throw ("pktmon filter add failed: " + $addRes.Text) }
    $script:FilterAdded = $true
    Add-Report "PKTMON_FILTER_ADDED=m7_arp ARP"
    $startRes = Invoke-Pktmon @('start', '--capture', '--comp', $compToken, '--pkt-size', '0', '-f', $etlPath)
    if ($startRes.Rc -ne 0) { throw ("pktmon start failed: " + $startRes.Text) }
    $script:PktmonStarted = $true
    Add-Report ("PKTMON_ETL=" + $etlPath)
    Start-Sleep -Milliseconds 400
  }

  # Add temporary /32 route so Windows egress chooses the selected adapter.
  $script:RoutePrefix = $TargetIp + '/32'
  $script:RouteIfIndex = $IfIndex
  $existingRoute = Get-NetRoute -DestinationPrefix $script:RoutePrefix -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -ErrorAction SilentlyContinue
  if ($existingRoute) {
    Add-Report ("ROUTE_ALREADY_PRESENT " + $script:RoutePrefix + " ifIndex=" + $IfIndex)
  } else {
    New-NetRoute -DestinationPrefix $script:RoutePrefix -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction Stop | Out-Null
    $script:RouteCreated = $true
    Add-Report ("ROUTE_CREATED " + $script:RoutePrefix + " ifIndex=" + $IfIndex + " metric=1")
  }
  $selRoute = Find-NetRoute -RemoteIPAddress $TargetIp -ErrorAction Stop | Select-Object -First 1
  Add-Report ("ROUTE_SELECTED ifIndex=" + $selRoute.InterfaceIndex + " nextHop=" + $selRoute.NextHop + " prefix=" + $selRoute.DestinationPrefix)

  # P/Invoke SendARP.
  if (-not $SkipSendArp) {
    if (-not ('M7ArpNative' -as [type])) {
      Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
public static class M7ArpNative {
  [DllImport("iphlpapi.dll", ExactSpelling = true)]
  public static extern int SendARP(uint destIp, uint srcIp, byte[] macAddr, ref uint physAddrLen);
  public static uint IpToUInt(string ip) {
    byte[] b = System.Net.IPAddress.Parse(ip).GetAddressBytes();
    return BitConverter.ToUInt32(b, 0);
  }
}
"@
    }
  }

  for ($i = 1; $i -le $Repeat; $i++) {
    & arp.exe -d $TargetIp $SourceIp 2>&1 | Out-Null
    $arpDelRc = $LASTEXITCODE
    Remove-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -Confirm:$false -ErrorAction SilentlyContinue
    Add-Report ("ITER " + $i + " ARP_FLUSH_RC=" + $arpDelRc)

    if (-not $SkipSendArp) {
      $macBytes = New-Object byte[] 6
      $macLen = [uint32]6
      $destU = [M7ArpNative]::IpToUInt($TargetIp)
      $srcU = [M7ArpNative]::IpToUInt($SourceIp)
      $sendRc = [M7ArpNative]::SendARP($destU, $srcU, $macBytes, [ref]$macLen)
      $macStr = '-'
      if ($sendRc -eq 0 -and $macLen -gt 0) {
        $n = [Math]::Min([int]$macLen, 6)
        $macStr = (($macBytes[0..($n - 1)]) | ForEach-Object { $_.ToString('X2') }) -join '-'
      }
      Add-Report ("ITER " + $i + " SENDARP_RC=" + $sendRc + " LEN=" + $macLen + " MAC=" + $macStr)
    }

    if (-not $SkipPing) {
      $pingText = (& ping.exe -n 1 -w $TimeoutMs $TargetIp 2>&1 | Out-String).Trim()
      $pingRc = $LASTEXITCODE
      Add-Report ("ITER " + $i + " PING_RC=" + $pingRc + " PING_OUT=" + ($pingText -replace '\r?\n', ' | '))
    }

    Start-Sleep -Milliseconds $DelayMs
  }

  # Post-trigger neighbor/ARP evidence on the selected interface.
  $selectedArpAfter = (& arp.exe -a $SourceIp 2>&1 | Out-String).Trim()
  Add-Report "ARP_SELECTED_AFTER_BEGIN"
  foreach ($line in ($selectedArpAfter -split '\r?\n')) { if ($line.Trim()) { Add-Report ("  " + $line) } }
  Add-Report "ARP_SELECTED_AFTER_END"
  $allArpAfter = (& arp.exe -a 2>&1 | Out-String).Trim()
  Add-Report "ARP_ALL_AFTER_BEGIN"
  foreach ($line in ($allArpAfter -split '\r?\n')) { if ($line.Trim()) { Add-Report ("  " + $line) } }
  Add-Report "ARP_ALL_AFTER_END"

  $nbAfter = @(Get-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -ErrorAction SilentlyContinue)
  $neighborMac = ''
  if ($nbAfter.Count -eq 0) {
    Add-Report "NEIGHBOR_SELECTED_AFTER none"
  } else {
    foreach ($n in $nbAfter) {
      Add-Report ("NEIGHBOR_SELECTED_AFTER ifIndex=" + $n.InterfaceIndex + " ip=" + $n.IPAddress + " mac=" + $n.LinkLayerAddress + " state=" + $n.State)
      if ($n.LinkLayerAddress) { $neighborMac = Normalize-Mac $n.LinkLayerAddress }
    }
  }

  # Stop capture and decode.
  $pktText = ''
  if (-not $NoPktmon) {
    Start-Sleep -Milliseconds 400
    $stopRes = Invoke-Pktmon @('stop')
    $script:PktmonStarted = $false
    Add-Report ("PKTMON_STOP_RC=" + $stopRes.Rc)
    if (Test-Path $etlPath) {
      Add-Report ("PKTMON_ETL_SIZE=" + (Get-Item $etlPath).Length)
      $convRes = Invoke-Pktmon @('etl2txt', $etlPath, '--out', $txtPath, '--hex')
      Add-Report ("PKTMON_ETL2TXT_RC=" + $convRes.Rc + " OUT=" + ($convRes.Text -replace '\r?\n', ' | '))
      if (Test-Path $txtPath) {
        try {
          $pktText = [System.IO.File]::ReadAllText($txtPath, [System.Text.Encoding]::Unicode)
          $utf8 = New-Object System.Text.UTF8Encoding($false)
          [System.IO.File]::WriteAllText($utf8Path, $pktText, $utf8)
          Add-Report ("PKTMON_TXT=" + $txtPath)
          Add-Report ("PKTMON_UTF8=" + $utf8Path)
        } catch {
          Add-Report ("WARN: failed converting pktmon text: " + $_.Exception.Message)
        }
      }
    } else {
      Add-Report "WARN: pktmon ETL file not found"
    }
  }

  # Summarize decoded ARP lines.
  $reqCount = 0
  $repCount = 0
  $expectedPktHit = $false
  $expectNorm = Normalize-Mac $ExpectMac
  if ($pktText) {
    $lines = $pktText -split '\r?\n'
    Add-Report "PKTMON_ARP_LINES_BEGIN"
    foreach ($line in $lines) {
      if ($line -match 'ARP|who-has|is-at') {
        $trim = $line.Trim()
        if ($trim) {
          Add-Report ("  " + $trim)
          if ($trim -match ('Request who-has ' + [regex]::Escape($TargetIp))) { $reqCount++ }
          if ($trim -match ('Reply ' + [regex]::Escape($TargetIp) + ' is-at')) { $repCount++ }
          if ($expectNorm -and ($trim.ToUpperInvariant().Contains($expectNorm))) { $expectedPktHit = $true }
        }
      }
    }
    Add-Report "PKTMON_ARP_LINES_END"
  }
  Add-Report ("PKTMON_ARP_REQUESTS=" + $reqCount + " PKTMON_ARP_REPLIES=" + $repCount)
  if ($expectNorm) {
    $neighborHit = ($neighborMac -eq $expectNorm)
    if ($selectedArpAfter.ToUpperInvariant().Contains($expectNorm)) { $neighborHit = $true }
    Add-Report ("EXPECT_MAC=" + $expectNorm + " NEIGHBOR_HIT=" + $neighborHit + " PKTMON_HIT=" + $expectedPktHit)
  }
} catch {
  $exitCode = 1
  Add-Report ("ERROR: " + $_.Exception.Message)
} finally {
  # Stop pktmon only if started by this script.
  if ($script:PktmonStarted) {
    try {
      $stopRes = Invoke-Pktmon @('stop')
      Add-Report ("PKTMON_CLEANUP_STOP_RC=" + $stopRes.Rc)
    } catch { Add-Report ("WARN: pktmon stop cleanup failed: " + $_.Exception.Message) }
    $script:PktmonStarted = $false
  }
  # Remove our ARP filter and restore simple IP filters seen before.
  if ($script:FilterAdded) {
    try {
      $rmRes = Invoke-Pktmon @('filter', 'remove')
      Add-Report ("PKTMON_FILTER_CLEANUP_RC=" + $rmRes.Rc)
      $ips = @([regex]::Matches($script:FiltersBefore, '\b(?:\d{1,3}\.){3}\d{1,3}(?:/\d{1,2})?\b') | ForEach-Object { $_.Value } | Select-Object -Unique)
      foreach ($ip in $ips) {
        $name = 'legacy-' + ($ip -replace '[^0-9A-Za-z]', '-')
        $addRes = Invoke-Pktmon @('filter', 'add', $name, '-i', $ip)
        Add-Report ("PKTMON_FILTER_RESTORE name=" + $name + " ip=" + $ip + " rc=" + $addRes.Rc)
      }
      if ($ips.Count -eq 0) { Add-Report "PKTMON_FILTER_RESTORE none" }
    } catch { Add-Report ("WARN: pktmon filter cleanup failed: " + $_.Exception.Message) }
    $script:FilterAdded = $false
  }
  # Remove temporary /32 route only if created by this script.
  if ($script:RouteCreated) {
    try {
      Remove-NetRoute -DestinationPrefix $script:RoutePrefix -InterfaceIndex $script:RouteIfIndex -NextHop '0.0.0.0' -Confirm:$false -ErrorAction SilentlyContinue
      Add-Report ("ROUTE_CLEANUP_REMOVED " + $script:RoutePrefix + " ifIndex=" + $script:RouteIfIndex)
    } catch { Add-Report ("WARN: route cleanup failed: " + $_.Exception.Message) }
    $script:RouteCreated = $false
  }
  Add-Report ("HOST_INJECT_RC=" + $exitCode)
  Add-Report ("REPORT_PATH=" + $script:ReportPath)
  Save-Report
}

exit $exitCode
