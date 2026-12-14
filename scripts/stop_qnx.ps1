$procs = Get-CimInstance Win32_Process | Where-Object { $_.Name -eq "qemu-system-x86_64.exe" -and $_.CommandLine -match "disk-qemu\.vmdk" }
if ($procs) {
    foreach ($p in $procs) {
        Stop-Process -Id $p.ProcessId -Force
        Write-Host "[SafeReflex] Stopped QEMU PID=$($p.ProcessId)"
    }
} else {
    Write-Host "[SafeReflex] No running SafeReflex QEMU instance found."
}
