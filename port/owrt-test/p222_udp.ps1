param(
  [int]$SrcIf = 14,
  [string]$SrcIp = '',
  [int]$SrcPort = 0,
  [int]$DstIf = 20,
  [string]$DstMac = '',
  [string]$DstIp = '192.168.1.225',
  [int]$DstPort = 54321,
  [int]$PayloadBytes = 1472,
  [double]$DurationSec = 0,
  [int]$Packets = 0,
  [int]$IntervalMs = 0,
  [switch]$Broadcast,
  [switch]$Multicast,
  [switch]$NoNeighbor,
  [switch]$NoRoute,
  [switch]$KeepNet,
  [switch]$Pktmon,
  [int]$PktmonWaitMs = 3000,
  [string]$Tag = 'p222',
  [string]$OutDir = 'C:\temp\m8-e3'
)
# p222 host-side multi-purpose UDP sender (exact packet count or duration).
# ASCII-only output so WSL/Python can parse regardless of console code page.
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }
$outDirFull = $OutDir
if (-not (Test-Path $outDirFull)) { New-Item -ItemType Directory -Force -Path $outDirFull | Out-Null }
$outFile = Join-Path $outDirFull ($Tag + '-send.txt')
$script:Lines = New-Object System.Collections.ArrayList
function Emit([string]$s) {
  [void]$script:Lines.Add($s)
  Write-Output $s
  try { Add-Content -Path $outFile -Value $s -Encoding UTF8 } catch { }
}
function NormMac([string]$m) { if (-not $m) { return '' }; return (($m.Trim() -replace '[:-]','-').ToUpperInvariant()) }
function Get-CompForMac([string]$mac) {
  try {
    $pl = & pktmon.exe list 2>$null
    $want = NormMac $mac
    foreach ($ln in $pl) {
      if ($ln -match '^\s*(\d+)\s+([0-9A-Fa-f-]{17})\s') {
        if ((NormMac $Matches[2]) -eq $want) { return [int]$Matches[1] }
      }
    }
  } catch { }
  return 0
}
$routeCreated = $false
$script:Failed = $false
$neighborCreated = $false
$pktmonStarted = $false
$pktFilterAdded = $false
try {
  $adS = Get-NetAdapter -InterfaceIndex $SrcIf -ErrorAction Stop
  $adD = Get-NetAdapter -InterfaceIndex $DstIf -ErrorAction Stop
  if (-not $SrcIp) {
    $a = Get-NetIPAddress -InterfaceIndex $SrcIf -AddressFamily IPv4 -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($a) { $SrcIp = $a.IPAddress } else { throw ('no IPv4 on SrcIf ' + $SrcIf) }
  }
  if (-not $DstMac) { $DstMac = NormMac $adD.MacAddress } else { $DstMac = NormMac $DstMac }
  if ($Broadcast) { $DstIp = '192.168.1.255'; $Multicast = $false; $DstMac = 'FF-FF-FF-FF-FF-FF' }
  if ($Multicast) { if ($DstIp -eq '192.168.1.225') { $DstIp = '239.1.1.1' }; $DstMac = '01-00-5E-01-01-01' }
  $mode = if ($Broadcast) { 'broadcast' } elseif ($Multicast) { 'multicast' } else { 'unicast' }
  Emit ("P222_MODE tag=$Tag mode=$mode srcIf=$SrcIf srcIp=$SrcIp srcMac=$($adS.MacAddress) srcStatus=$($adS.Status) dstIf=$DstIf dstMac=$DstMac dstStatus=$($adD.Status) dstIp=$DstIp srcPort=$SrcPort dstPort=$DstPort payload=$PayloadBytes packets=$Packets duration=$DurationSec intervalMs=$IntervalMs")
  Emit ("HWPERF_NET tag=$Tag srcIf=$SrcIf srcMac=$($adS.MacAddress) srcStatus=$($adS.Status) srcSpeed=$($adS.LinkSpeed) dstIf=$DstIf dstMac=$($adD.MacAddress) dstStatus=$($adD.Status) dstSpeed=$($adD.LinkSpeed)")
  $comps = @{}
  foreach ($idx in 12,14,20,27) {
    try {
      $ad = Get-NetAdapter -InterfaceIndex $idx -ErrorAction Stop
      $c = Get-CompForMac $ad.MacAddress
      $comps[$idx] = $c
      Emit ("P222_COMP ifIndex=$idx mac=$(NormMac $ad.MacAddress) comp=$c")
    } catch { Emit ("P222_COMP ifIndex=$idx mac=NA comp=0") }
  }
  $routePrefix = $DstIp + '/32'
  if (-not $NoRoute -and -not $Broadcast -and -not $Multicast) {
    $existing = Get-NetRoute -AddressFamily IPv4 -DestinationPrefix $routePrefix -ErrorAction SilentlyContinue
    if ($existing) {
      foreach ($r in $existing) { Remove-NetRoute -DestinationPrefix $routePrefix -InterfaceIndex $r.InterfaceIndex -Confirm:$false -ErrorAction SilentlyContinue | Out-Null }
    }
    New-NetRoute -DestinationPrefix $routePrefix -InterfaceIndex $SrcIf -NextHop 0.0.0.0 -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction Stop | Out-Null
    $routeCreated = $true
    Emit ("P222_ROUTE dest=$routePrefix ifIndex=$SrcIf created=1")
  }
  if ($mode -eq 'unicast' -and -not $NoNeighbor) {
    Remove-NetNeighbor -InterfaceIndex $SrcIf -IPAddress $DstIp -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
    New-NetNeighbor -InterfaceIndex $SrcIf -IPAddress $DstIp -LinkLayerAddress $DstMac -State Permanent -ErrorAction Stop | Out-Null
    $neighborCreated = $true
    Emit ("P222_NEIGH ifIndex=$SrcIf ip=$DstIp mac=$DstMac state=Permanent")
  }
  if ($Pktmon) {
    $etl = Join-Path $outDirFull ($Tag + '.etl')
    $txt = Join-Path $outDirFull ($Tag + '.txt')
    $utf8 = Join-Path $outDirFull ($Tag + '.utf8.txt')
    Remove-Item $etl,$txt,$utf8 -Force -ErrorAction SilentlyContinue
    $epSave = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
      & pktmon.exe stop 2>$null | Out-Null
      Start-Sleep -Milliseconds 150
      & pktmon.exe filter remove 2>$null | Out-Null
      $flt = & pktmon.exe filter add p222cap -t UDP -p $DstPort -i $DstIp 2>&1 | Out-String
      if ($LASTEXITCODE -eq 0) { $pktFilterAdded = $true } else { Emit ("P222_PKTMON_FILTER_WARN " + ($flt -replace '\r?\n',' | ')) }
      $st = & pktmon.exe start --capture --pkt-size 128 --file-name $etl 2>&1 | Out-String
      $startRc = $LASTEXITCODE
    } finally { $ErrorActionPreference = $epSave }
    if ($startRc -ne 0) { throw ('pktmon start rc=' + $startRc + ' ' + ($st -replace '\r?\n',' | ')) }
    $pktmonStarted = $true
    Emit ("P222_PKTMON_START tag=$Tag etl=$etl filter=$pktFilterAdded")
    Start-Sleep -Milliseconds 500
  }
  $s0 = Get-NetAdapterStatistics -Name $adS.Name
  $d0 = Get-NetAdapterStatistics -Name $adD.Name
  Add-Type -TypeDefinition @"
