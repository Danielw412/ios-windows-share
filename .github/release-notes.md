## Install

**1. Linux relay.** Run this as your normal user on an always-on Linux computer that has Tailscale:

```sh
curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh | sh
```

**2. Windows app.** Run this in PowerShell, then paste the relay URL and Windows token from step 1:

```powershell
irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1 | iex
```

**3. iPhone.** Build the four shortcuts with the [Shortcuts guide](https://github.com/Danielw412/ios-windows-share/blob/main/docs/shortcuts.md).

Running either installer again updates to the newest release. The [README](https://github.com/Danielw412/ios-windows-share#readme) covers setup, everyday use, and troubleshooting.

## Files

| File | For |
| --- | --- |
| `share-relay-linux-amd64` / `-arm64` / `-arm` | Linux relay (x86-64, 64-bit ARM, 32-bit ARMv6 and later) |
| `ios-windows-share.exe` | Windows 10 and 11 tray app (x64) |
| `install.sh`, `install.ps1` | The installers above |
| `SHA256SUMS` | Checksums, which both installers verify |
