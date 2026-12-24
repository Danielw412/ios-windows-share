# Windows app

`ios-windows-share.exe` is a native C++ tray app of about 400 KB, built only on Windows APIs: WinHTTP, Win32 clipboard, Windows Imaging Component, and the shell. It has no runtime to install and keeps a single connection open to the relay, so it uses no CPU while idle.

## Install and pair

Run this in PowerShell. It does not need administrator rights.

```powershell
irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1 | iex
```

The installer does the following:

- downloads `ios-windows-share.exe` from the latest release and checks it against `SHA256SUMS`
- installs it to `%LOCALAPPDATA%\Programs\iOS Windows Share`
- adds a Start menu entry and turns on **Start with Windows**
- starts the app

On first start, the **Settings** window opens. Enter the **Relay URL** and **Windows token** that the Linux installer printed. You can reopen it from the tray menu with **Settings…**. To print the token again on Linux, run:

```sh
~/.local/bin/share-relay -config ~/.local/share/ios-windows-share/relay.json -show-token windows
```

**Manual install:** download `ios-windows-share.exe` from the [latest release](https://github.com/Danielw412/ios-windows-share/releases/latest) and put it in a folder where it can stay, because **Start with Windows** remembers its location. Then run it. A browser download is unsigned, so SmartScreen may warn you. Choose **More info → Run anyway**.

## Tray menu

Click the tray icon to [sync](#sync-with-one-click). Right-click it to open the menu, or double-click it to open **Settings**. If you can't see it, look under the **^** arrow in the notification area.

| Item | What it does |
| --- | --- |
| Sync now | Does the same as clicking the icon. |
| Send clipboard (**Ctrl+Alt+Shift+S**) | Sends the current clipboard. If you copied files in Explorer, it sends those files instead. |
| Receive clipboard (**Ctrl+Alt+Shift+R**) | Fetches the relay clipboard now. |
| Send files… | Lets you pick files to send. |
| Open received files folder | Opens `Downloads\iOS Windows Share`. |
| Automatically send clipboard | Off by default. When it's on, every copy is sent, except items that password managers mark as private. |
| Automatically receive clipboard | On by default. Clipboard items sent from the iPhone are ready to paste right away. |
| Automatically download files | On by default. Files sent from the iPhone download as soon as they arrive. |
| Start with Windows | Starts the app when you sign in. |
| Show Send in File Explorer | Adds **Send with iOS Windows Share** to the right-click menu for files. On Windows 11, it is under **Show more options**. |
| Settings… | Relay URL and token. |
| Exit | Closes the app. |

## Sync with one click

Clicking the tray icon checks the relay and acts on whatever happened last:

| Last event | What a click does |
| --- | --- |
| You copied text, an image, or files on Windows | Sends them. |
| The iPhone sent a clipboard item or files | Receives them, even if the automatic options are off. |
| Everything is already synced | Tells you so and changes nothing. |

- "Last" means the order in which this PC saw the events. Something sent while the PC was offline counts as new when it reconnects.
- A click never replaces a copy you have not sent yet with an older clipboard item from the iPhone.
- A click does not send an item that a password manager marked as private. Use **Send clipboard** if you want to send it.

## How it behaves

- **Received images** are offered to other apps as PNG and as a bitmap. The image is decoded only when you paste, so a large screenshot does not use memory while you are not pasting it.
- **Received files** are saved as `Downloads\iOS Windows Share\<id>\<original name>`, so two files with the same name don't collide. Downloads resume after a network drop. A small record in `%LOCALAPPDATA%\iOSWindowsShare` stops a file from downloading again after you move or delete it.
- **Missed transfers:** when the PC wakes from sleep or the network returns, the app reconnects and picks up anything sent while it was offline, if it hasn't expired.
- **Echo protection:** a clipboard item that arrives from the iPhone is never sent back. When several clipboard changes happen in quick succession, only the last one is sent.
- **Password managers:** with automatic sending on, the app skips clipboard items marked `ExcludeClipboardContentFromMonitorProcessing` or marked as not allowed in clipboard history or cloud clipboard.

## Where settings are stored

| What | Where |
| --- | --- |
| Relay URL, toggles, last clipboard revision | `HKCU\Software\iOS Windows Share` |
| Windows token | Windows Credential Manager, generic credential `iOS Windows Share/Relay` |
| Download records and partial downloads | `%LOCALAPPDATA%\iOSWindowsShare` and `Downloads\iOS Windows Share\.partial` |

## Command line

| Command | Purpose |
| --- | --- |
| `ios-windows-share.exe` | Starts the tray app. A second copy hands over to the running one and exits. |
| `ios-windows-share.exe --send <file>...` | Sends files through the running app. Explorer's menu uses this. |
| `ios-windows-share.exe --configure <relay URL>` | Reads the token as one line on standard input and saves both, for scripted setup. |

## Remove

```powershell
& ([scriptblock]::Create((irm https://github.com/Danielw412/ios-windows-share/releases/latest/download/install.ps1))) -Uninstall
```

This closes the app and removes:

- the program and its Start menu entry
- the startup entry and the Explorer menu entry
- its settings and token
- its download records

Files you received remain in `Downloads\iOS Windows Share`.
