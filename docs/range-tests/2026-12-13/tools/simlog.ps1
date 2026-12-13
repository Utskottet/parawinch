# Logs every command the sim receives (uplink) with PC timestamp, for matching
# against the phone app's CSV (GPS distance) afterwards.
# usage: simlog.ps1 -Label old -Minutes 60
param([string]$Port = 'COM10', [string]$Label = 'walk', [int]$Minutes = 60)
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$csv = Join-Path $dir ("simlog_{0}_{1:yyyyMMdd_HHmmss}.csv" -f $Label, (Get-Date))
"time,epoch,seq,state,rssi_dBm,snr_dB" | Set-Content -Encoding utf8 $csv
$p = New-Object System.IO.Ports.SerialPort $Port, 115200
$p.RtsEnable = $false; $p.DtrEnable = $true   # DTR needed for output; RTS low = no reset
$p.NewLine = "`n"; $p.ReadTimeout = 1000
$p.Open()
$end = (Get-Date).AddMinutes($Minutes)
$pend = $null; $n = 0
while ((Get-Date) -lt $end) {
  try { $line = $p.ReadLine() } catch { continue }
  if ($line -match 'CMD RECEIVED\s+seq:(\d+)\s+state:(\d+)') {
    $pend = @{ t = Get-Date; seq = $Matches[1]; st = $Matches[2] }
  } elseif ($pend -and $line -match 'RSSI:\s*(-?[\d.]+)\s*dBm\s+SNR:\s*(-?[\d.]+)') {
    $t = $pend.t
    $epoch = ([DateTimeOffset]$t).ToUnixTimeMilliseconds() / 1000.0
    $row = "{0:HH:mm:ss.fff},{1:F3},{2},{3},{4},{5}" -f $t, $epoch, $pend.seq, $pend.st, $Matches[1], $Matches[2]
    Add-Content -Encoding utf8 $csv $row
    $n++; Write-Output "$row"
    $pend = $null
  }
}
$p.Close()
Write-Output "done: $n commands -> $csv"
