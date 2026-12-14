param(
    [switch]$Rebuild,
    [switch]$Headless
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$VmDir = Join-Path $RepoRoot "vm"
$QemuExe = "C:\Program Files\qemu\qemu-system-x86_64.exe"

if (-not (Test-Path $QemuExe)) {
    throw "QEMU not found at $QemuExe"
}

if ($Rebuild) {
    Write-Host "[SafeReflex] Building QNX 8.0 binaries & updating VM image..."
    $env:PATH = "C:\Program Files\qemu;" + $env:PATH
    cmd /c "cd /d ""$RepoRoot"" && call C:\Users\koushik\qnx800\qnxsdp-env.bat >nul && make -j4"
    if ($LASTEXITCODE -ne 0) { throw "make failed" }
    cmd /c "cd /d ""$VmDir"" && call C:\Users\koushik\qnx800\qnxsdp-env.bat >nul && mkqnximage --type=qemu --arch=x86_64 --ssh-ident=C:/Users/koushik/.ssh/id_ed25519.pub --noprompt --build=sd"
    if ($LASTEXITCODE -ne 0) { throw "mkqnximage failed" }
}

$QemuArgs = @(
    "-smp", "2",
    "-cpu", "max",
    "-m", "1024",
    "-drive", "file=output\disk-qemu.vmdk,if=ide,id=drv0",
    "-netdev", "user,id=net0,hostfwd=tcp::2222-:22,hostfwd=tcp::7777-:7777,hostfwd=tcp::7778-:7778",
    "-device", "virtio-net-pci,netdev=net0",
    "-kernel", "output\ifs.bin"
)

if ($Headless) {
    $SerialLog = "output\qemu-serial.log"
    $ErrLog = "output\qemu-stderr.log"
    $OutLog = "output\qemu-stdout.log"
    $QemuArgs += @("-display", "none", "-monitor", "none", "-serial", "file:$SerialLog")
    Write-Host "[SafeReflex] Launching QNX 8.0 QEMU in background (serial log: $VmDir\$SerialLog)..."
    $proc = Start-Process -FilePath $QemuExe -ArgumentList $QemuArgs -WorkingDirectory $VmDir -RedirectStandardOutput $OutLog -RedirectStandardError $ErrLog -PassThru -WindowStyle Hidden
    Write-Host "[SafeReflex] QEMU PID=$($proc.Id) | SSH localhost:2222 | Telemetry 7777 | Ctrl 7778"
} else {
    $QemuArgs += @("-nographic", "-serial", "mon:stdio")
    Write-Host "[SafeReflex] Launching QNX 8.0 QEMU (Ctrl-A X to exit)..."
    Push-Location $VmDir
    try {
        & $QemuExe @QemuArgs
    } finally {
        Pop-Location
    }
}
