#include "client.hpp"
#include <cstdio>

namespace {
void check(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}
unsigned rendered = 0;
LRESULT CALLBACK testWindow(HWND h, UINT msg, WPARAM w, LPARAM l) {
  if (msg == WM_RENDERFORMAT) {
    ++rendered;
    renderImage(h, (UINT)w);
    return 0;
  }
  if (msg == WM_DESTROYCLIPBOARD) {
    discardImage();
    return 0;
  }
  return DefWindowProcW(h, msg, w, l);
}
} // namespace
int main() {
  try {
    // A private window station has its own clipboard. Never inspect or alter
    // the interactive user's clipboard when exercising production handlers.
    auto station = CreateWindowStationW(nullptr, 0, WINSTA_ALL_ACCESS, nullptr);
    check(station && SetProcessWindowStation(station),
          "private window station");
    auto desktop = CreateDesktopW(L"ClipboardTest", nullptr, nullptr, 0,
                                  GENERIC_ALL, nullptr);
    check(desktop && SetThreadDesktop(desktop), "private desktop");
    winrt::init_apartment(winrt::apartment_type::single_threaded);

    HKEY temporary{};
    wstring subkey = L"Software\\iOSWindowsShare-Test-" +
                     std::to_wstring(GetCurrentProcessId());
    check(RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr,
                          REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                          &temporary, nullptr) == ERROR_SUCCESS,
          "temporary test settings");
    HKEY isolatedSettings{};
    check(RegCreateKeyExW(temporary, L"Software\\iOS Windows Share", 0, nullptr,
                          REG_OPTION_VOLATILE, KEY_ALL_ACCESS, nullptr,
                          &isolatedSettings, nullptr) == ERROR_SUCCESS,
          "create isolated app settings");
    RegCloseKey(isolatedSettings);
    check(RegOverridePredefKey(HKEY_CURRENT_USER, temporary) == ERROR_SUCCESS,
          "isolate test settings");
    WNDCLASSW wc{};
    wc.lpfnWndProc = testWindow;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ShareTest";
    check(RegisterClassW(&wc) != 0, "register test window");
    mainWindow = CreateWindowW(wc.lpszClassName, L"", 0, 0, 0, 0, 0, nullptr,
                               nullptr, wc.hInstance, nullptr);
    check(mainWindow != nullptr, "create test window");
    Clip text;
    text.manual = true;
    text.type = L"text/plain";
    text.revision = L"a";
    text.sequence = GetClipboardSequenceNumber();
    string sample = "multiple\r\nlines \xf0\x9f\x8d\x8f";
    text.bytes.assign(sample.begin(), sample.end());
    check(applyClipboard(text), "apply text");
    check(OpenClipboard(mainWindow), "open private clipboard");
    auto handle = GetClipboardData(CF_UNICODETEXT);
    check(handle != nullptr, "get unicode text");
    auto p = (wchar_t *)GlobalLock(handle);
    check(p && utf8(p) == sample, "unicode round trip");
    GlobalUnlock(handle);
    CloseClipboard();

    BITMAPINFOHEADER hdr{};
    hdr.biSize = sizeof hdr;
    hdr.biWidth = 3;
    hdr.biHeight = 2;
    hdr.biPlanes = 1;
    hdr.biBitCount = 24;
    Bytes dib(sizeof hdr + 24, 0x88);
    memcpy(dib.data(), &hdr, sizeof hdr);
    auto png = encodeDib(dib.data(), dib.size());
    check(png.size() >= 24 && png[1] == 'P', "WIC PNG encoding");
    Clip image;
    image.manual = true;
    image.type = L"image/png";
    image.revision = L"b";
    image.bytes = png;
    image.sequence = GetClipboardSequenceNumber();
    check(applyClipboard(image) && rendered == 0, "delayed image publication");
    check(OpenClipboard(mainWindow), "open delayed formats");
    auto imageHandle = GetClipboardData(CF_DIBV5);
    check(imageHandle && rendered == 1, "render image on paste");
    auto header = (BITMAPV5HEADER *)GlobalLock(imageHandle);
    check(header && header->bV5Width == 3 && header->bV5Height == -2,
          "rendered dimensions");
    auto pixels = (BYTE *)header + sizeof(*header);
    check(pixels[0] == 0x88 && pixels[1] == 0x88 && pixels[2] == 0x88,
          "rendered pixels");
    GlobalUnlock(imageHandle);
    auto compressed = GetClipboardData(pngFormat());
    check(compressed && rendered == 2, "native PNG paste");
    auto bytes = GlobalLock(compressed);
    check(bytes && memcmp(bytes, png.data(), png.size()) == 0,
          "lossless PNG paste");
    GlobalUnlock(compressed);
    CloseClipboard();
    auto seq = GetClipboardSequenceNumber();
    text.ticket = 0;
    newestClip = 1;
    check(applyClipboard(text) && GetClipboardSequenceNumber() == seq,
          "superseded receive was ignored");

    auto plan = [](uint64_t local, uint64_t clip, uint64_t files) {
      auto p = planSync(local, clip, files);
      return (p.send ? 4 : 0) + (p.clipboard ? 2 : 0) + (p.files ? 1 : 0);
    };
    check(plan(0, 0, 0) == 0, "sync with nothing new");
    check(plan(3, 1, 2) == 4, "sync sends the newest copy");
    check(plan(1, 2, 0) == 2, "sync receives a newer clipboard");
    check(plan(1, 0, 2) == 1, "sync receives newer files");
    check(plan(2, 1, 3) == 1, "sync keeps a copy newer than the clipboard");
    check(plan(1, 3, 2) == 3, "sync receives clipboard and files");

    // The clipboard still holds an image that this app applied.
    noteClipboardChange();
    check(!unsentCopy(), "received items are not unsent copies");
    check(OpenClipboard(nullptr) && EmptyClipboard(), "copy as another app");
    auto copy = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 4);
    check(copy && SetClipboardData(CF_UNICODETEXT, copy), "set copied text");
    CloseClipboard();
    noteClipboardChange();
    auto event = unsentCopy();
    check(event != 0, "a local copy is unsent");
    endSend(event, false);
    check(unsentCopy() == event, "a failed send stays unsent");
    endSend(event, true);
    check(!unsentCopy() && !sendingCopy(), "a finished send is synced");
    DestroyWindow(mainWindow);
    RegOverridePredefKey(HKEY_CURRENT_USER, nullptr);
    RegCloseKey(temporary);
    RegDeleteTreeW(HKEY_CURRENT_USER, subkey.c_str());
    puts("PASS: private clipboard, Unicode, WIC PNG encode, delayed DIB/PNG "
         "paste, superseded revision, sync direction");
    return 0;
  } catch (const winrt::hresult_error &e) {
    fprintf(stderr, "WinRT/WIC failure 0x%08x\n", (unsigned)e.code().value);
    return 1;
  } catch (const std::exception &e) {
    fprintf(stderr, "FAIL: %s (Win32 %lu)\n", e.what(), GetLastError());
    return 1;
  }
}