using System;
using System.Net;
using System.Net.Sockets;
using System.Diagnostics;
using System.Threading;
public class P222Sender {
  public static string Run(string srcIp, string dstIp, int port, int payload, double seconds, int packets, int intervalMs, bool broadcast, bool multicast) {
    byte[] data = new byte[payload];
    for (int i=0;i<payload;i++) data[i]=(byte)(0x40 + (i & 0x3f));
    var local = new IPEndPoint(IPAddress.Parse(srcIp), 0);
    var remote = new IPEndPoint(IPAddress.Parse(dstIp), port);
    using (var s = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp)) {
      s.Bind(local);
      if (broadcast) s.EnableBroadcast = true;
      if (multicast) s.SetSocketOption(SocketOptionLevel.IP, SocketOptionName.MulticastTimeToLive, 1);
      s.SendBufferSize = 1024 * 1024;
      try { s.Connect(remote); } catch (Exception e) { return "packets=0 error=connect:" + e.Message; }
      var sw = Stopwatch.StartNew();
      long n = 0; long errs = 0; int consec = 0;
      try {
        if (seconds > 0.0) {
          while (sw.Elapsed.TotalSeconds < seconds) {
            try { s.Send(data); n++; consec = 0; }
            catch (SocketException) { errs++; consec++; if (consec > 2000) throw; Thread.Sleep(1); }
          }
        } else {
          int cnt = packets > 0 ? packets : 1;
          for (int i=0;i<cnt;i++) {
            while (true) {
              try { s.Send(data); n++; consec = 0; break; }
              catch (SocketException) { errs++; consec++; if (consec > 2000) throw; Thread.Sleep(1); }
            }
            if (intervalMs > 0 && i < cnt-1) Thread.Sleep(intervalMs);
          }
        }
      } catch (Exception e) {
        sw.Stop();
        return string.Format("packets={0} send_errors={1} payload_bytes={2} elapsed_s={3:F3} error={4}", n, errs, payload, sw.Elapsed.TotalSeconds, e.Message);
      }
      sw.Stop();
      double el = sw.Elapsed.TotalSeconds;
      return string.Format("packets={0} send_errors={1} payload_bytes={2} total_payload_bytes={3} elapsed_s={4:F3} pps={5:F0} mbps={6:F2}",
        n, errs, payload, n*(long)payload, el, el>0?n/el:0, el>0?n*(long)payload*8.0/el/1e6:0);
    }
  }
}
"@
  $r = [P222Sender]::Run($SrcIp, $DstIp, $DstPort, $PayloadBytes, $DurationSec, $Packets, $IntervalMs, [bool]$Broadcast, [bool]$Multicast)
  Emit ("HWPERF_SEND tag=$Tag " + $r)
  if ($Pktmon) {
    Start-Sleep -Milliseconds $PktmonWaitMs
    $epSave2 = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
    try {
      & pktmon.exe stop 2>$null | Out-Null
      $pktmonStarted = $false
      Start-Sleep -Milliseconds 250
      & pktmon.exe format $etl -o $txt 2>$null | Out-Null
      if (-not (Test-Path $txt)) { & pktmon.exe etl2txt $etl --out $txt --hex 2>$null | Out-Null }
    } finally { $ErrorActionPreference = $epSave2 }
    if (Test-Path $txt) {
      try {
        $pt = [System.IO.File]::ReadAllText($txt, [System.Text.Encoding]::Unicode)
        $utf8Obj = New-Object System.Text.UTF8Encoding($false)
        [System.IO.File]::WriteAllText($utf8, $pt, $utf8Obj)
        $pls = $pt -split "`r?`n"
        $hdr = 0; $udpLines = 0
        foreach ($ln in $pls) {
          if ($ln -match 'PktGroupId') { $hdr++ }
          if ($ln -match [regex]::Escape($DstIp) -or $ln -match ('UDP.*length')) { $udpLines++ }
        }
        Emit ("P222_PKTMON_DONE tag=$Tag etl=$etl txt=$txt utf8=$utf8 packet_headers=$hdr udp_or_ip_lines=$udpLines")
      } catch { Emit ("P222_PKTMON_PARSE_WARN " + $_.Exception.Message) }
    } else { Emit ("P222_PKTMON_WARN no formatted txt for $etl") }
  }
  $s1 = Get-NetAdapterStatistics -Name $adS.Name
  $d1 = Get-NetAdapterStatistics -Name $adD.Name
  $sTxP = $s1.SentUnicastPackets - $s0.SentUnicastPackets
  $sTxB = $s1.SentBytes - $s0.SentBytes
  $sRxP = $s1.ReceivedUnicastPackets - $s0.ReceivedUnicastPackets
  $dRxP = $d1.ReceivedUnicastPackets - $d0.ReceivedUnicastPackets
  $dRxB = $d1.ReceivedBytes - $d0.ReceivedBytes
  $dTxP = $d1.SentUnicastPackets - $d0.SentUnicastPackets
  $dAllP = $d1.ReceivedPackets - $d0.ReceivedPackets
  $dAllB = $d1.ReceivedBytes - $d0.ReceivedBytes
  Emit ("HWPERF_STATS tag=$Tag srcTxPkts=$sTxP srcTxB=$sTxB srcRxPkts=$sRxP dstRxPkts=$dRxP dstRxB=$dRxB dstTxPkts=$dTxP dstRxAllPkts=$dAllP dstRxAllB=$dAllB")
} catch {
  Emit ("P222_ERROR " + $_.Exception.Message)
  $script:Failed = $true
} finally {
  $epSave3 = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
  try {
    if ($pktmonStarted) { & pktmon.exe stop 2>$null | Out-Null }
    if ($pktFilterAdded) { & pktmon.exe filter remove p222cap 2>$null | Out-Null }
  } finally { $ErrorActionPreference = $epSave3 }
  if (-not $KeepNet) {
    if ($neighborCreated) { Remove-NetNeighbor -InterfaceIndex $SrcIf -IPAddress $DstIp -Confirm:$false -ErrorAction SilentlyContinue | Out-Null }
    if ($routeCreated) { Remove-NetRoute -DestinationPrefix ($DstIp + '/32') -InterfaceIndex $SrcIf -Confirm:$false -ErrorAction SilentlyContinue | Out-Null }
  }
  Emit ("P222_DONE tag=$Tag")
}
if ($script:Failed) { exit 1 }
