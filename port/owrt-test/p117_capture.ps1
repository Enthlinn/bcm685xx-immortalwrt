param(
  [string]$TargetIp = '192.168.1.77',
  [string]$SourceIp = '192.168.1.100',
  [int]$IfIndex = 20,
  [int]$CompId = 317,
  [int]$DurationSec = 75,
  [int]$IntervalMs = 85,
  [int]$PingWaitMs = 40,
  [string]$OutDir = 'C:\temp\m7-arp',
  [string]$Tag = 'p117',
  [string]$ExpectBoardMac = '02-00-00-00-00-01',
  [string]$ExpectAltMac = '',
  [string]$HostMac = '00-E0-1A-5C-24-A6'
)
$ErrorActionPreference = 'Continue'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$base = $Tag + '-' + $stamp
$etlPath = Join-Path $OutDir ($base + '.etl')
$txtPath = Join-Path $OutDir ($base + '.txt')
$utf8Path = Join-Path $OutDir ($base + '.utf8.txt')
$repPath = Join-Path $OutDir ($base + '-report.txt')
$report = New-Object System.Collections.ArrayList
function Add-Rep([string]$s) { [void]$report.Add($s); Write-Output $s }
$etl2txtOut = ''
$routeCreated = $false
$pktmonStarted = $false
$filterAdded = $false
$count = 0
$firstTs = ''
$lastTs = ''
$loopStart = $null
$loopEnd = $null
try {
  if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Path $OutDir | Out-Null }
  $ad = Get-NetAdapter -InterfaceIndex $IfIndex -ErrorAction Stop
  Add-Rep ('P117_ADAPTER ifIndex=' + $ad.InterfaceIndex + ' name=' + $ad.Name + ' mac=' + $ad.MacAddress + ' status=' + $ad.Status + ' speed=' + $ad.LinkSpeed + ' desc=' + $ad.InterfaceDescription)
  if ($CompId -le 0) {
    $pl = & pktmon.exe list 2>$null
    $hit = $pl | Where-Object { $_ -match [regex]::Escape($ad.MacAddress) } | Select-Object -First 1
    if (-not $hit) { $hit = $pl | Where-Object { $_ -match 'Realtek PCIe GbE' } | Select-Object -First 1 }
    if ($hit -and ($hit -match '^\s*(\d+)\s+')) { $CompId = [int]$Matches[1] }
    Add-Rep ('P117_COMP_AUTODETECT comp=' + $CompId + ' hit=' + ($hit -replace '\s+',' '))
  }
  $ipObj = Get-NetIPAddress -InterfaceIndex $IfIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -eq $SourceIp }
  Add-Rep ('P117_SOURCE_IP_PRESENT=' + [bool]$ipObj + ' source=' + $SourceIp + ' target=' + $TargetIp)
  # Remove any competing /32 route for target on other interfaces, then ensure via IfIndex.
  $existing32 = Get-NetRoute -DestinationPrefix ($TargetIp + '/32') -ErrorAction SilentlyContinue
  foreach ($rt in $existing32) {
    if ($rt.InterfaceIndex -ne $IfIndex) { Remove-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $rt.InterfaceIndex -NextHop '0.0.0.0' -Confirm:$false -ErrorAction SilentlyContinue | Out-Null; Add-Rep ('P117_ROUTE_REMOVED_OTHER ifIndex=' + $rt.InterfaceIndex) }
  }
  $route = Get-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -ErrorAction SilentlyContinue
  if (-not $route) {
    New-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction Stop | Out-Null
    $routeCreated = $true
    Add-Rep ('P117_ROUTE_CREATED ' + $TargetIp + '/32 ifIndex=' + $IfIndex)
  } else {
    Add-Rep ('P117_ROUTE_EXISTING ' + $TargetIp + '/32 ifIndex=' + $IfIndex)
  }
  $sel = Find-NetRoute -RemoteIPAddress $TargetIp -ErrorAction SilentlyContinue | Select-Object -First 1
  if ($sel) { Add-Rep ('P117_ROUTE_SELECTED ifIndex=' + $sel.InterfaceIndex + ' prefix=' + $sel.DestinationPrefix) }
  # Start pktmon ARP capture on selected adapter component.
  & pktmon.exe stop 2>$null | Out-Null
  Start-Sleep -Milliseconds 150
  & pktmon.exe filter remove 2>$null | Out-Null
  & pktmon.exe filter add p117arp -d ARP 2>&1 | Out-Null
  $filterAdded = $true
  if (Test-Path $etlPath) { Remove-Item -Force $etlPath -ErrorAction SilentlyContinue }
  if ($CompId -gt 0) { $st = & pktmon.exe start --capture --comp $CompId --pkt-size 0 -f $etlPath 2>&1 | Out-String } else { $st = & pktmon.exe start --capture --pkt-size 0 -f $etlPath 2>&1 | Out-String }
  if ($LASTEXITCODE -ne 0) { throw ('pktmon start failed rc=' + $LASTEXITCODE + ' out=' + ($st -replace '\r?\n',' | ')) }
  $pktmonStarted = $true
  Add-Rep ('P117_PKTMON_STARTED comp=' + $CompId + ' etl=' + $etlPath)
  Start-Sleep -Milliseconds 300
  # Continuous ARP injection loop.
  $loopStart = Get-Date
  $firstTs = $loopStart.ToString('HH:mm:ss.fff')
  $deadline = $loopStart.AddSeconds($DurationSec)
  while ((Get-Date) -lt $deadline) {
    Remove-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -Confirm:$false -ErrorAction SilentlyContinue
    & ping.exe -n 1 -w $PingWaitMs $TargetIp 2>$null | Out-Null
    $count++
    if ($count -eq 1) { Add-Rep ('P117_LOOP_FIRST ' + (Get-Date).ToString('HH:mm:ss.fff')) }
    Start-Sleep -Milliseconds $IntervalMs
  }
  $loopEnd = Get-Date
  $lastTs = $loopEnd.ToString('HH:mm:ss.fff')
  $elapsed = [math]::Round(($loopEnd - $loopStart).TotalSeconds, 2)
  Add-Rep ('P117_LOOP_DONE count=' + $count + ' elapsed=' + $elapsed + ' first=' + $firstTs + ' last=' + $lastTs)
  Start-Sleep -Milliseconds 300
} catch {
  Add-Rep ('P117_ERROR ' + $_.Exception.Message)
} finally {
  if ($pktmonStarted) {
    & pktmon.exe stop 2>$null | Out-Null
    Start-Sleep -Milliseconds 400
    Add-Rep ('P117_PKTMON_STOPPED')
  }
  if (Test-Path $etlPath) {
    $size = (Get-Item $etlPath).Length
    Add-Rep ('P117_ETL_SIZE=' + $size)
    $conv = & pktmon.exe etl2txt $etlPath --out $txtPath --hex 2>&1 | Out-String
    $etl2txtOut = ($conv -replace '\r?\n', ' | ')
    Add-Rep ('P117_ETL2TXT_RC=' + $LASTEXITCODE + ' out=' + $etl2txtOut)
    if (Test-Path $txtPath) {
      $pktText = [System.IO.File]::ReadAllText($txtPath, [System.Text.Encoding]::Unicode)
      $utf8 = New-Object System.Text.UTF8Encoding($false)
      [System.IO.File]::WriteAllText($utf8Path, $pktText, $utf8)
      $lines = $pktText -split '\r?\n'
      $hostReq = 0; $boardRep = 0; $boardReq = 0; $hostRep = 0; $boardMacAny = 0; $altMacAny = 0
      $kept = New-Object System.Collections.ArrayList
      foreach ($ln in $lines) {
        if ($ln -match 'who-has|is-at') {
          $t = $ln.Trim()
          if ($t) {
            [void]$kept.Add($t)
            if ($t -match ('Request who-has ' + [regex]::Escape($TargetIp) + ' tell ' + [regex]::Escape($SourceIp))) { $hostReq++ }
            if ($t -match ('Reply ' + [regex]::Escape($TargetIp) + ' is-at ' + [regex]::Escape($ExpectBoardMac))) { $boardRep++ }
            if ($t -match ('Request who-has ' + [regex]::Escape($SourceIp) + ' tell ' + [regex]::Escape($TargetIp))) { $boardReq++ }
            if ($t -match ('Reply ' + [regex]::Escape($SourceIp) + ' is-at ' + [regex]::Escape($HostMac))) { $hostRep++ }
            if ($t.ToUpperInvariant().Contains($ExpectBoardMac)) { $boardMacAny++ }
            if ($ExpectAltMac -and $t.ToUpperInvariant().Contains($ExpectAltMac.ToUpperInvariant())) { $altMacAny++ }
          }
        }
      }
      Add-Rep ('P117_ARP_SUMMARY host_req_to_board=' + $hostReq + ' board_reply_to_host=' + $boardRep + ' board_req_tx_test=' + $boardReq + ' host_reply_to_board=' + $hostRep + ' board_mac_any=' + $boardMacAny + ' alt_mac_any=' + $altMacAny + ' arp_line_count=' + $kept.Count)
      Add-Rep 'P117_ARP_LINES_BEGIN'
      $maxLines = [Math]::Min($kept.Count, 800)
      for ($i = 0; $i -lt $maxLines; $i++) { Add-Rep ('  ' + $kept[$i]) }
      Add-Rep 'P117_ARP_LINES_END'
      Add-Rep ('P117_TXT=' + $txtPath)
      Add-Rep ('P117_UTF8=' + $utf8Path)
    } else { Add-Rep 'P117_WARN etl2txt txt missing' }
  } else { Add-Rep 'P117_WARN etl missing' }
  if ($filterAdded) { & pktmon.exe filter remove 2>$null | Out-Null }
  if ($routeCreated) { Remove-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -Confirm:$false -ErrorAction SilentlyContinue | Out-Null; Add-Rep 'P117_ROUTE_CLEANUP_REMOVED' }
  try { [System.IO.File]::WriteAllLines($repPath, $report) } catch { }
  Add-Rep ('P117_REPORT=' + $repPath)
}
