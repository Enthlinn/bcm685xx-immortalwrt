param(
  [string]$TargetIp = '192.168.1.77',
  [string]$SourceIp = '192.168.1.100',
  [int]$IfIndex = 20,
  [int]$CompId = 0,
  [int]$Iterations = 600,
  [int]$SleepMs = 120,
  [string]$OutDir = 'C:\temp\m7-arp',
  [string]$Tag = 'p130cap',
  [string]$BoardMac = '20-78-52-C9-7D-3C',
  [string]$HostMac = '00-E0-1A-5C-24-A6',
  [int]$IcmpEvery = 4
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
  Add-Rep ('P130_ADAPTER ifIndex=' + $ad.InterfaceIndex + ' mac=' + $ad.MacAddress + ' status=' + $ad.Status + ' speed=' + $ad.LinkSpeed)
  if ($CompId -le 0) {
    $pl = & pktmon.exe list 2>$null
    $hit = $pl | Where-Object { $_ -match [regex]::Escape($ad.MacAddress) } | Select-Object -First 1
    if (-not $hit) { $hit = $pl | Where-Object { $_ -match 'Realtek PCIe GbE' } | Select-Object -First 1 }
    if ($hit -and ($hit -match '^\s*(\d+)\s+')) { $CompId = [int]$Matches[1] }
    Add-Rep ('P130_COMP comp=' + $CompId + ' hit=' + ($hit -replace '\s+',' '))
  }
  & pktmon.exe stop 2>$null | Out-Null
  Start-Sleep -Milliseconds 150
  & pktmon.exe filter remove 2>$null | Out-Null
  & pktmon.exe filter add p130arp -d ARP 2>&1 | Out-Null
  & pktmon.exe filter add p130icmp -i $TargetIp -t ICMP 2>&1 | Out-Null
  if (Test-Path $etlPath) { Remove-Item -Force $etlPath -ErrorAction SilentlyContinue }
  if ($CompId -gt 0) { $st = & pktmon.exe start --capture --comp $CompId --pkt-size 0 -f $etlPath 2>&1 | Out-String } else { $st = & pktmon.exe start --capture --pkt-size 0 -f $etlPath 2>&1 | Out-String }
  if ($LASTEXITCODE -ne 0) { throw ('pktmon start failed rc=' + $LASTEXITCODE + ' out=' + ($st -replace '\r?\n',' | ')) }
  $pktmonStarted = $true
  Add-Rep ('P130_PKTMON_STARTED comp=' + $CompId + ' etl=' + $etlPath)
  Start-Sleep -Milliseconds 300
  $arpIters = 0; $icmpSent = 0
  $sw = [System.Diagnostics.Stopwatch]::StartNew()
  for ($i = 1; $i -le $Iterations; $i++) {
    Remove-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -Confirm:$false -ErrorAction SilentlyContinue
    & ping.exe -n 1 -w 60 $TargetIp 2>$null | Out-Null
    $arpIters++
    if (($IcmpEvery -gt 0) -and (($i % $IcmpEvery) -eq 0)) {
      try {
        & netsh.exe interface ipv4 add neighbors $IfIndex $TargetIp $BoardMac 2>$null | Out-Null
        & ping.exe -n 1 -w 180 -S $SourceIp $TargetIp 2>$null | Out-Null
        $icmpSent++
        & netsh.exe interface ipv4 delete neighbors $IfIndex $TargetIp 2>$null | Out-Null
      } catch { }
    }
    Start-Sleep -Milliseconds $SleepMs
  }
  Add-Rep ('P130_INJECT_DONE arp_iters=' + $arpIters + ' icmp_sent=' + $icmpSent + ' elapsed_s=' + [math]::Round($sw.Elapsed.TotalSeconds,1))
  Start-Sleep -Milliseconds 500
} catch {
  Add-Rep ('P130_ERROR ' + $_.Exception.Message)
} finally {
  if ($pktmonStarted) { & pktmon.exe stop 2>$null | Out-Null; Start-Sleep -Milliseconds 500; Add-Rep 'P130_PKTMON_STOPPED' }
  if (Test-Path $etlPath) {
    Add-Rep ('P130_ETL_SIZE=' + (Get-Item $etlPath).Length)
    & pktmon.exe etl2txt $etlPath --out $txtPath --hex 2>&1 | Out-Null
    if (Test-Path $txtPath) {
      $pktText = [System.IO.File]::ReadAllText($txtPath, [System.Text.Encoding]::Unicode)
      $utf8 = New-Object System.Text.UTF8Encoding($false)
      [System.IO.File]::WriteAllText($utf8Path, $pktText, $utf8)
      $lines = $pktText -split '\r?\n'
      $hostReq = 0; $boardRep = 0; $hostIcmpReq = 0; $boardIcmpRep = 0; $boardMacAny = 0; $altMacAny = 0; $boardReqAny = 0
      $kept = New-Object System.Collections.ArrayList
      foreach ($ln in $lines) {
        if ($ln -match 'who-has|is-at|ICMP') {
          $t = $ln.Trim()
          if ($t) {
            [void]$kept.Add($t)
            if ($t -match ('Request who-has ' + [regex]::Escape($TargetIp) + ' tell ' + [regex]::Escape($SourceIp))) { $hostReq++ }
            if ($t -match ('Reply ' + [regex]::Escape($TargetIp) + ' is-at ' + [regex]::Escape($BoardMac))) { $boardRep++ }
            if ($t -match ('Request who-has .* tell ' + [regex]::Escape($TargetIp))) { $boardReqAny++ }
            if ($t -match ('ICMP echo request') -and $t -match ([regex]::Escape($SourceIp) + ' > ' + [regex]::Escape($TargetIp))) { $hostIcmpReq++ }
            if ($t -match ('ICMP echo reply') -and $t -match ([regex]::Escape($TargetIp) + ' > ' + [regex]::Escape($SourceIp))) { $boardIcmpRep++ }
            if ($t.ToUpperInvariant().Contains($BoardMac)) { $boardMacAny++ }
            if ($t.ToUpperInvariant().Contains('02-00-00-00-00-01')) { $altMacAny++ }
          }
        }
      }
      Add-Rep ('P130_SUMMARY host_req_to_board=' + $hostReq + ' board_reply_to_host=' + $boardRep + ' host_icmp_req=' + $hostIcmpReq + ' board_icmp_reply=' + $boardIcmpRep + ' board_mac_any=' + $boardMacAny + ' alt_mac_any=' + $altMacAny + ' board_req_any=' + $boardReqAny + ' line_count=' + $kept.Count)
      Add-Rep 'P130_LINES_BEGIN'
      $maxLines = [Math]::Min($kept.Count, 1200)
      for ($j = 0; $j -lt $maxLines; $j++) { Add-Rep ('  ' + $kept[$j]) }
      Add-Rep 'P130_LINES_END'
      Add-Rep ('P130_UTF8=' + $utf8Path)
    } else { Add-Rep 'P130_WARN txt missing' }
  } else { Add-Rep 'P130_WARN etl missing' }
  & pktmon.exe filter remove 2>$null | Out-Null
  try { [System.IO.File]::WriteAllLines($repPath, $report) } catch { }
  Add-Rep ('P130_REPORT=' + $repPath)
}
