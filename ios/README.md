# Set up the four iPhone Shortcuts

Connect the iPhone to the relay's tailnet. These templates use the relay URL and the **iphone** device token. Use the HTTPS URL printed by the Linux installer. To retrieve the token, run this on the relay host.

```sh
~/.local/bin/share-relay -config ~/.local/share/ios-windows-share/relay.json -show-token iphone
```

The four `.shortcut` files are unsigned, editable Apple workflow property lists. The repository copies contain a token placeholder. Enter your token after import. Treat a configured copy as a credential if you later share or export it.

You can also follow the [token-free Shortcuts guide](../docs/shortcuts.md) to build the workflows on the iPhone.

## Import using a Mac

From this directory on a Mac signed in to your Apple Account, use Apple's built-in Shortcuts CLI to sign the templates. This step is only needed to distribute the files for import.

```sh
mkdir -p signed
for file in ./*.shortcut; do
  shortcuts sign --mode anyone --input "$file" --output "signed/${file#./}"
done
```

AirDrop the four signed files to the phone and open each in Shortcuts. Answer the two import questions. In each shortcut, the first **Text** action is the relay URL without a trailing slash, and the second is the raw iPhone token. You can edit those two fields later. On first use, allow the shortcut to contact your relay.

## Create directly on an iPhone

You can also build the following four workflows in the native Shortcuts editor. Start each with the two **Text** actions above. Rename their output variables **Relay URL** and **iPhone Token**. In every **Get Contents of URL** action, add an **Authorization** header containing the literal text `Bearer ` followed by the **iPhone Token** variable. Insert variables with the Shortcuts variable picker.

### Send Clipboard

1. **Get Clipboard**, then **Get Type** of the clipboard item.
2. **If** the clipboard item has any value, add a nested **If** its type is `Image`. On a non-English iPhone, use the image type name that **Get Type** returns.
3. In the image branch, **Convert Image** from the original clipboard item to **PNG** with metadata preservation off. **Get Contents of URL** at `[Relay URL]/clipboard` with method **POST**, request body **File**, the converted image as the body, and the **Content-Type** header `image/png`.
4. In **Otherwise**, **Get Text from Input** from the original clipboard item. POST it to the same URL with request body **File** and **Content-Type** set to `text/plain; charset=utf-8`. Close both conditions.

### Receive Clipboard

1. **Get Contents of URL** at `[Relay URL]/clipboard` with method **GET**.
2. **If** the result has any value, **Copy to Clipboard** using that result. Enable **Local Only**. In **Otherwise**, **Show Result** with “The relay clipboard is empty.”

### Send Files

1. Enable **Show in Share Sheet** in shortcut details. Accept files, media, images, and PDFs.
2. **If** Shortcut Input has any value, **Get Variable** for Shortcut Input. In **Otherwise**, **Select File** with **Select Multiple** enabled.
3. **Repeat with Each** item in the **If Result**. **Get Name** of Repeat Item, then **URL Encode** the name.
4. **Get Contents of URL** at `[Relay URL]/files?name=[Encoded Name]`. Use **POST**, request body **File**, the original **Repeat Item** as the body, and **Content-Type** `application/octet-stream`. Add **Nothing** before **End Repeat** to discard upload receipts.

### Receive Files

1. **Get Contents of URL** at `[Relay URL]/files?view=shortcuts` with method **GET**. Keep the resulting dictionary.
2. **Get Dictionary Value** set to **All Keys**. **If** the keys have any value, **Choose from List** using the keys and enable **Select Multiple**.
3. **Repeat with Each** selected label. **Get Dictionary Value** for the key **Repeat Item** in the original dictionary. Its value is an already-encoded path beginning with `/files/`.
4. **Get Contents of URL** at `[Relay URL][Path]` with **GET**. **Save File** with **Ask Where to Save** enabled. Add **Nothing** before **End Repeat**. In the outer **Otherwise**, show “No files are waiting.”

## Quick access and device checks

Assign **Send Clipboard** to Back Tap in **Settings → Accessibility → Touch → Back Tap**. Add **Receive Clipboard** to the Home Screen or a Shortcuts control in Control Center. **Send Files** also works from Files or Photos through the Share Sheet.

For the first device test, send a copied photo and paste it into Paint on Windows. Then send multiline text with emoji back to the iPhone. Send two same-named files and a large video through the Share Sheet, including a video stored in iCloud Drive if you normally use that file provider. Check the saved sizes and that the original filenames survive. File uploads run one at a time. Actual Share Sheet memory use and the maximum successful transfer size depend on the phone, iOS version, and file provider.
