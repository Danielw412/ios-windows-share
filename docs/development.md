# Development

## Layout

| Path | Contents |
| --- | --- |
| `server/` | Go relay. It uses only the standard library and has no module dependencies. |
| `windows/` | C++20 tray app (`main.cpp`, `network.cpp`, `clipboard.cpp`), its clipboard test, its build script, and `install.ps1`. |
| `deploy/` | Linux installer, systemd user unit, and relay build script. |
| `docs/` | User and reference documentation. |
| `.github/workflows/build.yml` | CI for every push and pull request. It also publishes a release when a `v*` tag is pushed. |

## Relay

Building and testing need Go 1.22 or later.

```sh
cd server
go vet ./...
go test -race ./...
sh ../deploy/build-relay.sh     # writes build/share-relay, a static, stripped binary
```

The tests cover:

- token and address identity, including a forged forwarded address on a direct connection
- clipboard type detection and revisions
- event-stream snapshots
- uploads that are interrupted or exceed limits
- tar upload and download
- recovery after a restart
- iPhone selection for `-setup`

To try a build against your own tailnet without replacing the installed relay, run it with a copy of the configuration that uses another port. Then run `tailscale serve --https=<port> off` when you are done.

## Windows app

Building needs Visual Studio 2022 or its Build Tools with the **Desktop development with C++** workload and a Windows 10 or 11 SDK. `build.cmd` finds the compiler with `vswhere`, so a normal command prompt works.

```bat
windows\build.cmd        :: writes build\ios-windows-share.exe
windows\build.cmd test   :: also builds and runs the clipboard test
```

The clipboard test creates a private window station, which has its own clipboard, and uses temporary registry settings. It checks Unicode text, delayed PNG and bitmap rendering, and stale-revision handling without touching your real clipboard. The executable links the C++ runtime statically, so it runs on a clean Windows install.

## Continuous integration and releases

Every push and pull request runs the workflow:

- **Linux:** `go vet`, `go test -race`, a syntax check of `install.sh`, and relay builds for `amd64`, `arm64`, and `arm` (ARMv6 and later).
- **Windows:** the Windows build and clipboard test, followed by an install and uninstall with `install.ps1`.

To publish a release, push a version tag:

```sh
git tag v1.2.3
git push origin v1.2.3
```

The workflow then creates a GitHub release with these assets. The installers download them by name from `releases/latest/download/`, so don't rename them.

- `share-relay-linux-{amd64,arm64,arm}`
- `ios-windows-share.exe`
- `install.sh`
- `install.ps1`
- `SHA256SUMS`

The release text comes from `.github/release-notes.md`.

## Design notes

- **Tailscale Serve instead of an embedded Tailscale node.** It keeps the relay small, under 6 MB, and avoids building TLS or Tailscale into it.
- **The iPhone is identified by its address, not a token.** Shortcuts would otherwise need a token typed into every action and an extra header in each request. See [relay identity](relay.md#how-devices-are-identified) for why the forwarded address can be trusted.
- **Tar for multi-file transfers.** Shortcuts can create and extract tar archives with built-in actions. One request then carries many files with their names intact. Tar needs no compression work and streams through the relay without being held in memory.
- **Server-Sent Events instead of WebSockets.** SSE works over plain HTTP in both Go and WinHTTP without extra libraries. The relay sends a full snapshot on every reconnect, so the app doesn't need to replay missed events.
- **Images are decoded only when pasted** on Windows. The app keeps only the compressed PNG until another app asks for it.

## Reference measurements

These were measured on one x86-64 Linux host and one Windows 11 PC, each with one connected event stream:

| Component | Executable | Idle memory | CPU time over 30 idle seconds |
| --- | ---: | --- | ---: |
| Linux relay | 5.6 MB | 6.3 MiB RSS | under 1 ms |
| Windows app | 383 KiB | 2.9 MiB private, 17 MiB working set | 0 ms recorded |

A 128 MiB file went through Tailscale Serve in both directions with matching SHA-256 hashes, including a Unicode filename. Interrupted downloads resumed, and files sent while Windows was offline arrived after it reconnected.
