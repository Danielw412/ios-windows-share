#include "client.hpp"
#include "resource.h"
#include <cstdio>
#include <ctime>

constexpr wchar_t AppName[] = L"iOS Windows Share",
                  ClassName[] = L"IOSWindowsShare.Tray.1";
constexpr wchar_t RegKey[] = L"Software\\iOS Windows Share",
                  CredKey[] = L"iOS Windows Share/Relay";
constexpr wchar_t RunKey[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t ShellKey[] = L"Software\\Classes\\*\\shell\\iOSWindowsShare";
HWND mainWindow{};
std::atomic<unsigned> generation{0};
std::atomic<bool> autoReceive{true}, autoSend{false}, autoFiles{true};
Queue clipboardWork, clipboardSends, downloads, uploads;
namespace {
std::mutex cfgMutex;
Settings cfg;
NOTIFYICONDATAW icon{sizeof icon};
UINT taskbarCreated;
std::unique_ptr<Clip> waiting;
unsigned tries;
bool doubleClicked;
enum Command {
  Send = 1,
  Receive,
  Files,
  Folder,
  AutoSend,
  AutoReceive,
  AutoFiles,
  Startup,
  Explorer,
  Options,
  Quit,
  Sync
};

wstring regRead(const wchar_t *path, const wchar_t *key) {
  DWORD bytes = 0;
  if (RegGetValueW(HKEY_CURRENT_USER, path, key, RRF_RT_REG_SZ, nullptr,
                   nullptr, &bytes) != ERROR_SUCCESS)
    return {};
  wstring b(bytes / 2, 0);
  if (RegGetValueW(HKEY_CURRENT_USER, path, key, RRF_RT_REG_SZ, nullptr,
                   b.data(), &bytes) != ERROR_SUCCESS)
    return {};
  b.resize(wcsnlen_s(b.c_str(), b.size()));
  return b;
}
void regWrite(const wchar_t *path, const wchar_t *key, const wstring &value) {
  if (RegSetKeyValueW(HKEY_CURRENT_USER, path, key, REG_SZ, value.c_str(),
                      (DWORD)((value.size() + 1) * 2)) != ERROR_SUCCESS)
    throw std::runtime_error("Could not save setting");
}
wstring executable() {
  wchar_t path[32768];
  DWORD n = GetModuleFileNameW(nullptr, path, ARRAYSIZE(path));
  if (!n || n >= ARRAYSIZE(path))
    throw std::runtime_error("Executable path too long");
  return {path, n};
}
fs::path known(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  winrt::check_hresult(SHGetKnownFolderPath(id, 0, nullptr, &p));
  fs::path path(p);
  CoTaskMemFree(p);
  return path;
}
void loadSettings() {
  cfg.url = setting(L"Relay");
  PCREDENTIALW c{};
  if (CredReadW(CredKey, CRED_TYPE_GENERIC, 0, &c)) {
    cfg.token.assign((wchar_t *)c->CredentialBlob, c->CredentialBlobSize / 2);
    CredFree(c);
  }
}
void addIcon() {
  icon.hWnd = mainWindow;
  icon.uID = 1;
  icon.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
  icon.uCallbackMessage = WM_APP + 10;
  icon.hIcon = static_cast<HICON>(LoadImageW(
      GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_SHARE), IMAGE_ICON,
      GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
  wcscpy_s(icon.szTip, AppName);
  Shell_NotifyIconW(NIM_ADD, &icon);
}
void menu() {
  HMENU m = CreatePopupMenu();
  auto item = [&](UINT id, const wchar_t *label, bool on = false) {
    AppendMenuW(m, MF_STRING | (on ? MF_CHECKED : 0), id, label);
  };
  item(Sync, L"Sync now");
  SetMenuDefaultItem(m, Sync, FALSE);
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  item(Send, L"Send clipboard\tCtrl+Alt+Shift+S");
  item(Receive, L"Receive clipboard\tCtrl+Alt+Shift+R");
  item(Files, L"Send files...");
  item(Folder, L"Open received files folder");
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  item(AutoSend, L"Automatically send clipboard", autoSend);
  item(AutoReceive, L"Automatically receive clipboard", autoReceive);
  item(AutoFiles, L"Automatically download files", autoFiles);
  item(Startup, L"Start with Windows", !regRead(RunKey, AppName).empty());
  item(Explorer, L"Show Send in File Explorer",
       !regRead(ShellKey, nullptr).empty());
  AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
  item(Options, L"Settings...");
  item(Quit, L"Exit");
  POINT p;
  GetCursorPos(&p);
  SetForegroundWindow(mainWindow);
  auto cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0,
                            mainWindow, nullptr);
  DestroyMenu(m);
  if (cmd)
    PostMessageW(mainWindow, WM_COMMAND, cmd, 0);
  PostMessageW(mainWindow, WM_NULL, 0, 0);
}
INT_PTR CALLBACK dialog(HWND h, UINT msg, WPARAM w, LPARAM) {
  if (msg == WM_INITDIALOG) {
    auto s = settings();
    SetDlgItemTextW(h, 1001, s.url.c_str());
    SetDlgItemTextW(h, 1002, s.token.c_str());
    return TRUE;
  }
  if (msg == WM_COMMAND && LOWORD(w) == IDCANCEL) {
    EndDialog(h, 0);
    return TRUE;
  }
  if (msg == WM_COMMAND && LOWORD(w) == IDOK) {
    wchar_t url[1024], token[1024];
    GetDlgItemTextW(h, 1001, url, 1024);
    GetDlgItemTextW(h, 1002, token, 1024);
    try {
      configure({url, token});
      EndDialog(h, 1);
    } catch (...) {
      MessageBoxW(
          h,
          L"Enter an HTTPS relay origin and a device token with at least 32 "
          L"characters. Windows must be able to save the credential.",
          AppName, MB_ICONERROR);
    }
    return TRUE;
  }
  return FALSE;
}
void pickFiles() {
  ComPtr<IFileOpenDialog> d;
  winrt::check_hresult(CoCreateInstance(
      CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&d)));
  DWORD flags;
  winrt::check_hresult(d->GetOptions(&flags));
  winrt::check_hresult(d->SetOptions(flags | FOS_ALLOWMULTISELECT |
                                     FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST));
  auto hr = d->Show(mainWindow);
  if (hr == HRESULT_FROM_WIN32(ERROR_CANCELLED))
    return;
  winrt::check_hresult(hr);
  ComPtr<IShellItemArray> items;
  winrt::check_hresult(d->GetResults(&items));
  DWORD count;
  winrt::check_hresult(items->GetCount(&count));
  std::vector<fs::path> files;
  for (DWORD i = 0; i < count; ++i) {
    ComPtr<IShellItem> it;
    winrt::check_hresult(items->GetItemAt(i, &it));
    PWSTR p = nullptr;
    winrt::check_hresult(it->GetDisplayName(SIGDN_FILESYSPATH, &p));
    files.emplace_back(p);
    CoTaskMemFree(p);
  }
  uploadPaths(std::move(files));
}
void command(UINT id) {
  switch (id) {
  case Sync:
    if (settings().url.empty() || settings().token.empty())
      command(Options);
    else
      requestSync();
    break;
  case Send:
    sendClipboard(true);
    break;
  case Receive:
    fetchClipboard(true);
    break;
  case Files:
    pickFiles();
    break;
  case Folder: {
    auto p = receivedFolder();
    fs::create_directories(p);
    ShellExecuteW(mainWindow, L"open", p.c_str(), nullptr, nullptr,
                  SW_SHOWNORMAL);
    break;
  }
  case Options:
    if (DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101),
                        mainWindow, dialog, 0) == 1)
      startEvents();
    break;
  case AutoSend:
    autoSend = !autoSend;
    save(L"AutoSend", autoSend ? L"1" : L"0");
    break;
  case AutoReceive:
    autoReceive = !autoReceive;
    save(L"AutoReceive", autoReceive ? L"1" : L"0");
    startEvents();
    break;
  case AutoFiles:
    autoFiles = !autoFiles;
    save(L"AutoFiles", autoFiles ? L"1" : L"0");
    startEvents();
    break;
  case Startup:
    if (regRead(RunKey, AppName).empty())
      regWrite(RunKey, AppName, L"\"" + executable() + L"\"");
    else
      RegDeleteKeyValueW(HKEY_CURRENT_USER, RunKey, AppName);
    break;
  case Explorer:
    if (regRead(ShellKey, nullptr).empty()) {
      regWrite(ShellKey, nullptr, L"Send with iOS Windows Share");
      regWrite(ShellKey, L"MultiSelectModel", L"Document");
      regWrite((wstring(ShellKey) + L"\\command").c_str(), nullptr,
               L"\"" + executable() + L"\" --send \"%1\"");
    } else
      RegDeleteTreeW(HKEY_CURRENT_USER, ShellKey);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    break;
  case Quit:
    DestroyWindow(mainWindow);
    break;
  }
}
void tryApply() {
  if (!waiting)
    return;
  if (applyClipboard(*waiting) || ++tries >= 12) {
    waiting.reset();
    KillTimer(mainWindow, 2);
  } else
    SetTimer(mainWindow, 2, 50, nullptr);
}
LRESULT CALLBACK windowProc(HWND h, UINT msg, WPARAM w, LPARAM l) {
  try {
    if (taskbarCreated && msg == taskbarCreated) {
      addIcon();
      return 0;
    }
    switch (msg) {
    case WM_APP + 10:
      if (l == WM_RBUTTONUP || l == WM_CONTEXTMENU)
        menu();
      else if (l == WM_LBUTTONDOWN)
        doubleClicked = false;
      else if (l == WM_LBUTTONUP && !doubleClicked)
        // Wait to see whether this becomes a double-click.
        SetTimer(h, 4, GetDoubleClickTime(), nullptr);
      else if (l == WM_LBUTTONDBLCLK) {
        KillTimer(h, 4);
        doubleClicked = true;
        command(Options);
      }
      return 0;
    case WM_COMMAND:
      command(LOWORD(w));
      return 0;
    case WM_HOTKEY:
      command((UINT)w);
      return 0;
    case WM_CLIPBOARDUPDATE:
      noteClipboardChange();
      if (autoSend && GetClipboardOwner() != h &&
          appliedSequence != GetClipboardSequenceNumber())
        SetTimer(h, 3, 125, nullptr);
      return 0;
    case WM_TIMER:
      if (w == 4) {
        KillTimer(h, 4);
        command(Sync);
      } else if (w == 3) {
        KillTimer(h, 3);
        if (autoSend)
          sendClipboard(false);
      } else if (w == 2)
        tryApply();
      return 0;
    case ApplyClip: {
      std::unique_ptr<Clip> next((Clip *)l);
      if (next->ticket != newestClip || next->generation != generation)
        return 0;
      waiting = std::move(next);
      tries = 0;
      tryApply();
      return 0;
    }
    case WM_RENDERFORMAT:
      renderImage(h, (UINT)w);
      return 0;
    case WM_RENDERALLFORMATS:
      if (OpenClipboard(h)) {
        try {
          if (GetClipboardOwner() == h) {
            renderImage(h, pngFormat());
            renderImage(h, CF_DIBV5);
          }
        } catch (...) {
          CloseClipboard();
          throw;
        }
        CloseClipboard();
      }
      return 0;
    case WM_DESTROYCLIPBOARD:
      discardImage();
      return 0;
    case WM_POWERBROADCAST:
      if (w == PBT_APMRESUMEAUTOMATIC)
        startEvents();
      return TRUE;
    case SyncReady:
      if (w == generation)
        runSync();
      return 0;
    case SyncAgain:
      requestSync();
      return 0;
    case Refresh:
      startEvents();
      return 0;
    case Notice: {
      std::unique_ptr<wstring> s((wstring *)l);
      auto n = icon;
      n.uFlags = NIF_INFO;
      wcscpy_s(n.szInfoTitle, AppName);
      wcsncpy_s(n.szInfo, s->c_str(), _TRUNCATE);
      n.dwInfoFlags = NIIF_INFO;
      Shell_NotifyIconW(NIM_MODIFY, &n);
      return 0;
    }
    case WM_COPYDATA: {
      auto d = (COPYDATASTRUCT *)l;
      if (d && d->dwData == 1 && d->cbData >= 4 && d->cbData <= 65536 &&
          d->cbData % 2 == 0 &&
          ((wchar_t *)d->lpData)[d->cbData / 2 - 1] == 0) {
        fs::path p((wchar_t *)d->lpData);
        if (p.is_absolute()) {
          uploadPaths({p});
          return TRUE;
        }
      }
      return FALSE;
    }
    case WM_DESTROY:
      ++generation;
      RemoveClipboardFormatListener(h);
      Shell_NotifyIconW(NIM_DELETE, &icon);
      PostQuitMessage(0);
      return 0;
    }
  } catch (...) {
    notify(L"The operation could not finish. Check the clipboard format, relay "
           L"settings, or destination folder.");
    return 0;
  }
  return DefWindowProcW(h, msg, w, l);
}
} // namespace
Settings settings() {
  std::lock_guard lock(cfgMutex);
  return cfg;
}
void configure(Settings s) {
  if (!validURL(s.url) || s.token.size() < 32 || s.token.size() > 1000 ||
      s.token.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRS"
                                L"TUVWXYZ0123456789-._~+/=") != wstring::npos)
    throw std::runtime_error("Invalid settings");
  CREDENTIALW c{};
  c.Type = CRED_TYPE_GENERIC;
  c.TargetName = (LPWSTR)CredKey;
  c.Persist = CRED_PERSIST_LOCAL_MACHINE;
  c.CredentialBlob = (BYTE *)s.token.data();
  c.CredentialBlobSize = (DWORD)(s.token.size() * 2);
  if (!CredWriteW(&c, 0))
    throw std::runtime_error("Credential storage failed");
  save(L"Relay", s.url);
  std::lock_guard lock(cfgMutex);
  cfg = std::move(s);
}
wstring setting(const wchar_t *key) { return regRead(RegKey, key); }
void save(const wchar_t *key, const wstring &val) {
  regWrite(RegKey, key, val);
}
fs::path receivedFolder() { return known(FOLDERID_Downloads) / AppName; }
fs::path stateFolder() {
  return known(FOLDERID_LocalAppData) / L"iOSWindowsShare";
}
wstring wide(const string &s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                              (int)s.size(), nullptr, 0);
  if (!n)
    throw std::runtime_error("Invalid UTF-8");
  wstring out(n, 0);
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(),
                      out.data(), n);
  return out;
}
string utf8(const wstring &s) {
  if (s.empty())
    return {};
  int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(),
                              (int)s.size(), nullptr, 0, nullptr, nullptr);
  if (!n)
    throw std::runtime_error("Invalid UTF-16");
  string out(n, 0);
  WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, s.data(), (int)s.size(),
                      out.data(), n, nullptr, nullptr);
  return out;
}
void notify(const wstring &s) {
  auto p = std::make_unique<wstring>(s);
  if (mainWindow && PostMessageW(mainWindow, Notice, 0, (LPARAM)p.get()))
    p.release();
}
void Queue::start() {
  std::thread([this] {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    for (;;) {
      std::function<void()> task;
      {
        std::unique_lock lock(m);
        if (!ready.wait_for(lock, std::chrono::seconds(30),
                            [&] { return !tasks.empty(); })) {
          running = false;
          winrt::uninit_apartment();
          return;
        }
        task = std::move(tasks.front());
        tasks.pop_front();
      }
      try {
        task();
      } catch (...) {
        notify(L"Transfer failed. Check the relay connection, size limits, and "
               L"device token.");
      }
    }
  }).detach();
}
bool Queue::add(std::function<void()> task, bool latest) {
  std::lock_guard lock(m);
  if (latest)
    tasks.clear();
  if (tasks.size() >= 64)
    return false;
  if (!running) {
    start();
    running = true;
  }
  tasks.emplace_back(std::move(task));
  ready.notify_one();
  return true;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
  try {
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc == 3 && wstring(argv[1]) == L"--configure") {
      char buf[1024]{};
      if (!fgets(buf, sizeof buf, stdin))
        return 2;
      string token(buf);
      token.erase(token.find_last_not_of("\r\n") + 1);
      configure({argv[2], wide(token)});
      SecureZeroMemory(buf, sizeof buf);
      return 0;
    }
    std::vector<fs::path> initial;
    if (argc >= 3 && wstring(argv[1]) == L"--send")
      for (int i = 2; i < argc; ++i)
        initial.push_back(fs::absolute(argv[i]));
    LocalFree(argv);
    HANDLE mutex =
        CreateMutexW(nullptr, TRUE, L"Local\\iOSWindowsShare.Tray.1");
    if (!mutex)
      return 1;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
      HWND other{};
      for (int i = 0; i < 30 && !other; ++i) {
        other = FindWindowW(ClassName, nullptr);
        if (!other)
          Sleep(100);
      }
      if (!other)
        return 2;
      for (auto &p : initial) {
        auto file = p.wstring();
        COPYDATASTRUCT d{1, (DWORD)((file.size() + 1) * 2), file.data()};
        DWORD_PTR done = 0;
        if (!SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&d,
                                 SMTO_ABORTIFHUNG, 3000, &done) ||
            !done)
          return 2;
      }
      return 0;
    }
    loadSettings();
    autoSend = setting(L"AutoSend") == L"1";
    autoReceive = setting(L"AutoReceive") != L"0";
    autoFiles = setting(L"AutoFiles") != L"0";
    WNDCLASSW wc{};
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_SHARE));
    wc.lpszClassName = ClassName;
    wc.lpfnWndProc = windowProc;
    if (!RegisterClassW(&wc))
      return 1;
    mainWindow =
        CreateWindowExW(WS_EX_TOOLWINDOW, ClassName, AppName, WS_OVERLAPPED, 0,
                        0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!mainWindow)
      return 1;
    taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    addIcon();
    AddClipboardFormatListener(mainWindow);
    noteClipboardChange();
    auto mods = MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT;
    bool sendKey = !!RegisterHotKey(mainWindow, Send, mods, 'S');
    bool receiveKey = !!RegisterHotKey(mainWindow, Receive, mods, 'R');
    if (!sendKey || !receiveKey)
      notify(L"A clipboard hotkey is already in use. Use the tray menu for "
             L"that action.");
    startEvents();
    if (!initial.empty())
      uploadPaths(std::move(initial));
    if (cfg.url.empty())
      PostMessageW(mainWindow, WM_COMMAND, Options, 0);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }
    ExitProcess(0);
  } catch (...) {
    return 1;
  }
}
