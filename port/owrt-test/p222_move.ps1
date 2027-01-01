param(
  [ValidateSet('status','move','restore')][string]$Action = 'status',
  [int]$A = 20,
  [int]$B = 27,
  [string]$TempMac = '00-E0-1A-5C-24-A7',
  [string]$BackupDir = 'C:\temp\m8-e3',
  [string]$BackupFile = '',
  [int]$WaitSec = 25,
  [switch]$Force
)
# p222/p224 station-move helper (v2): one backup file per interface pair, validated before restore.
# Move gives if A TempMac and if B A's original MAC. Restore uses the pair's own backup only.
$ErrorActionPreference = 'Stop'
try { [Console]::OutputEncoding = New-Object System.Text.UTF8Encoding($false) } catch { }
if (-not $BackupFile) {
  $BackupFile = Join-Path $BackupDir ("p222-move-backup-{0}-{1}.txt" -f $A, $B)
}
function Norm([string]$m) { return (($m -replace '[:-]','-').ToUpperInvariant()) }
function MacOk([string]$m) { return ($m -match '^([0-9A-F]{2}-){5}[0-9A-F]{2}$') }
function Show-Adapters([string]$tag) {
  foreach ($i in $A,$B) {
    try {
      $ad = Get-NetAdapter -InterfaceIndex $i -ErrorAction Stop
      $ips = (Get-NetIPAddress -InterfaceIndex $i -AddressFamily IPv4 -ErrorAction SilentlyContinue | ForEach-Object { $_.IPAddress + '/' + $_.PrefixLength }) -join ','
      Write-Output ("P222_MOVE_ADAPTER tag=$tag ifIndex=$i mac=$($ad.MacAddress) status=$($ad.Status) speed=$($ad.LinkSpeed) ips=$ips")
    } catch { Write-Output ("P222_MOVE_ADAPTER tag=$tag ifIndex=$i error=" + $_.Exception.Message) }
  }
}
function Get-AdMac([int]$i) {
  return (Norm (Get-NetAdapter -InterfaceIndex $i -ErrorAction Stop).MacAddress)
}
function Wait-Up([int]$i, [int]$sec) {
  $t0 = Get-Date
  while (((Get-Date) - $t0).TotalSeconds -lt $sec) {
    $ad = Get-NetAdapter -InterfaceIndex $i -ErrorAction Stop
    if ($ad.Status -eq 'Up') { return $true }
    Start-Sleep -Milliseconds 500
  }
  return $false
}
function Set-MacAndRestart([int]$i, [string]$mac, [int]$sec) {
  Write-Output ("P222_MOVE_SET ifIndex=$i mac=$mac")
  $ad = Get-NetAdapter -InterfaceIndex $i -ErrorAction Stop
  Set-NetAdapter -Name $ad.Name -MacAddress $mac -Confirm:$false -ErrorAction Stop
  Restart-NetAdapter -Name $ad.Name -Confirm:$false -ErrorAction Stop
  Start-Sleep -Milliseconds 800
  $ok = Wait-Up $i $sec
  Write-Output ("P222_MOVE_WAIT ifIndex=$i up=$ok")
  if (-not $ok) { throw ("interface $i did not come Up within $sec s") }
}
function Read-Backup([string]$path) {
  $d = @{}
  if (-not (Test-Path -LiteralPath $path)) { throw ("backup file missing: " + $path) }
  foreach ($ln in (Get-Content -LiteralPath $path -ErrorAction Stop)) {
    if ($ln -match '^([A-Za-z0-9_]+)=(.*)$') { $d[$Matches[1]] = $Matches[2].Trim() }
  }
  foreach ($k in @('A','B','AIdx','BIdx')) {
    if (-not $d.ContainsKey($k) -or -not $d[$k]) { throw ("backup file invalid, missing " + $k + ": " + $path) }
  }
  $d['A'] = Norm $d['A']; $d['B'] = Norm $d['B']
  $d['AIdx'] = [int]$d['AIdx']; $d['BIdx'] = [int]$d['BIdx']
  if (-not (MacOk $d['A']) -or -not (MacOk $d['B'])) { throw ("backup file invalid MAC: " + $path) }
  if ($d['AIdx'] -ne $A -or $d['BIdx'] -ne $B) {
    throw ("backup pair mismatch: file has AIdx=$($d['AIdx']) BIdx=$($d['BIdx']), requested A=$A B=$B; use the matching -A/-B or remove the stale file")
  }
  return $d
}
function Restore-Pair([hashtable]$bk, [bool]$verifyOnly = $false) {
  $origA = $bk['A']; $origB = $bk['B']
  if ($origA -eq $origB) { throw 'backup A and B MACs are identical' }
  $curA = Get-AdMac $A
  $curB = Get-AdMac $B
  if (-not $verifyOnly) {
    # With A restored first, B may hold origA (valid); anything else unexpected needs explicit -Force.
    $knownA = @($origA, (Norm $TempMac))
    $knownB = @($origB, $origA)
    if (-not $Force -and (($knownA -notcontains $curA) -or ($knownB -notcontains $curB))) {
      throw ("unexpected pre-restore MAC state: A=$curA B=$curB (expected A=$($knownA -join '/'), B=$($knownB -join '/')); use -Force only after verifying manually")
    }
    if ($curB -eq $origA) {
      # Conflict: B holds A's original MAC, so release it first.
      Set-MacAndRestart $B $origB $WaitSec
      Set-MacAndRestart $A $origA $WaitSec
    } else {
      if ($curA -ne $origA) { Set-MacAndRestart $A $origA $WaitSec }
      if ((Get-AdMac $B) -ne $origB) { Set-MacAndRestart $B $origB $WaitSec }
    }
  }
  $afterA = Get-AdMac $A; $afterB = Get-AdMac $B
  if ($afterA -ne $origA -or $afterB -ne $origB) {
    throw ("restore verification failed: A=$afterA (want $origA) B=$afterB (want $origB)")
  }
  Write-Output ("P222_MOVE_VERIFY_OK A=$afterA B=$afterB")
}

