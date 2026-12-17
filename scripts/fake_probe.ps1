# Pretends to be a Quest app of protocol $Version searching for the PC (discovery probe), for $Seconds.
param([int]$Version = 10, [int]$Seconds = 20)
$udp = New-Object System.Net.Sockets.UdpClient
$bytes = [byte[]](0x46, 0x56, 0x52, 0x51, ($Version -band 0xff), ($Version -shr 8))
for ($i = 0; $i -lt $Seconds; $i++) {
    [void]$udp.Send($bytes, $bytes.Length, '127.0.0.1', 9943)
    Start-Sleep -Seconds 1
}
$udp.Close()
