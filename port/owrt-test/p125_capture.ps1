param(
  [string]$TargetIp = '192.168.1.77',
  [string]$SourceIp = '192.168.1.100',
  [int]$IfIndex = 20,
  [int]$CompId = 0,
  [int]$ArpCount = 10,
  [int]$PingCount = 6,
  [int]$PingWaitMs = 200,
  [string]$OutDir = 'C:\temp\m7-arp',
  [string]$Tag = 'p125cap',
  [string]$BoardMac = '20-78-52-C9-7D-3C',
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
$pktmonStarted = $false
try {
  if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Path $OutDir | Out-Null }
  $ad = Get-NetAdapter -InterfaceIndex $IfIndex -ErrorAction Stop
  Add-Rep ('P125_ADAPTER ifIndex=' + $ad.InterfaceIndex + ' mac=' + $ad.MacAddress + ' status=' + $ad.Status)
  if ($CompId -le 0) {
    $pl = & pktmon.exe list 2>$null
    $hit = $pl | Where-Object { $_ -match [regex]::Escape($ad.MacAddress) } | Select-Object -First 1
    if (-not $hit) { $hit = $pl | Where-Object { $_ -match 'Realtek PCIe GbE' } | Select-Object -First 1 }
    if ($hit -and ($hit -match '^\s*(\d+)\s+')) { $CompId = [int]$Matches[1] }
    Add-Rep ('P125_COMP comp=' + $CompId + ' hit=' + ($hit -replace '\s+',' '))
  }
  & pktmon.exe stop 2>$null | Out-Null
  Start-Sleep -Milliseconds 150
  & pktmon.exe filter remove 2>$null | Out-Null
  & pktmon.exe filter add p125arp -d ARP 2>&1 | Out-Null
  & pktmon.exe filter add p125icmp -i $TargetIp -t ICMP 2>&1 | Out-Null
  if (Test-Path $etlPath) { Remove-Item -Force $etlPath -ErrorAction SilentlyContinue }
  if ($CompId -gt 0) { $st = & pktmon.exe start --capture --comp $CompId --pkt-size 0 -f $etlPath 2>&1 | Out-String } else { $st = & pktmon.exe start --capture --pkt-size 0 -f $etlPath 2>&1 | Out-String }
  if ($LASTEXITCODE -ne 0) { throw ('pktmon start failed rc=' + $LASTEXITCODE + ' out=' + ($st -replace '\r?\n',' | ')) }
  $pktmonStarted = $true
  Add-Rep ('P125_PKTMON_STARTED comp=' + $CompId + ' etl=' + $etlPath)
  Start-Sleep -Milliseconds 300
  $arpSent = 0
  for ($i = 1; $i -le $ArpCount; $i++) {
    Remove-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -Confirm:$false -ErrorAction SilentlyContinue
    & ping.exe -n 1 -w $PingWaitMs $TargetIp 2>$null | Out-Null
    $arpSent++
    Start-Sleep -Milliseconds 250
  }
  Add-Rep ('P125_ARP_PHASE_DONE sent=' + $arpSent)
  Start-Sleep -Milliseconds 400
  & netsh.exe interface ipv4 delete neighbors $IfIndex $TargetIp 2>$null | Out-Null
  & netsh.exe interface ipv4 add neighbors $IfIndex $TargetIp ($BoardMac) 2>&1 | Out-Null
  Add-Rep ('P125_STATIC_NEIGH_ADD rc=' + $LASTEXITCODE)
  Start-Sleep -Milliseconds 300
  $po = & ping.exe -n $PingCount -w 500 -S $SourceIp $TargetIp 2>&1 | Out-String
  Add-Rep ('P125_PING_OUT=' + ($po -replace '\r?\n',' | '))
  & netsh.exe interface ipv4 delete neighbors $IfIndex $TargetIp 2>$null | Out-Null
  Start-Sleep -Milliseconds 500
} catch {
  Add-Rep ('P125_ERROR ' + $_.Exception.Message)
} finally {
  if ($pktmonStarted) { & pktmon.exe stop 2>$null | Out-Null; Start-Sleep -Milliseconds 400; Add-Rep 'P125_PKTMON_STOPPED' }
  if (Test-Path $etlPath) {
    Add-Rep ('P125_ETL_SIZE=' + (Get-Item $etlPath).Length)
    & pktmon.exe etl2txt $etlPath --out $txtPath --hex 2>&1 | Out-Null
    if (Test-Path $txtPath) {
      $pktText = [System.IO.File]::ReadAllText($txtPath, [System.Text.Encoding]::Unicode)
      $utf8 = New-Object System.Text.UTF8Encoding($false)
      [System.IO.File]::WriteAllText($utf8Path, $pktText, $utf8)
      $lines = $pktText -split '\r?\n'
      $hostReq = 0; $boardRep = 0; $hostIcmpReq = 0; $boardIcmpRep = 0; $boardMacAny = 0; $altMacAny = 0
      $kept = New-Object System.Collections.ArrayList
      foreach ($ln in $lines) {
        if ($ln -match 'who-has|is-at|ICMP') {
          $t = $ln.Trim()
          if ($t) {
            [void]$kept.Add($t)
            if ($t -match ('Request who-has ' + [regex]::Escape($TargetIp) + ' tell ' + [regex]::Escape($SourceIp))) { $hostReq++ }
            if ($t -match ('Reply ' + [regex]::Escape($TargetIp) + ' is-at ' + [regex]::Escape($BoardMac))) { $boardRep++ }
            if ($t -match ('ICMP echo request') -and $t -match ([regex]::Escape($SourceIp) + ' > ' + [regex]::Escape($TargetIp))) { $hostIcmpReq++ }
            if ($t -match ('ICMP echo reply') -and $t -match ([regex]::Escape($TargetIp) + ' > ' + [regex]::Escape($SourceIp))) { $boardIcmpRep++ }
            if ($t.ToUpperInvariant().Contains($BoardMac)) { $boardMacAny++ }
            if ($t.ToUpperInvariant().Contains('02-00-00-00-00-01')) { $altMacAny++ }
          }
        }
      }
      Add-Rep ('P125_SUMMARY host_req_to_board=' + $hostReq + ' board_reply_to_host=' + $boardRep + ' host_icmp_req=' + $hostIcmpReq + ' board_icmp_reply=' + $boardIcmpRep + ' board_mac_any=' + $boardMacAny + ' alt_mac_any=' + $altMacAny + ' line_count=' + $kept.Count)
      Add-Rep 'P125_LINES_BEGIN'
      $maxLines = [Math]::Min($kept.Count, 600)
      for ($i = 0; $i -lt $maxLines; $i++) { Add-Rep ('  ' + $kept[$i]) }
      Add-Rep 'P125_LINES_END'
      Add-Rep ('P125_UTF8=' + $utf8Path)
    } else { Add-Rep 'P125_WARN txt missing' }
  } else { Add-Rep 'P125_WARN etl missing' }
  & pktmon.exe filter remove 2>$null | Out-Null
  try { [System.IO.File]::WriteAllLines($repPath, $report) } catch { }
  Add-Rep ('P125_REPORT=' + $repPath)
}
