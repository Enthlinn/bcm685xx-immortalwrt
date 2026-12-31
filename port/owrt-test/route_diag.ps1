$ErrorActionPreference='Continue'
Write-Output ('ROUTES_BEFORE=' + ((Get-NetRoute -DestinationPrefix '192.168.1.77/32' -ErrorAction SilentlyContinue | ForEach-Object { $_.InterfaceIndex.ToString() + ':' + $_.NextHop }) -join ','))
try { New-NetRoute -DestinationPrefix '192.168.1.77/32' -InterfaceIndex 20 -NextHop '0.0.0.0' -RouteMetric 1 -PolicyStore ActiveStore -ErrorAction Stop | Out-Null; Write-Output 'ADD_RC=0' } catch { Write-Output ('ADD_ERR=' + $_.Exception.Message) }
Write-Output ('ROUTES_AFTER=' + ((Get-NetRoute -DestinationPrefix '192.168.1.77/32' -ErrorAction SilentlyContinue | ForEach-Object { $_.InterfaceIndex.ToString() + ':' + $_.NextHop }) -join ','))
$fn = Find-NetRoute -RemoteIPAddress '192.168.1.77' -ErrorAction SilentlyContinue
foreach ($x in $fn) { Write-Output ('FIND ifIndex=' + $x.InterfaceIndex + ' prefix=' + $x.DestinationPrefix + ' src=' + $x.IPAddress + ' next=' + $x.NextHop) }
Write-Output ('IF20_IPS=' + ((Get-NetIPAddress -InterfaceIndex 20 -AddressFamily IPv4 -ErrorAction SilentlyContinue | ForEach-Object { $_.IPAddress + '/' + $_.PrefixLength }) -join ','))
Remove-NetRoute -DestinationPrefix '192.168.1.77/32' -Confirm:$false -ErrorAction SilentlyContinue | Out-Null
Write-Output ('ROUTES_FINAL=' + ((Get-NetRoute -DestinationPrefix '192.168.1.77/32' -ErrorAction SilentlyContinue | ForEach-Object { $_.InterfaceIndex.ToString() }) -join ','))
