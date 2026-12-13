# Linux relay

`share-relay` is one statically linked Go program. It uses only the Go standard library. It keeps the latest clipboard item in memory, stores files on disk, and notifies the Windows app through a long-lived [Server-Sent Events](https://developer.mozilla.org/docs/Web/API/Server-sent_events) connection. It listens only on `127.0.0.1`. Tailscale Serve provides HTTPS inside your tailnet.

## Installation

The [one-line installer](../README.md#1-install-the-relay-on-linux) is the easiest path. It runs as your normal user and does the following:

1. Downloads `share-relay` for your processor from the latest GitHub release, checks it against `SHA256SUMS`, and installs it as `~/.local/bin/share-relay`.
2. Runs `share-relay -setup`. On the first run, setup creates `~/.local/share/ios-windows-share/relay.json` with random tokens. On every run, it records the iPhone's tailnet addresses, runs `tailscale serve --bg --https=8799 http://127.0.0.1:8799`, and prints the relay URL and Windows token.
3. Installs and restarts the systemd user service `ios-windows-share`, and turns on lingering when allowed so it runs while you are logged out.
4. Checks that `https://<this machine>:8799/health` answers.

Running the installer again updates the program and keeps your tokens and settings. It accepts these environment variables:

| Variable | Purpose |
| --- | --- |
| `IPHONE=<name>` | Choose the iPhone by its Tailscale device name when the tailnet has several iOS devices. `none` skips iPhone detection. |
| `PORT=<port>` | Port for a new installation. The default is 8799. An existing configuration keeps its port. |
| `VERSION=v1.2.3` | Install a specific release instead of the latest. |
| `RELAY_BINARY=<path>` | Install a `share-relay` you built yourself instead of downloading one. |

For example: `curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh | IPHONE=my-iphone sh`

### Manual installation

```sh
git clone https://github.com/Danielw412/ios-windows-share.git
cd ios-windows-share
sh deploy/build-relay.sh                      # needs Go 1.22 or later; writes build/share-relay
install -D -m 755 build/share-relay ~/.local/bin/share-relay
~/.local/bin/share-relay -config ~/.local/share/ios-windows-share/relay.json -setup
install -D -m 644 deploy/ios-windows-share.service ~/.config/systemd/user/ios-windows-share.service
systemctl --user daemon-reload
systemctl --user enable --now ios-windows-share
sudo loginctl enable-linger "$USER"           # keep it running while you are logged out
```

## Commands

| Command | Purpose |
| --- | --- |
| `share-relay -config <file>` | Run the relay. The systemd service runs this. |
| `share-relay -config <file> -init` | Create a new configuration with random tokens for a manual setup. |
| `share-relay -config <file> -setup [-iphone <name>\|auto\|none] [-port <n>]` | Create or update the configuration, enable Tailscale Serve, and print the relay URL and Windows token. |
| `share-relay -config <file> -show-token windows` | Print one device's token. |
| `share-relay -version` | Print the version. |

## Configuration

The configuration file is `~/.local/share/ios-windows-share/relay.json`, with mode 0600. Restart the service after you edit it: `systemctl --user restart ios-windows-share`.

| Field | Default | Meaning |
| --- | --- | --- |
| `listen` | `127.0.0.1:8799` | Loopback address and port. A non-loopback address is refused. |
| `file_directory` | `files` | Where waiting files are stored, relative to the configuration file. |
| `tokens` | random | Device name → bearer token, at least 32 characters. Replace a token to revoke that device. |
| `addresses` | from setup | Device name → tailnet IPs that identify the device without a token. |
| `clipboard_ttl_seconds` | `3600` | How long the clipboard item stays available. |
| `file_ttl_seconds` | `86400` | How long a file stays available. |
| `clipboard_bytes` | `8388608` (8 MiB) | Largest clipboard item. It is held in memory. The maximum is 64 MiB. |
| `file_bytes` | `1073741824` (1 GiB) | Largest single file. |
| `storage_bytes` | `4294967296` (4 GiB) | Total size of all waiting files. |
| `file_count` | `256` | Number of waiting files. |

These limits are built in: images up to 16 megapixels, 4 file uploads and 2 clipboard uploads at a time, 32 Event Stream subscribers, 25-second keepalives on the event stream, and clipboard text up to 32 KiB sent inline in events.

A restart clears the clipboard. Waiting files survive restarts because each file has a metadata file next to it. The relay removes interrupted uploads at startup. Expired items become unavailable immediately and are deleted within a minute.

## How devices are identified

Every request except `GET /health` must come from a known device. The relay uses the device's name as its source, so a device never receives its own clipboard or files back.

- **Windows** sends `Authorization: Bearer <token>`. The app stores the token in Windows Credential Manager.
- **iPhone** sends no token. Shortcuts make headers tedious to set up, so the relay recognizes the phone by its tailnet address instead.
  - Tailscale Serve sets `X-Forwarded-For` to the connecting device's tailnet IP and replaces any value the client sent. WireGuard keys authenticate that IP, so another device cannot claim it.
  - The relay trusts that header only when a request has **no** `Authorization` header and arrives on a loopback connection owned by **root**, the account `tailscaled` runs as. The relay reads the connection's owner from `/proc/net/tcp`.
  - Another account on the Linux computer that connects to the port directly and sends the header gets `401`.
  - A request with a wrong token is refused even from a known address.

If you reinstall Tailscale on the iPhone, it gets new addresses. Run the installer again, or run `share-relay -setup`, to record them.

### Limit which devices can reach the relay (optional)

Other devices on your tailnet can reach the port, but they get `401`. To block them at the network level, add a grant like this one to your [tailnet policy](https://login.tailscale.com/admin/acls). Use your own devices' addresses from `tailscale status`. Grants are additive, so also review broader rules such as a default "allow all".

```json
{
  "src": ["<windows tailnet IP>", "<iphone tailnet IP>"],
  "dst": ["<relay tailnet IP>"],
  "ip": ["tcp:8799"]
}
```

## Operation

| Task | Command |
| --- | --- |
| Status | `systemctl --user status ios-windows-share` |
| Logs | `journalctl --user -u ios-windows-share`. Clipboard and file contents are never logged. |
| Restart | `systemctl --user restart ios-windows-share` |
| Tailscale Serve mapping | `tailscale serve status` |
| Update | Run the installer again. |
| Remove | `curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh \| sh -s uninstall`. Then delete `~/.local/share/ios-windows-share` to remove tokens and waiting files. |

## HTTP API

The API uses raw request and response bodies: UTF-8 text, PNG, or file bytes, with no JSON wrapping or Base64. JSON is used only for listings and events.

| Route | Behavior |
| --- | --- |
| `GET /health` | `204` when the relay is up. No authentication. |
| `POST /clipboard` | Stores UTF-8 `text/plain` or `image/png` and returns `204` with the new revision in `ETag`. If the request declares neither type, the relay detects PNG by its signature and otherwise expects UTF-8 text without NUL bytes. It removes a leading byte-order mark. Other `image/*` types get `415`. `If-Match: "<rev>"` replaces only that revision. `If-None-Match: *` writes only when the clipboard is empty. Both return `412` on a conflict. |
| `GET /clipboard` | Returns the current item and its `ETag`, or `204` when it is empty. Text is labeled `text/plain; charset=utf-8`. Windows app release 1 receives the bare type it expects. Supports `If-None-Match` (`304`) and `If-Match` (`412` when the item was replaced). |
| `GET /events` | Event stream. On every connection, the relay immediately sends a `snapshot` event with the device name, clipboard metadata, and waiting files. Later `change` events contain the changed parts. Text up to 32 KiB is included inline. |
| `POST /files?name=<url-encoded name>` | Streams one file and returns `201` with `id`, sanitized `name`, `size`, `type`, `source`, and `expires`. |
| `POST /files.tar` | Unpacks a tar archive in ustar, pax, or GNU format into one file per regular entry. Folders are flattened, and macOS `._*` and `.DS_Store` entries are skipped. The relay publishes all files only after the whole archive arrives. Returns `201` with the list, `400` for a damaged archive, or `422` when the archive has no files. |
| `GET /files` | Lists waiting files that other devices sent. |
| `GET /files?view=shortcuts` | Returns a dictionary of filename-and-ID labels and download paths for the importable iPhone templates. |
| `GET /files/{id}/{name}` | Downloads a file, with `Content-Disposition`, `ETag`, and byte ranges for resuming. `GET /files/{id}` also works. |
| `GET /files.tar` | Streams all waiting files that other devices sent as one tar archive. Repeated names get ` (2)`, ` (3)`, and so on. After the whole archive is sent, the relay deletes those files. Returns `204` when nothing is waiting. `HEAD` is refused so it cannot use up files. |
| `DELETE /files/{id}` | Deletes a file. |

Common errors are `401` (unknown device), `413` (too large), `429` (too many uploads at once), and `507` (storage or file-count limit reached).
