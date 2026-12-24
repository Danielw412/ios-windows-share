#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shellapi.h>
#include <shlobj.h>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <wincodec.h>
#include <wincred.h>
#include <winhttp.h>
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <wrl/client.h>

namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
using Microsoft::WRL::ComPtr;
using std::string;
using std::wstring;
constexpr size_t MaxClip = 64u << 20;
constexpr UINT ApplyClip = WM_APP + 1, Notice = WM_APP + 2,
               Refresh = WM_APP + 3, SyncReady = WM_APP + 4,
               SyncAgain = WM_APP + 5;
extern HWND mainWindow;
extern std::atomic<unsigned> generation;
extern std::atomic<bool> autoReceive, autoSend, autoFiles;
struct Settings {
  wstring url, token;
};
Settings settings();
void configure(Settings s);
bool validURL(const wstring &url);
wstring setting(const wchar_t *key);
void save(const wchar_t *key, const wstring &value);
fs::path receivedFolder();
fs::path stateFolder();
wstring wide(const string &s);
string utf8(const wstring &s);
void notify(const wstring &s);
void startEvents();
std::optional<wstring> automaticWriteCondition();
void fetchClipboard(bool manual, bool announce = false);
void uploadPaths(std::vector<fs::path> paths, uint64_t copy = 0);

// Clicking the tray icon asks the relay for a fresh snapshot, then acts on
// whichever unsynced event happened last. Events are numbered in the order this
// PC saw them; 0 means there is nothing to sync.
struct SyncPlan {
  bool send, clipboard, files;
};
SyncPlan planSync(uint64_t local, uint64_t clipboard, uint64_t files);
void requestSync();
void runSync();
uint64_t nextEvent();
void noteClipboardChange();
uint64_t unsentCopy();
bool sendingCopy();
void endSend(uint64_t copy, bool sent);

class Queue {
  std::mutex m;
  std::condition_variable ready;
  std::deque<std::function<void()>> tasks;

  bool running = false;
  void start();

public:
  bool add(std::function<void()> task, bool latest = false);
};
extern Queue clipboardWork, clipboardSends, downloads, uploads;

struct Clip {
  wstring type, revision;
  Bytes bytes;
  DWORD sequence{};
  unsigned generation{};
  bool manual{}, announce{};
  uint64_t ticket{};
};
void sendClipboard(bool manual, bool sync = false);
bool applyClipboard(Clip &c);
void renderImage(HWND window, UINT format);
void discardImage();
UINT pngFormat();
extern DWORD appliedSequence;
extern std::atomic<uint64_t> newestClip;
Bytes encodeDib(const void *data, size_t length);
HGLOBAL decodeDib(const Bytes &png);

struct HandleCloser {
  void operator()(void *h) const {
    if (h)
      WinHttpCloseHandle(h);
  }
};
using HttpHandle = std::unique_ptr<void, HandleCloser>;
class Request {
  HttpHandle handle;

public:
  Request(const Settings &cfg, const wchar_t *method, const wstring &path,
          bool events = false);
  void begin(const wstring &headers, DWORD length);
  void write(const void *data, DWORD size);
  DWORD response();
  DWORD read(void *data, DWORD capacity);
  DWORD available();
  Bytes body(size_t max);
  wstring header(DWORD query);
};
