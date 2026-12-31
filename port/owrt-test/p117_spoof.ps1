param(
  [int]$N = 24,
  [int]$IfIndex = 20,
  [string]$TargetIp = '192.168.1.77',
  [string]$SourceIp = '192.168.1.100',
  [string]$OriginalMac = '00-E0-1A-5C-24-A6',
  [int]$PingWaitMs = 800,
  [int]$SecondaryIpBase = 0,
  [string]$OutDir = 'C:\temp\m7-arp',
  [string]$Tag = 'p117spoof'
)
$ErrorActionPreference = 'Continue'
$key = 'HKLM:\SYSTEM\CurrentControlSet\Control\Class\{4d36e972-e325-11ce-bfc1-08002be10318}\0000'
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$report = New-Object System.Collections.ArrayList
function Add-Rep([string]$s) { [void]$report.Add($s); Write-Output $s }
$allArp = New-Object System.Collections.ArrayList
$seen = @{}
$pktmonFilterAdded = $false
$iterSummary = New-Object System.Collections.ArrayList
try {
  if (-not (Test-Path $OutDir)) { New-Item -ItemType Directory -Path $OutDir | Out-Null }
  & pktmon.exe stop 2>$null | Out-Null
  & pktmon.exe filter remove 2>$null | Out-Null
  & pktmon.exe filter add p117spoof -d ARP 2>&1 | Out-Null
  $pktmonFilterAdded = $true
  Remove-NetRoute -DestinationPrefix ($TargetIp + '/32') -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
  Add-Rep ('SPOOF_START n=' + $N + ' ifIndex=' + $IfIndex + ' origMac=' + $OriginalMac)
  for ($i = 1; $i -le $N; $i++) {
    $macDash = ''; $hex = ''
    do {
      $b1 = Get-Random -Minimum 0 -Maximum 256
      $b2 = Get-Random -Minimum 0 -Maximum 256
      $b3 = Get-Random -Minimum 0 -Maximum 256
      $b4 = Get-Random -Minimum 0 -Maximum 256
      $b5 = Get-Random -Minimum 0 -Maximum 256
      $hex = ('02{0:X2}{1:X2}{2:X2}{3:X2}{4:X2}' -f $b1, $b2, $b3, $b4, $b5)
      $macDash = ($hex -replace '(..)(?=.)', '$1-')
    } while ($macDash -eq $OriginalMac -or $seen.ContainsKey($macDash))
    $seen[$macDash] = 1
    Set-ItemProperty -Path $key -Name 'NetworkAddress' -Value $hex -ErrorAction Stop
    $ad = Get-NetAdapter -InterfaceIndex $IfIndex
    $ad | Restart-NetAdapter -ErrorAction SilentlyContinue
    $up = $false; $a = $null
    for ($j = 0; $j -lt 45; $j++) {
      Start-Sleep -Milliseconds 400
      $a = Get-NetAdapter -InterfaceIndex $IfIndex
      if ($a.Status -eq 'Up' -and $a.MacAddress -eq $macDash) { $up = $true; break }
    }
    if (-not $up) { Add-Rep ('SPOOF_ITER ' + $i + ' mac=' + $macDash + ' ERR adapter_not_up status=' + $a.Status + ' mac=' + $a.MacAddress); continue }
    $srcIp = $SourceIp
    $addedSecIp = $false
    if ($SecondaryIpBase -gt 0) {
      $srcIp = '192.168.1.' + ($SecondaryIpBase + $i - 1)
      New-NetIPAddress -InterfaceIndex $IfIndex -IPAddress $srcIp -PrefixLength 24 -ErrorAction SilentlyContinue | Out-Null
      $addedSecIp = $true
    }
    $ipok = $false; $ipState = ''
    for ($j = 0; $j -lt 20; $j++) {
      $ipObj = Get-NetIPAddress -InterfaceIndex $IfIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -eq $srcIp } | Select-Object -First 1
      if ($ipObj) { $ipState = [string]$ipObj.AddressState; if ($ipObj.AddressState -eq 'Preferred') { $ipok = $true; break } }
      Start-Sleep -Milliseconds 250
    }
    if (-not $ipok) { Add-Rep ('SPOOF_ITER ' + $i + ' mac=' + $macDash + ' ERR ip_not_preferred srcIp=' + $srcIp + ' state=' + $ipState); if ($addedSecIp) { Remove-NetIPAddress -InterfaceIndex $IfIndex -IPAddress $srcIp -Confirm:$false -ErrorAction SilentlyContinue | Out-Null }; continue }
    Start-Sleep -Milliseconds 500
    Get-NetRoute -DestinationPrefix ($TargetIp + '/32') -ErrorAction SilentlyContinue | Remove-NetRoute -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
    $rtok = $false; $rterr = ''
    for ($j = 0; $j -lt 8; $j++) {
      try { New-NetRoute -DestinationPrefix ($TargetIp + '/32') -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction Stop | Out-Null; $rtok = $true; break } catch { $rterr = $_.Exception.Message; Start-Sleep -Milliseconds 200 }
    }
    if (-not $rtok) { Add-Rep ('SPOOF_ITER ' + $i + ' mac=' + $macDash + ' ERR route_add srcIp=' + $srcIp + ' err=' + $rterr); if ($addedSecIp) { Remove-NetIPAddress -InterfaceIndex $IfIndex -IPAddress $srcIp -Confirm:$false -ErrorAction SilentlyContinue | Out-Null }; continue }
    $cid = 0; $hit = ''
    $pl = & pktmon.exe list 2>$null
    $hit = $pl | Where-Object { $_ -match 'Realtek PCIe GbE' } | Select-Object -First 1
    if ($hit -and ($hit -match '^\s*(\d+)\s+')) { $cid = [int]$Matches[1] }
    $etl = Join-Path $OutDir ($Tag + '-' + $stamp + '-i' + $i + '.etl')
    if (Test-Path $etl) { Remove-Item -Force $etl -ErrorAction SilentlyContinue }
    & pktmon.exe stop 2>$null | Out-Null
    Start-Sleep -Milliseconds 120
    if ($cid -gt 0) { & pktmon.exe start --capture --comp $cid --pkt-size 0 -f $etl 2>&1 | Out-Null } else { & pktmon.exe start --capture --pkt-size 0 -f $etl 2>&1 | Out-Null }
    $prc = $LASTEXITCODE
    if ($prc -ne 0) { Add-Rep ('SPOOF_ITER ' + $i + ' mac=' + $macDash + ' ERR pktmon_start rc=' + $prc + ' cid=' + $cid); continue }
    Start-Sleep -Milliseconds 250
    Remove-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -Confirm:$false -ErrorAction SilentlyContinue
    $ts = (Get-Date).ToString('HH:mm:ss.fff')
    & ping.exe -S $srcIp -n 1 -w $PingWaitMs $TargetIp 2>$null | Out-Null
    Start-Sleep -Milliseconds 400
    if ($addedSecIp) { Remove-NetIPAddress -InterfaceIndex $IfIndex -IPAddress $srcIp -Confirm:$false -ErrorAction SilentlyContinue | Out-Null }
    $nb = Get-NetNeighbor -InterfaceIndex $IfIndex -IPAddress $TargetIp -ErrorAction SilentlyContinue | Select-Object -First 1
    $nbMac = ''; $nbState = ''
    if ($nb) { $nbMac = $nb.LinkLayerAddress; $nbState = $nb.State }
    & pktmon.exe stop 2>$null | Out-Null
    Start-Sleep -Milliseconds 350
    $etlSize = 0
    if (Test-Path $etl) { $etlSize = (Get-Item $etl).Length }
    $nreq = 0; $nrep = 0; $nrepBoard = 0
    if (Test-Path $etl) {
      $txt = $etl -replace '\.etl$', '.txt'
      & pktmon.exe etl2txt $etl --out $txt --hex 2>$null | Out-Null
      if (Test-Path $txt) {
        $pktText = [System.IO.File]::ReadAllText($txt, [System.Text.Encoding]::Unicode)
        foreach ($ln in ($pktText -split '\r?\n')) {
          if ($ln -match 'who-has|is-at') {
            $t = $ln.Trim()
            if ($t) {
              [void]$allArp.Add(('ITER=' + $i + ' MAC=' + $macDash + ' ' + $t))
              if ($t -match ('Request who-has ' + [regex]::Escape($TargetIp))) { $nreq++ }
              if ($t -match ('Reply ' + [regex]::Escape($TargetIp) + ' is-at')) { $nrep++ }
              if ($t -match 'is-at 02-00-00-00-00-01') { $nrepBoard++ }
            }
          }
        }
      }
    }
    $line = 'SPOOF_ITER ' + $i + ' mac=' + $macDash + ' srcIp=' + $srcIp + ' rt=' + $rtok + ' up=' + $up + ' ip=' + $ipok + ' ipstate=' + $ipState + ' cid=' + $cid + ' req=' + $nreq + ' rep=' + $nrep + ' rep_boardmac=' + $nrepBoard + ' nb_mac=' + $nbMac + ' nb_state=' + $nbState + ' ts=' + $ts + ' etl=' + $etlSize
    [void]$iterSummary.Add($line); Add-Rep $line
  }
} catch { Add-Rep ('SPOOF_ERROR ' + $_.Exception.Message) } finally {
  Remove-ItemProperty -Path $key -Name 'NetworkAddress' -ErrorAction SilentlyContinue
  $ad = Get-NetAdapter -InterfaceIndex $IfIndex
  $ad | Restart-NetAdapter -ErrorAction SilentlyContinue
  $a = $null
  for ($j = 0; $j -lt 45; $j++) { Start-Sleep -Milliseconds 400; $a = Get-NetAdapter -InterfaceIndex $IfIndex; if ($a.Status -eq 'Up' -and $a.MacAddress -eq $OriginalMac) { break } }
  Add-Rep ('SPOOF_RESTORED mac=' + $a.MacAddress + ' status=' + $a.Status)
  Remove-NetRoute -DestinationPrefix ($TargetIp + '/32') -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
  Remove-NetRoute -DestinationPrefix '192.168.1.254/32' -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
  New-NetRoute -DestinationPrefix '192.168.1.254/32' -InterfaceIndex $IfIndex -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction SilentlyContinue | Out-Null
  if ($pktmonFilterAdded) { & pktmon.exe filter remove 2>$null | Out-Null }
  $reqs = @($allArp | Where-Object { $_ -match 'Request who-has 192.168.1.77' })
  $reps = @($allArp | Where-Object { $_ -match 'Reply 192.168.1.77 is-at' })
  $repBoard = @($allArp | Where-Object { $_ -match 'Reply 192.168.1.77 is-at 02-00-00-00-00-01' })
  $srcSet = @{}
  foreach ($r in $reqs) { if ($r -match '([0-9A-Fa-f]{2}(?:-[0-9A-Fa-f]{2}){5}) > .*Request who-has 192.168.1.77') { $srcSet[$Matches[1].ToUpperInvariant()] = 1 } }
  Add-Rep ('SPOOF_SUMMARY arp_lines=' + $allArp.Count + ' requests_to_board=' + $reqs.Count + ' distinct_source_macs=' + $srcSet.Count + ' board_replies=' + $reps.Count + ' board_replies_srcmac=' + $repBoard.Count)
  $arpFile = Join-Path $OutDir ($Tag + '-' + $stamp + '-arp-lines.txt')
  [System.IO.File]::WriteAllLines($arpFile, $allArp)
  Add-Rep ('SPOOF_ARP_LINES_FILE=' + $arpFile)
  $repFile = Join-Path $OutDir ($Tag + '-' + $stamp + '-report.txt')
  [System.IO.File]::WriteAllLines($repFile, $report)
  Add-Rep ('SPOOF_REPORT=' + $repFile)
}