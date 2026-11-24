# Logs the adapter's USB serial port (the "Joy-Con adapter log" COM port) and forwards commands.
# The adapter re-plugs its USB side whenever a Joy-Con connects or disconnects, so this reopens the port.
# Commands: append lines to commands.txt in $Dir (e.g. "stat", "sim l", "tone l 160 0.3 l").
param([int]$Seconds = 3600, [string]$Dir = "$env:LOCALAPPDATA\joycon-adapter")
New-Item -ItemType Directory -Force $Dir | Out-Null
$Out = Join-Path $Dir ("adapter-" + (Get-Date -Format 'yyyyMMdd-HHmmss') + ".log")
$Cmd = Join-Path $Dir 'commands.txt'; $Stop = Join-Path $Dir 'stop'
Remove-Item $Stop -ErrorAction SilentlyContinue
if (-not (Test-Path $Cmd)) { New-Item -ItemType File $Cmd | Out-Null }
$sent = @(Get-Content $Cmd).Count
Set-Content (Join-Path $Dir 'current.txt') $Out
$w = [System.IO.StreamWriter]::new($Out, $false); $w.AutoFlush = $true
function Find-Port {
    $d = Get-CimInstance Win32_PnPEntity -Filter "Name LIKE '%(COM%'" | Where-Object { $_.PNPDeviceID -match 'VID_057E&PID_200E' } | Select-Object -First 1
    if ($d -and $d.Name -match '\((COM\d+)\)') { return $Matches[1] }
}
$end = (Get-Date).AddSeconds($Seconds); $sp = $null; $lastCheck = Get-Date
while ((Get-Date) -lt $end -and -not (Test-Path $Stop)) {
    if (-not $sp -or -not $sp.IsOpen) {
        $port = Find-Port
        if (-not $port) { Start-Sleep -Milliseconds 300; continue }
        try {
            $sp = New-Object System.IO.Ports.SerialPort $port, 115200, 'None', 8, 'One'
            $sp.DtrEnable = $true; $sp.ReadTimeout = 50; $sp.NewLine = "`n"; $sp.Open()
            $w.WriteLine("=== $(Get-Date -Format HH:mm:ss.fff) opened $port")
        } catch { $sp = $null; Start-Sleep -Milliseconds 300; continue }
    }
    try { $line = $sp.ReadLine(); $w.WriteLine("$(Get-Date -Format HH:mm:ss.fff) $($line.TrimEnd())") }
    catch [TimeoutException] { }
    catch { $w.WriteLine("=== $(Get-Date -Format HH:mm:ss.fff) port lost"); try { $sp.Close() } catch {}; $sp = $null }
    if ($sp -and ((Get-Date) - $lastCheck).TotalMilliseconds -ge 200) {
        $lastCheck = Get-Date; $all = @(Get-Content $Cmd)
        while ($sent -lt $all.Count) { $c = $all[$sent].Trim(); $sent++; if ($c) { try { $sp.WriteLine($c); $w.WriteLine("> $c") } catch {} } }
    }
}
$w.WriteLine("=== closed"); $w.Close(); if ($sp) { $sp.Close() }
