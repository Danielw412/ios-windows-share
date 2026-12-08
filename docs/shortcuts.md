# iPhone Shortcuts guide

You will build four shortcuts in Apple's **Shortcuts** app. They don't need a token, headers, or variables to set up. The only thing you type is your relay URL.

| Shortcut | What it does | Actions |
| --- | --- | ---: |
| [Receive Clipboard](#1-receive-clipboard) | Copies what Windows sent onto the iPhone clipboard. | 2 |
| [Send Clipboard](#2-send-clipboard) | Sends the iPhone clipboard (text or an image) to Windows. | 5 |
| [Send Files](#3-send-files) | Sends photos or files from the Share Sheet to Windows. | 2 |
| [Receive Files](#4-receive-files) | Saves the files that Windows sent. | 3 |

Start with **Receive Clipboard**. It is the shortest and shows that the connection works.

## Before you start

1. **Tailscale is connected on the iPhone.** Open the Tailscale app and check that it shows **Connected**.
2. **You have your relay URL.** The Linux installer printed it as `Relay URL`, for example:
   ```
   https://myserver.example-tailnet.ts.net:8799
   ```
   To see it again, run `~/.local/bin/share-relay -config ~/.local/share/ios-windows-share/relay.json -setup` on the Linux computer.
3. **Put the URL on the iPhone clipboard** so you can paste it instead of typing it. For example, email it to yourself or type it once into Notes and copy it.

In the steps below, **`RELAY`** means your relay URL. For example, **`RELAY/clipboard`** means `https://myserver.example-tailnet.ts.net:8799/clipboard`. Don't add a slash between them and the URL.

## How the Shortcuts editor works

- **Create a shortcut:** open Shortcuts, tap **+** at the top right, then tap the name at the top to rename it.
- **Add an action:** tap the **Search Actions** field at the bottom, type the action's name, and tap it. New actions are added **at the end** of the shortcut.
- **Move an action:** touch and hold it, then drag it to its new place.
- **Change a setting:** the highlighted words in an action, such as **URL**, **JPEG**, or **Input**, are settings. Tap one to change it.
- **Choose a variable:** when you tap a setting such as **Input** or **File**, a list opens. Choose the item named in the step, such as **Clipboard**, **Shortcut Input**, or **If Result**. If it isn't listed, tap **Select Variable**, then tap that item in the shortcut.
- **Hidden settings:** tap the arrow (**›**) at the right edge of an action to show more options, such as **Method** and **Request Body**.
- Tap **Done** when you finish.

The first time each shortcut runs, iOS asks whether it may connect to your relay, and the clipboard shortcuts also ask to use the clipboard. Choose **Always Allow** (or **Allow**) so iOS doesn't ask every time.

---

## 1. Receive Clipboard

Gets what Windows sent and puts it on the iPhone clipboard. On Windows, copy something and press **Ctrl+Alt+Shift+S** first.

1. Create a new shortcut named **Receive Clipboard**.
2. Add **Get Contents of URL**. Tap **URL**, paste your relay URL, and type `/clipboard` at the end.
3. Add **Copy to Clipboard**. It uses **Contents of URL** automatically.

When you're done, it looks like this:

```
Get contents of  RELAY/clipboard
Copy  Contents of URL  to clipboard
```

**Test:** copy text on Windows, press **Ctrl+Alt+Shift+S**, tap **▶** in the shortcut, then paste anywhere on the iPhone.

---

## 2. Send Clipboard

Sends what you copied on the iPhone to Windows, where it is ready to paste. Images are converted to PNG, which Windows understands. Links are sent as text.

1. Create a new shortcut named **Send Clipboard**.
2. Add **Get Type**. Tap **Input** and choose **Clipboard**.
3. Add **If**. Its first value is **Type** already.
   - Tap **Condition** and choose **is**.
   - Tap **Text** and type `Image`.
   - Shortcuts adds **Otherwise** and **End If** for you.
4. Add **Convert Image** and **drag it between "If" and "Otherwise"**.
   - Tap its input and choose **Clipboard**.
   - Tap **JPEG** and choose **PNG**.
5. Add **Get Text from Input** and **drag it between "Otherwise" and "End If"**.
   - Tap **Input** and choose **Clipboard**.
6. Add **Get Contents of URL** and leave it at the end, below **End If**.
   - Tap **URL**, paste your relay URL, and type `/clipboard` at the end.
   - Tap **›**. Set **Method** to **POST**.
   - Set **Request Body** to **File**.
   - Tap **File** and choose **If Result**.

When you're done, it looks like this:

```
Get type of  Clipboard
If  Type  is  Image
    Convert  Clipboard  to  PNG
Otherwise
    Get text from  Clipboard
End If
Get contents of  RELAY/clipboard
    Method: POST
    Request Body: File
    File: If Result
```

**Test:** copy text on the iPhone, run the shortcut, then press **Ctrl+V** on Windows. Try a screenshot too.

**Notes:**

- **Use Send Files for full-size camera photos.** As PNG, they are often larger than the relay's 8 MB clipboard limit. Screenshots and most web images fit.
- **If your iPhone isn't set to English,** type the word that **Get Type** shows for images in your language, not `Image`. To find it, copy a photo, tap **▶** with only **Get Type** in the shortcut, and read the result.
- **Why the If is needed:** without it, a copied link would make Shortcuts download the web page, and Windows can't paste HEIC or JPEG clipboard images.

---

## 3. Send Files

Sends photos, videos, PDFs, or any files from the Share Sheet. Windows downloads them automatically into `Downloads\iOS Windows Share`.

1. Create a new shortcut named **Send Files**.
2. Tap **ⓘ** (Details) at the bottom, turn on **Show in Share Sheet**, then tap **Done**. A **Receive … from Share Sheet** row appears at the top of the shortcut.
3. In that row, tap **Continue** (next to **If there's no input**), choose **Ask For**, and choose **Files**. This lets you pick files when you run the shortcut from the Home Screen.
4. Add **Make Archive**. Its input should be **Shortcut Input**. If it isn't, tap the input and choose it.
   - Tap **›** and set **Format** to **.tar**. **This step is required.** The relay accepts only .tar, which also skips compression, so large videos send faster.
5. Add **Get Contents of URL**.
   - Tap **URL**, paste your relay URL, and type `/files.tar` at the end.
   - Tap **›**. Set **Method** to **POST**.
   - Set **Request Body** to **File**.
   - Tap **File** and choose **Archive**.

When you're done, it looks like this:

```
Receive  Any  input from  Share Sheet
    If there's no input:  Ask For Files
Make  .tar  archive from  Shortcut Input
Get contents of  RELAY/files.tar
    Method: POST
    Request Body: File
    File: Archive
```

**Test:** in Photos, select two photos, tap **Share**, and choose **Send Files**. If it isn't in the list, scroll to the end of the actions and tap **Edit Actions** to add it. On Windows, choose **Open received files folder** in the tray menu.

The relay unpacks the archive, so Windows receives the separate files with their original names. Making the archive needs temporary free space on the iPhone about the size of the files you send.

---

## 4. Receive Files

Saves every file that Windows has sent since you last ran it. On Windows, copy files in Explorer and press **Ctrl+Alt+Shift+S**, or choose **Send files…** in the tray menu.

1. Create a new shortcut named **Receive Files**.
2. Add **Get Contents of URL**. Tap **URL**, paste your relay URL, and type `/files.tar` at the end. Leave the method as **GET**.
3. Add **Extract Archive**. It uses **Contents of URL** automatically.
4. Add **Save File**. It uses **Files** automatically. Tap **›** and check that **Ask Where to Save** is on.

When you're done, it looks like this:

```
Get contents of  RELAY/files.tar
Extract  Contents of URL
Save  Files
    Ask Where to Save: On
```

**Test:** send a file from Windows, run the shortcut, and choose a folder in the Files app.

**Notes:**

- Running the shortcut takes the files off the relay, so the next run receives only newer files. Windows keeps its own copies.
- If nothing is waiting, the relay sends back an empty response, and Shortcuts may show an error from **Extract Archive**. That only means there was nothing to receive.

---

## Make them one tap away

| Where | How |
| --- | --- |
| **Back Tap** (any recent iPhone) | **Settings → Accessibility → Touch → Back Tap → Double Tap → Send Clipboard**. Use **Triple Tap** for **Receive Clipboard**. |
| **Action button** (iPhone 15 Pro and later) | **Settings → Action Button**, choose **Shortcut**, then pick one. |
| **Control Center** | Open Control Center, touch and hold an empty area, tap **Add a Control**, search for **Shortcuts**, and pick one. |
| **Home Screen** | In Shortcuts, touch and hold the shortcut, tap **Share**, then **Add to Home Screen**. |
| **Share Sheet** | **Send Files** already appears there after step 2. |

## Troubleshooting

**Display the relay's reply.** Add **Show Result** (or **Quick Look**) at the end of a shortcut, set it to **Contents of URL**, and run the shortcut. The table below explains the replies. Remove the action when you're done.

| Reply or symptom | Meaning and fix |
| --- | --- |
| Nothing happens, "could not connect", or a timeout | The Tailscale VPN is off on the iPhone, or the relay is not running. Turn Tailscale on. On Linux, run `systemctl --user status ios-windows-share`. |
| `Unauthorized` | The relay doesn't recognize this iPhone's tailnet address. This happens after you reinstall Tailscale on the phone. Run the Linux installer again to detect the phone. |
| `Unsupported Media Type` from Send Clipboard | The clipboard held an image that wasn't converted. Check steps 3–4 and that the If tests for `Image`. |
| `Request Entity Too Large` from Send Clipboard | The image is larger than 8 MB as PNG. Use **Send Files**. |
| `Bad Request` from Send Files | **Make Archive** isn't set to **.tar**. |
| `Insufficient Storage` | The relay's 4 GB file limit is full. Files expire 24 hours after they are sent. To allow more, raise `storage_bytes` as described in the [relay guide](relay.md#configuration). |
