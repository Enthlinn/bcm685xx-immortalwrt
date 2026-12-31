Get-NetIPAddress -InterfaceIndex 20 -AddressFamily IPv4 | ForEach-Object { Write-Output ('IP=' + $_.IPAddress + ' state=' + $_.AddressState + ' prefixOrigin=' + $_.PrefixOrigin + ' skip=' + $_.SkipAsSource) }
Get-NetRoute -DestinationPrefix '192.168.1.254/32' -ErrorAction SilentlyContinue | ForEach-Object { Write-Output ('R254 if=' + $_.InterfaceIndex + ' next=' + $_.NextHop) }
