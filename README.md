# iOS Windows Share

Copy on your iPhone and paste on your Windows PC, or the reverse. You can also send photos and files in either direction. Everything travels privately over your own [Tailscale](https://tailscale.com) network through a small relay on a Linux computer you control. No cloud account, subscription, or App Store app is needed.

- **iPhone:** four Apple Shortcuts. You can run them with Back Tap, Control Center, the Home Screen, or the Share Sheet.
- **Windows:** a 400 KB tray app. Received clipboard items are ready to paste, and received files download automatically.
- **Linux relay:** one 6 MB program that uses about 6 MB of RAM. It holds the latest clipboard item for an hour and files for a day, so the other device does not need to be online.

```
 iPhone (Shortcuts) ───┐                           ┌─── Windows (tray app)
                       │   HTTPS inside Tailscale  │
                       └──►  Linux relay  ◄────────┘
                             latest clipboard: memory, 1 hour
                             files: disk, 24 hours
```

## What you need

- **A Linux computer that stays on** and uses systemd, such as a home server, Raspberry Pi, or always-on PC. x86-64, ARM64, and 32-bit ARM are supported.
- **Windows 10 or 11** (64-bit).
- **An iPhone** with the Shortcuts app, which is built in.
- **Tailscale** on all three, signed in to the same tailnet. In the [Tailscale admin console](https://login.tailscale.com/admin/dns), open **DNS** and turn on **MagicDNS** and **HTTPS Certificates**.

## Setup

Setup takes about 15 minutes. Set up the relay first. It prints the two values the other devices need.

### 1. Install the relay on Linux

Open the Tailscale app on the iPhone and make sure it is connected. The installer finds the phone on your tailnet. Then run this command on the Linux computer as your normal user, without sudo.

```sh
curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh | sh
```

It ends with something like this:

```
Relay URL:      https://myserver.example-tailnet.ts.net:8799
iPhone:         my-iphone (100.101.102.103, fd7a:115c:a1e0::1234)
Windows token:  5c1f0e...
```

Keep this output open for the next two steps.

<details>
<summary>If the installer stops with an error</summary>

- **"tailscale serve failed"**: your account needs permission to manage Tailscale. Run `sudo tailscale set --operator=$USER`, then run the installer again.
- **"Serve is not enabled on your tailnet"**: open the link it prints, approve HTTPS, and let it continue.
- **"found several iOS devices"**: choose one by its Tailscale name, for example `curl -fsSL …/install.sh | IPHONE=my-iphone sh`.
- **"no iPhone is on this tailnet yet"**: the relay still installs. Connect Tailscale on the iPhone, then run the installer again.

</details>

### 2. Install the Windows app

Open **PowerShell** from the Start menu. It does not need to run as administrator. Paste this command:

```powershell
irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1 | iex
```

The app starts and opens its **Settings** window. Paste the **Relay URL** and **Windows token** from step 1, then click **Save**. A tray icon appears in the notification area. It may be under the **^** arrow.

The installer puts the app in `%LOCALAPPDATA%\Programs\iOS Windows Share`, adds a Start menu entry, and starts it when you sign in. To install it without PowerShell, download `ios-windows-share.exe` from the [latest release](https://github.com/Danielw412/ios-windows-share/releases/latest), move it to a permanent folder, and run it. If Windows SmartScreen appears, choose **More info → Run anyway**.

### 3. Create the iPhone shortcuts

Follow the **[step-by-step Shortcuts guide](docs/shortcuts.md)**. The four shortcuts need 12 actions in total, and the only thing you type is the relay URL.

### 4. Try it

1. On the iPhone, copy some text, run **Send Clipboard**, then press **Ctrl+V** on Windows.
2. On Windows, copy some text, press **Ctrl+Alt+Shift+S**, run **Receive Clipboard** on the iPhone, then paste.
3. In Photos, select a photo, tap **Share**, choose **Send Files**, then open the tray menu and choose **Open received files folder**.

## Everyday use

| To move | Do this |
| --- | --- |
| iPhone clipboard → Windows | Copy, then run **Send Clipboard**. Paste on Windows. |
| Windows clipboard → iPhone | Copy, then press **Ctrl+Alt+Shift+S**. Run **Receive Clipboard** on the iPhone, then paste. |
| iPhone files → Windows | Share photos or files to **Send Files**. They download to `Downloads\iOS Windows Share`. |
| Windows files → iPhone | Copy files in Explorer and press **Ctrl+Alt+Shift+S**, or choose **Send files…** in the tray. Run **Receive Files** on the iPhone. |

- **Click the tray icon** on Windows to sync in whichever direction is needed. It sends what you copied, or receives what the iPhone sent, depending on which happened last. This works for files too.
- Text and images up to 8 MB work through the clipboard. For full-size camera photos, use **Send Files**.
- **Ctrl+Alt+Shift+R** fetches the relay clipboard on Windows on demand.
- Automatic clipboard sending from Windows is **off** by default, so passwords you copy are not sent. You can turn it on in the tray menu. Even then, the app skips items that password managers mark as private.

## Privacy and security

- The relay listens only on `127.0.0.1`. [Tailscale Serve](https://tailscale.com/kb/1312/serve) makes it reachable over HTTPS inside your tailnet and never on the public internet.
- The relay identifies Windows by a private token, which Windows stores in Credential Manager. It identifies the iPhone by the iPhone's tailnet address, which Tailscale vouches for. Other devices on your tailnet get "401 Unauthorized". Local accounts on the relay computer cannot imitate the iPhone. [Details](docs/relay.md#how-devices-are-identified)
- Clipboard content stays only in memory and expires after 1 hour. Files are deleted after 24 hours or once the iPhone receives them. Nothing is logged.
- Received files are never opened automatically.

## Update or remove

Running either installer again updates to the latest release and keeps your settings.

| | Update | Remove |
| --- | --- | --- |
| Linux relay | Run the install command again. | `curl -fsSL https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.sh \| sh -s uninstall` |
| Windows app | Run the install command again. | `& ([scriptblock]::Create((irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1))) -Uninstall` |
| iPhone | No updates are needed. | Delete the four shortcuts. |

## Troubleshooting

| Problem | Fix |
| --- | --- |
| A shortcut does nothing or cannot connect | Turn on the Tailscale VPN on the iPhone. |
| The relay ignores the iPhone (401) after you reinstalled Tailscale on it | Its tailnet address changed. Run the Linux installer again to detect it. |
| Windows does not get the iPhone clipboard | In the tray menu, make sure **Automatically receive clipboard** is checked, or press **Ctrl+Alt+Shift+R**. |
| The Windows app shows "Transfer failed" | Check the URL and token under **Settings…**. To print the token again, run `~/.local/bin/share-relay -config ~/.local/share/ios-windows-share/relay.json -show-token windows` on Linux. |
| Send Files does nothing | In the shortcut, set **Make Archive** → **Format** to **.tar**. |
| Something else | Run `systemctl --user status ios-windows-share` and `journalctl --user -u ios-windows-share` on Linux. The [Shortcuts guide](docs/shortcuts.md#troubleshooting) shows how to display the relay's reply on the iPhone. |

## Documentation

- [iPhone Shortcuts guide](docs/shortcuts.md)
- [Importable iPhone Shortcut templates](ios/README.md)
- [Linux relay: installation, configuration, security, and HTTP API](docs/relay.md)
- [Windows app: tray menu, hotkeys, files, and removal](docs/windows.md)
- [Development: building, testing, and releasing](docs/development.md)

## License

[MIT](LICENSE)
