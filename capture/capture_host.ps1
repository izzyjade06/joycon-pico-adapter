# Logs the capture firmware's USB serial output and forwards commands to it.
# Commands: append lines to $Cmd (e.g. Add-Content commands.txt "spi 0 0 13000 40"); each new line is sent.
# Stops after $Seconds, or when a file named "stop" appears next to the log.
param(
    [string]$Port = 'COM4',
    [int]$Seconds = 3600,
    [string]$Dir = "$env:LOCALAPPDATA\joycon2-capture"
)
New-Item -ItemType Directory -Force $Dir | Out-Null
$stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
$Out = Join-Path $Dir "capture-$stamp.log"
$Cmd = Join-Path $Dir 'commands.txt'
$Stop = Join-Path $Dir 'stop'
Remove-Item $Stop -ErrorAction SilentlyContinue
if (-not (Test-Path $Cmd)) { New-Item -ItemType File $Cmd | Out-Null }
$sent = (Get-Content $Cmd).Count   # ignore commands from earlier sessions

$sp = New-Object System.IO.Ports.SerialPort $Port, 115200, 'None', 8, 'One'
$sp.DtrEnable = $true; $sp.RtsEnable = $true; $sp.ReadTimeout = 50; $sp.NewLine = "`n"
$sp.Open()
$w = [System.IO.StreamWriter]::new($Out, $false)
$w.AutoFlush = $true
$w.WriteLine("=== opened $Port at $(Get-Date -Format o)")
Set-Content (Join-Path $Dir 'current.txt') $Out
$end = (Get-Date).AddSeconds($Seconds)
$lastCheck = Get-Date
while ((Get-Date) -lt $end -and -not (Test-Path $Stop)) {
    try { $line = $sp.ReadLine(); $w.WriteLine($line.TrimEnd()) } catch [TimeoutException] { }
    if (((Get-Date) - $lastCheck).TotalMilliseconds -ge 200) {
        $lastCheck = Get-Date
        $all = @(Get-Content $Cmd)
        while ($sent -lt $all.Count) {
            $c = $all[$sent]; $sent++
            if ($c.Trim()) { $sp.WriteLine($c.Trim()); $w.WriteLine("> $($c.Trim())") }
        }
    }
}
$w.WriteLine("=== closed $(Get-Date -Format o)")
$w.Close(); $sp.Close()
