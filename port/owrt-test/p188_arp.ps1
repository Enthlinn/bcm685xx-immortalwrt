param(
  [string]$TargetIp = '192.168.1.77',
  [string]$SourceIp = '192.168.1.100',
  [int]$IfIndex = 20,
  [int]$CompId = 0,
  [string]$OutDir = 'C:\temp\m7-arp',
  [string]$Tag = 'p134cap',
  [string]$BoardMac = '20-78-52-C9-7D-3C',
  [string]$HostMac = '00-E0-1A-5C-24-A6',
  [int]$ArpCount = 24,
  [int]$BurstMs = 90,
  [int]$IcmpCount = 3,
  [int]$HoldMs = 12000,
  [int]$V6Mcast = 0,
  [int]$GoWaitMs = 15000,
  [string]$ReadyFile = '',
  [string]$GoFile = ''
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
$pktmonStarted = $false
$routeCreated = $false
$pingExe = Join-Path $env:SystemRoot 'System32\ping.exe'
$netshExe = Join-Path $env:SystemRoot 'System32\netsh.exe'
try {
  if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Path $OutDir | Out-Null }
  $ad = Get-NetAdapter -InterfaceIndex $IfIndex -ErrorAction Stop
  Add-Rep ('P134_ADAPTER ifIndex=' + $ad.InterfaceIndex + ' mac=' + $ad.MacAddress + ' status=' + $ad.Status + ' speed=' + $ad.LinkSpeed)
  Add-Rep ('P134_START ' + (Get-Date -Format 'HH:mm:ss.fff'))
  if ($CompId -le 0) {
    $pl = & pktmon.exe list 2>$null
    $hit = $pl | Where-Object { $_ -match [regex]::Escape($ad.MacAddress) } | Select-Object -First 1
    if (-not $hit) { $hit = $pl | Where-Object { $_ -match 'Realtek PCIe GbE' } | Select-Object -First 1 }
    if ($hit -and ($hit -match '^\s*(\d+)\s+')) { $CompId = [int]$Matches[1] }
    Add-Rep ('P134_COMP comp=' + $CompId + ' hit=' + ($hit -replace '\s+',' '))
  }
  $rt = Get-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -ErrorAction SilentlyContinue
  if (-not $rt) {
    New-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction Stop | Out-Null
    $routeCreated = $true
  }
  Add-Rep ('P134_ROUTE target=' + $TargetIp + ' ifIndex=' + $IfIndex + ' created=' + $routeCreated)
  & pktmon.exe stop 2>$null | Out-Null
  Start-Sleep -Milliseconds 120
  & pktmon.exe filter remove 2>$null | Out-Null
  & pktmon.exe filter add p134arp -d ARP 2>&1 | Out-Null
  & pktmon.exe filter add p134icmp -i $TargetIp -t ICMP 2>&1 | Out-Null
  if (Test-Path $etlPath) { Remove-Item -Force $etlPath -ErrorAction SilentlyContinue }
  if ($CompId -gt 0) { $st = & pktmon.exe start --capture --comp $CompId --pkt-size 0 -f $etlPath 2>&1 | Out-String } else { $st = & pktmon.exe start --capture --pkt-size 0 -f $etlPath 2>&1 | Out-String }
  if ($LASTEXITCODE -ne 0) { throw ('pktmon start failed rc=' + $LASTEXITCODE + ' out=' + ($st -replace '\r?\n',' | ')) }
  $pktmonStarted = $true
  Add-Rep ('P134_PKTMON_STARTED comp=' + $CompId + ' etl=' + $etlPath)
  Start-Sleep -Milliseconds 250
  if ($ReadyFile) { try { Set-Content -Path $ReadyFile -Value 'ready' -Encoding ASCII } catch { Add-Rep ('P134_WARN readyfile ' + $_.Exception.Message) } }
  if ($GoFile) {
    Add-Rep ('P134_WAIT_GO file=' + $GoFile)
    $goT0 = Get-Date
    while ((-not (Test-Path $GoFile)) -and ((Get-Date) - $goT0).TotalMilliseconds -lt $GoWaitMs) { Start-Sleep -Milliseconds 30 }
    Add-Rep ('P134_GO_SEEN elapsed_ms=' + [math]::Round(((Get-Date) - $goT0).TotalMilliseconds))
  }
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  for ($i = 1; $i -le $ArpCount; $i++) {
    Remove-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -Confirm:$false -ErrorAction SilentlyContinue
    Start-Process -FilePath $pingExe -ArgumentList @('-n','1','-w','200',$TargetIp) -WindowStyle Hidden -PassThru -ErrorAction SilentlyContinue | Out-Null
    if (($i -eq 1) -or ($i -eq $ArpCount)) { Add-Rep ('P134_ARP_LAUNCH iter=' + $i + ' elapsed_ms=' + [math]::Round($sw.Elapsed.TotalMilliseconds)) }
    Start-Sleep -Milliseconds $BurstMs
  }
  Start-Sleep -Milliseconds 350
  $icmpSent = 0
  if ($IcmpCount -gt 0) {
    & $netshExe interface ipv4 add neighbors $IfIndex $TargetIp $BoardMac 2>$null | Out-Null
    for ($k = 1; $k -le $IcmpCount; $k++) {
      & $pingExe -n 1 -w 200 -S $SourceIp $TargetIp 2>$null | Out-Null
      $icmpSent++
    }
    & $netshExe interface ipv4 add neighbors $IfIndex $TargetIp $BoardMac 2>$null | Out-Null
    & $netshExe interface ipv4 delete neighbors $IfIndex $TargetIp 2>$null | Out-Null
  }
  $v6 = 0
  if ($V6Mcast -gt 0) {
    $p6 = & $pingExe -6 -n 1 -w 300 ('ff02::1%' + $IfIndex) 2>&1 | Out-String
    $v6 = 1
    Add-Rep ('P134_V6_MCAST rc=' + $LASTEXITCODE + ' out=' + ($p6 -replace '\r?\n',' | '))
  }
  Add-Rep ('P134_BURST_DONE arp_count=' + $ArpCount + ' icmp_sent=' + $icmpSent + ' v6=' + $v6 + ' elapsed_ms=' + [math]::Round($sw.Elapsed.TotalMilliseconds))
  $remain = $HoldMs - [int]$sw.Elapsed.TotalMilliseconds
  if ($remain -gt 0) { Start-Sleep -Milliseconds $remain }
  Add-Rep ('P134_HOLD_DONE elapsed_ms=' + [math]::Round($sw.Elapsed.TotalMilliseconds))
} catch {
  Add-Rep ('P134_ERROR ' + $_.Exception.Message)
} finally {
  if ($pktmonStarted) { & pktmon.exe stop 2>$null | Out-Null; Start-Sleep -Milliseconds 400; Add-Rep 'P134_PKTMON_STOPPED' }
  if (Test-Path $etlPath) {
    Add-Rep ('P134_ETL_SIZE=' + (Get-Item $etlPath).Length)
    & pktmon.exe etl2txt $etlPath --out $txtPath --hex 2>&1 | Out-Null
    if (Test-Path $txtPath) {
      $pktText = [System.IO.File]::ReadAllText($txtPath, [System.Text.Encoding]::Unicode)
      $utf8 = New-Object System.Text.UTF8Encoding($false)
      [System.IO.File]::WriteAllText($utf8Path, $pktText, $utf8)
      $lines = $pktText -split '\r?\n'
      $hostReq = 0; $boardRep = 0; $hostReply = 0; $hostIcmpReq = 0; $boardIcmpRep = 0; $boardMacAny = 0; $altMacAny = 0; $boardReqAny = 0
      $kept = New-Object System.Collections.ArrayList
      foreach ($ln in $lines) {
        if ($ln -match 'who-has|is-at|ICMP') {
          $t = $ln.Trim()
          if ($t) {
            [void]$kept.Add($t)
            if ($t -match ('Request who-has ' + [regex]::Escape($TargetIp) + ' tell ' + [regex]::Escape($SourceIp))) { $hostReq++ }
            if ($t -match ('Reply ' + [regex]::Escape($TargetIp) + ' is-at ' + [regex]::Escape($BoardMac))) { $boardRep++ }
            if ($t -match ('Reply ' + [regex]::Escape($SourceIp) + ' is-at ' + [regex]::Escape($HostMac))) { $hostReply++ }
            if ($t -match ('Request who-has .* tell ' + [regex]::Escape($TargetIp))) { $boardReqAny++ }
            if ($t -match ('ICMP echo request') -and $t -match ([regex]::Escape($SourceIp) + ' > ' + [regex]::Escape($TargetIp))) { $hostIcmpReq++ }
            if ($t -match ('ICMP echo reply') -and $t -match ([regex]::Escape($TargetIp) + ' > ' + [regex]::Escape($SourceIp))) { $boardIcmpRep++ }
            if ($t.ToUpperInvariant().Contains($BoardMac)) { $boardMacAny++ }
            if ($t.ToUpperInvariant().Contains('02-00-00-00-00-01')) { $altMacAny++ }
          }
        }
      }
      Add-Rep ('P134_SUMMARY host_req_to_board=' + $hostReq + ' board_reply_to_host=' + $boardRep + ' host_reply_to_board=' + $hostReply + ' host_icmp_req=' + $hostIcmpReq + ' board_icmp_reply=' + $boardIcmpRep + ' board_mac_any=' + $boardMacAny + ' alt_mac_any=' + $altMacAny + ' board_req_any=' + $boardReqAny + ' line_count=' + $kept.Count)
      Add-Rep 'P134_LINES_BEGIN'
      $maxLines = [Math]::Min($kept.Count, 1500)
      for ($j = 0; $j -lt $maxLines; $j++) { Add-Rep ('  ' + $kept[$j]) }
      Add-Rep 'P134_LINES_END'
      Add-Rep ('P134_UTF8=' + $utf8Path)
      Add-Rep ('P134_ETL=' + $etlPath)
    } else { Add-Rep 'P134_WARN txt missing' }
  } else { Add-Rep 'P134_WARN etl missing' }
  & pktmon.exe filter remove 2>$null | Out-Null
  if ($routeCreated) { Remove-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -Confirm:$false -ErrorAction SilentlyContinue | Out-Null; Add-Rep 'P134_ROUTE_REMOVED' }
  try { [System.IO.File]::WriteAllLines($repPath, $report) } catch { }
  Add-Rep ('P134_REPORT=' + $repPath)
}