try {
  Write-Output ("P222_MOVE_BACKUPFILE " + $BackupFile)
  if ($Action -eq 'status') {
    Show-Adapters 'before'
    if (Test-Path -LiteralPath $BackupFile) { Write-Output ('P222_MOVE_BACKUP ' + ((Get-Content -LiteralPath $BackupFile) -join '; ')) } else { Write-Output 'P222_MOVE_BACKUP none' }
    exit 0
  }
  if ($Action -eq 'move') {
    Show-Adapters 'before'
    if (Test-Path -LiteralPath $BackupFile) {
      $existing = Read-Backup $BackupFile
      Write-Output ('P222_MOVE_BACKUP_EXISTS ' + $BackupFile + ' A=' + $existing['A'] + ' B=' + $existing['B'])
      throw 'backup already exists for this pair; run restore first (refusing to overwrite backup)'
    }
    $origA = Get-AdMac $A
    $origB = Get-AdMac $B
    $tmp = Norm $TempMac
    if (-not (MacOk $origA) -or -not (MacOk $origB) -or -not (MacOk $tmp)) { throw 'invalid MAC address in adapter or TempMac' }
    if ($origA -eq $tmp) { throw ('if' + $A + ' already has TempMac; run restore first') }
    if ($origA -eq $origB) { throw ('if' + $A + ' and if' + $B + ' have identical MAC ' + $origA) }
    if (-not (Test-Path -LiteralPath $BackupDir)) { New-Item -ItemType Directory -Path $BackupDir -Force | Out-Null }
    $bk = @(
      'Version=2',
      ('Timestamp=' + (Get-Date).ToString('yyyy-MM-ddTHH:mm:ssK')),
      ('A=' + $origA),
      ('B=' + $origB),
      ('Temp=' + $tmp),
      ('AIdx=' + $A),
      ('BIdx=' + $B)
    )
    $tmpPath = $BackupFile + '.tmp'
    Set-Content -LiteralPath $tmpPath -Value $bk -Encoding ASCII
    Move-Item -LiteralPath $tmpPath -Destination $BackupFile -Force
    Write-Output ("P222_MOVE_BACKUP_WRITTEN A=$origA B=$origB Temp=$tmp File=$BackupFile")
    try {
      # Release A's original MAC first, then assign it to B.
      Set-MacAndRestart $A $tmp $WaitSec
      Set-MacAndRestart $B $origA $WaitSec
      Write-Output 'P222_MOVE_DONE'
      Show-Adapters 'after'
      exit 0
    } catch {
      Write-Output ('P222_MOVE_FAILED ' + $_.Exception.Message)
      try {
        $bh = @{A=$origA; B=$origB; AIdx=$A; BIdx=$B}
        Restore-Pair $bh $false
        Write-Output 'P222_MOVE_AUTO_RESTORED'
        Remove-Item -LiteralPath $BackupFile -Force -ErrorAction SilentlyContinue
      } catch {
        Write-Output ('P222_MOVE_AUTO_RESTORE_FAILED ' + $_.Exception.Message)
        Write-Output ('P222_MOVE_MANUAL_RESTORE backup=' + $BackupFile + '; run: powershell -File p222_move.ps1 -Action restore -A ' + $A + ' -B ' + $B)
      }
      exit 2
    }
  }
  if ($Action -eq 'restore') {
    $rmap = Read-Backup $BackupFile
    Show-Adapters 'before'
    try {
      Restore-Pair $rmap $false
    } catch {
      if (-not $Force) {
        Write-Output ('P222_RESTORE_REFUSED ' + $_.Exception.Message)
        Write-Output ('P222_RESTORE_MANUAL verify MACs first; backup kept at ' + $BackupFile)
        exit 3
      }
      Write-Output ('P222_RESTORE_FORCE ' + $_.Exception.Message)
      Restore-Pair $rmap $false
    }
    Show-Adapters 'after'
    Restore-Pair $rmap $true
    Remove-Item -LiteralPath $BackupFile -Force -ErrorAction SilentlyContinue
    Write-Output 'P222_RESTORE_DONE'
    exit 0
  }
} catch {
  Write-Output ('P222_MOVE_ERROR ' + $_.Exception.Message)
  exit 1
}
