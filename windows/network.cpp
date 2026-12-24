#include "client.hpp"
#include <unordered_set>
std::atomic<uint64_t> newestClip{0};
using namespace winrt::Windows::Data::Json;
namespace {
std::mutex revisionMutex;
unsigned observedGeneration{};
std::optional<wstring> observedRevision;
struct RemoteFile {
  wstring id, name;
  uint64_t size;
  int64_t expires;
  uint64_t event;
};
// Guarded by revisionMutex, like the revision above.
uint64_t remoteClipEvent{}; // 0 unless the iPhone sent the relay clipboard
std::vector<RemoteFile> remoteFiles;
void require(BOOL ok) {
  if (!ok)
    throw std::runtime_error("Network request failed");
}
wstring field(const JsonObject &obj, const wchar_t *name) {
  return wstring(obj.GetNamedString(name));
}
bool validID(const wstring &id) {
  return id.size() == 32 &&
         id.find_first_not_of(L"0123456789abcdef") == wstring::npos;
}
wstring escape(const wstring &name) {
  static constexpr wchar_t hex[] = L"0123456789ABCDEF";
  wstring result;
  for (unsigned char c : utf8(name)) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~')
      result += c;
    else {
      result += L'%';
      result += hex[c >> 4];
      result += hex[c & 15];
    }
  }
  return result;
}
void deliver(std::unique_ptr<Clip> c) {
  if (PostMessageW(mainWindow, ApplyClip, 0, (LPARAM)c.get()))
    c.release();
}
void getClip(Clip c) {
  if (!c.manual &&
      (!autoReceive || c.sequence != GetClipboardSequenceNumber() ||
       c.generation != generation))
    return;
  Request req(settings(), L"GET", L"/clipboard");
  req.begin(c.revision.empty() ? L"" : L"If-Match: \"" + c.revision + L"\"\r\n",
            0);
  DWORD status = req.response();
  if (status == 204) {
    if (c.manual)
      notify(L"The relay clipboard is empty.");
    return;
  }
  if (status == 412)
    return;
  if (status != 200)
    throw std::runtime_error("Clipboard download failed");
  c.revision = req.header(WINHTTP_QUERY_ETAG);
  if (c.revision.size() == 34)
    c.revision = c.revision.substr(1, 32);
  if (!validID(c.revision))
    throw std::runtime_error("Invalid revision");
  c.type = req.header(WINHTTP_QUERY_CONTENT_TYPE);
  if (c.type != L"text/plain" && c.type != L"image/png")
    throw std::runtime_error("Unsupported clipboard type");
  c.bytes = req.body(MaxClip);
  deliver(std::make_unique<Clip>(std::move(c)));
}

bool safeName(const wstring &name) {
  if (name.empty() || name.size() > 180 || name.back() == L'.' ||
      name.back() == L' ' ||
      name.find_first_of(L"\\/:*?\"<>|") != wstring::npos)
    return false;
  for (auto c : name)
    if (c < 32)
      return false;
  auto stem = name.substr(0, name.find(L'.'));
  while (!stem.empty() && stem.back() == L' ')
    stem.pop_back();
  for (auto &c : stem)
    c = (wchar_t)towupper(c);
  for (auto reserved : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"})
    if (stem == reserved)
      return false;
  return !(stem.size() == 4 &&
           (stem.starts_with(L"COM") || stem.starts_with(L"LPT")) &&
           wstring(L"0123456789¹²³").find(stem[3]) != wstring::npos);
}

fs::path ledgerFolder() { return stateFolder() / L"received"; }
// Files requested by a sync click continue across reconnects and do not depend
// on the automatic download setting.
void download(const RemoteFile &f, unsigned gen, bool manual) {
  auto stopped = [&] { return !manual && (gen != generation || !autoFiles); };
  if (stopped())
    return;
  auto ledger = ledgerFolder();
  fs::create_directories(ledger);
  auto marker = ledger / f.id;
  if (fs::exists(marker))
    return;
  auto dir = receivedFolder() / f.id;
  fs::create_directories(dir);
  auto target = dir / f.name;
  // Stage next to the destination so the final rename stays on one volume.
  auto staging = receivedFolder() / L".partial";
  fs::create_directories(staging);
  auto part = staging / f.id;
  if (!fs::exists(target)) {
    uint64_t offset = fs::exists(part) ? fs::file_size(part) : 0;
    if (offset > f.size) {
      fs::resize_file(part, 0);
      offset = 0;
    }
    if (!fs::exists(part) || offset < f.size) {
      Request req(settings(), L"GET",
                  L"/files/" + f.id + L"/" + escape(f.name));
      req.begin(offset ? L"Range: bytes=" + std::to_wstring(offset) + L"-\r\n"
                       : L"",
                0);
      auto status = req.response();
      if (status == 404)
        return;
      if (status != 200 && !(offset && status == 206))
        throw std::runtime_error("File download failed");
      if (status == 200)
        offset = 0;
      if (status == 206 && req.header(WINHTTP_QUERY_CONTENT_RANGE) !=
                               L"bytes " + std::to_wstring(offset) + L"-" +
                                   std::to_wstring(f.size - 1) + L"/" +
                                   std::to_wstring(f.size))
        throw std::runtime_error("Invalid range");
      std::ofstream out(part, std::ios::binary |
                                  (offset ? std::ios::app : std::ios::trunc));
      out.exceptions(std::ios::badbit | std::ios::failbit);
      unsigned char buf[64 * 1024];
      while (auto n = req.read(buf, sizeof buf)) {
        if (stopped())
          return;
        if (n > f.size - offset)
          throw std::runtime_error("File size changed");
        out.write((const char *)buf, n);
        offset += n;
      }
      out.close();
      if (offset != f.size)
        throw std::runtime_error("Incomplete file");
    }
    if (!MoveFileExW(part.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
      throw std::runtime_error("Could not publish file");
  }
  if (fs::file_size(target) != f.size)
    throw std::runtime_error("Destination already contains a different file");
  std::ofstream out(marker);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out << f.expires;
  out.close();
  notify(L"Received " + f.name);
}
void pruneUnlisted(const std::vector<RemoteFile> &files) {
  std::unordered_set<wstring> listed;
  for (const auto &f : files)
    listed.insert(f.id);
  for (const auto &dir :
       {ledgerFolder(), receivedFolder() / L".partial"}) {
    if (!fs::exists(dir))
      continue;
    for (const auto &entry : fs::directory_iterator(dir)) {
      auto id = entry.path().filename().wstring();
      if (validID(id) && !listed.contains(id) && entry.is_regular_file())
        fs::remove(entry.path());
    }
  }
}
void downloadFiles(std::vector<RemoteFile> files, unsigned gen, bool manual) {
  downloads.add(
      [files = std::move(files), gen, manual] {
        if (!manual && (gen != generation || !autoFiles))
          return;
        pruneUnlisted(files);
        bool failed = false;
        for (const auto &f : files) {
          try {
            download(f, gen, manual);
          } catch (...) {
            failed = true;
          }
        }
        if (failed && manual)
          notify(L"A file transfer was interrupted. Click the tray icon to try "
                 L"again.");
        else if (failed && gen == generation && autoFiles) {
          notify(L"A file transfer was interrupted. Retrying in 15 seconds.");
          Sleep(15000);
          if (gen == generation && autoFiles)
            PostMessageW(mainWindow, Refresh, 0, 0);
        }
      },
      true);
}
void onState(const string &json, unsigned gen, bool sync) {
  if (gen != generation)
    return;
  auto state = JsonObject::Parse(wide(json));
  auto self = field(state, L"device");
  if (gen != generation)
    return;
  uint64_t ticket =
      state.HasKey(L"clipboard") ? ++newestClip : newestClip.load();
  if (state.HasKey(L"clipboard")) {
    std::lock_guard lock(revisionMutex);
    if (gen != generation)
      return;
    wstring revision;
    bool fromPhone = false;
    if (state.GetNamedValue(L"clipboard").ValueType() ==
        JsonValueType::Object) {
      auto item = state.GetNamedObject(L"clipboard");
      revision = field(item, L"revision");
      fromPhone = field(item, L"source") != self && validID(revision);
    }
    if (!fromPhone)
      remoteClipEvent = 0;
    else if (!remoteClipEvent || observedRevision != revision)
      remoteClipEvent = nextEvent();
    observedGeneration = gen;
    observedRevision = revision;
  }
  // A sync click decides for itself whether to receive the clipboard.
  if (autoReceive && !sync && state.HasKey(L"clipboard") &&
      state.GetNamedValue(L"clipboard").ValueType() == JsonValueType::Object) {
    auto item = state.GetNamedObject(L"clipboard");
    Clip c;
    c.revision = field(item, L"revision");
    c.type = field(item, L"type");
    c.sequence = GetClipboardSequenceNumber();
    c.generation = gen;
    c.ticket = ticket;
    if (field(item, L"source") != self && validID(c.revision) &&
        setting(L"LastClipboard") != c.revision) {
      if (item.HasKey(L"text")) {
        auto s = utf8(field(item, L"text"));
        c.bytes.assign(s.begin(), s.end());
        deliver(std::make_unique<Clip>(std::move(c)));
      } else
        clipboardWork.add(
            [c = std::move(c)] {
              try {
                getClip(c);
              } catch (...) {
                Sleep(5000);
                if (c.generation == generation && c.ticket == newestClip &&
                    autoReceive)
                  PostMessageW(mainWindow, Refresh, 0, 0);
              }
            },
            true);
    }
  }
  if (state.HasKey(L"files")) {
    std::vector<RemoteFile> files;
    for (auto v : state.GetNamedArray(L"files")) {
      auto o = v.GetObject();
      RemoteFile f{field(o, L"id"), field(o, L"name"),
                   (uint64_t)o.GetNamedNumber(L"size"),
                   (int64_t)o.GetNamedNumber(L"expires"), 0};
      if (validID(f.id) && safeName(f.name))
        files.push_back(std::move(f));
    }
    {
      std::lock_guard lock(revisionMutex);
      if (gen != generation)
        return;
      for (auto &f : files) {
        auto known = std::find_if(remoteFiles.begin(), remoteFiles.end(),
                                  [&](const auto &r) { return r.id == f.id; });
        f.event = known == remoteFiles.end() ? nextEvent() : known->event;
      }
      remoteFiles = files;
    }
    if (autoFiles)
      downloadFiles(std::move(files), gen, false);
  }
  if (sync)
    PostMessageW(mainWindow, SyncReady, gen, 0);
}
void stream(unsigned gen, bool sync) {
  winrt::init_apartment(winrt::apartment_type::multi_threaded);
  unsigned delay = 1;
  while (gen == generation) {
    try {
      auto cfg = settings();
      if (cfg.token.empty() || cfg.url.empty())
        return;
      Request req(cfg, L"GET", L"/events", true);
      req.begin(L"Accept: text/event-stream\r\n", 0);
      DWORD status = req.response();
      if (status == 401) {
        notify(L"The relay rejected this device token. Open Settings to update "
               L"it.");
        return;
      }
      if (status != 200)
        throw std::runtime_error("Connection failed");
      char buf[8192];
      string line, data;
      while (gen == generation) {
        // A synchronous WinHTTP read can wait for the whole buffer across
        // HTTP chunks. Ask for the available bytes so tiny SSE events arrive immediately.
        DWORD available=req.available();
        if(!available)break;
        auto n = req.read(buf,std::min<DWORD>(available,sizeof buf));
        if (!n)
          break;
        for (DWORD i = 0; i < n; ++i) {
          if (buf[i] != '\n') {
            if (line.size() >= 8u << 20)
              throw std::runtime_error("Event too large");
            line += buf[i];
            continue;
          }
          if (!line.empty() && line.back() == '\r')
            line.pop_back();
          if (line.empty() && !data.empty()) {
            onState(data, gen, sync);
            sync = false;
            data.clear();
            delay = 1;
          } else if (line.rfind("data: ", 0) == 0)
            data = line.substr(6);
          line.clear();
        }
      }
    } catch (...) {
    }
    if (sync && gen == generation)
      notify(L"Could not reach the relay. Check that Tailscale is connected.");
    sync = false;
    for (unsigned i = 0; i < delay && gen == generation; ++i)
      Sleep(1000);
    delay = std::min(60u, delay * 2);
  }
}
} // namespace

bool validURL(const wstring &url) {
  URL_COMPONENTS u{sizeof u};
  u.dwHostNameLength = u.dwUrlPathLength = u.dwExtraInfoLength =
      u.dwUserNameLength = u.dwPasswordLength = (DWORD)-1;
  if (!WinHttpCrackUrl(url.c_str(), 0, 0, &u))
    return false;
  return u.nScheme == INTERNET_SCHEME_HTTPS && u.dwHostNameLength &&
         !u.dwUserNameLength && !u.dwPasswordLength && !u.dwExtraInfoLength &&
         (u.dwUrlPathLength == 0 ||
          (u.dwUrlPathLength == 1 && *u.lpszUrlPath == L'/'));
}
Request::Request(const Settings &cfg, const wchar_t *method,
                 const wstring &path, bool events) {
  if (!validURL(cfg.url) || cfg.token.empty())
    throw std::runtime_error("Configure the relay first");
  URL_COMPONENTS u{sizeof u};
  u.dwHostNameLength = (DWORD)-1;
  require(WinHttpCrackUrl(cfg.url.c_str(), 0, 0, &u));
  // Each transfer worker reuses its connection for its lifetime. The SSE stream
  // runs on its own thread and can wait independently of uploads and downloads.
  thread_local HttpHandle session, connection;
  thread_local wstring connectedOrigin;
  if (!session)
    session.reset(WinHttpOpen(L"iOS Windows Share/1",
                              WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr,
                              0));
  require(!!session);
  WinHttpSetTimeouts(session.get(), 10000, 10000, 90000,
                     events ? 40000 : 90000);
  if (!connection || connectedOrigin != cfg.url) {
    connection.reset(WinHttpConnect(
        session.get(), wstring(u.lpszHostName, u.dwHostNameLength).c_str(),
        u.nPort, 0));
    require(!!connection);
    connectedOrigin = cfg.url;
  }
  handle.reset(WinHttpOpenRequest(
      connection.get(), method, path.c_str(), nullptr, nullptr, nullptr,
      WINHTTP_FLAG_SECURE | WINHTTP_FLAG_ESCAPE_DISABLE));
  require(!!handle);
  DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
  require(WinHttpSetOption(handle.get(), WINHTTP_OPTION_REDIRECT_POLICY,
                           &policy, sizeof policy));
  auto auth = L"Authorization: Bearer " + cfg.token + L"\r\n";
  require(WinHttpAddRequestHeaders(handle.get(), auth.c_str(), (DWORD)-1,
                                   WINHTTP_ADDREQ_FLAG_ADD));
}
void Request::begin(const wstring &headers, DWORD length) {
  require(WinHttpSendRequest(handle.get(),
                             headers.empty() ? nullptr : headers.c_str(),
                             (DWORD)headers.size(), nullptr, 0, length, 0));
}
void Request::write(const void *p, DWORD size) {
  while (size) {
    DWORD n = 0;
    require(WinHttpWriteData(handle.get(), p, size, &n) && n);
    p = (const char *)p + n;
    size -= n;
  }
}
DWORD Request::response() {
  require(WinHttpReceiveResponse(handle.get(), nullptr));
  DWORD code = 0, n = sizeof code;
  require(WinHttpQueryHeaders(
      handle.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
      nullptr, &code, &n, nullptr));
  return code;
}
DWORD Request::available() {
  DWORD n=0;
  require(WinHttpQueryDataAvailable(handle.get(),&n));
  return n;
}
DWORD Request::read(void *data, DWORD capacity) {
  DWORD n = 0;
  require(WinHttpReadData(handle.get(), data, capacity, &n));
  return n;
}
wstring Request::header(DWORD query) {
  DWORD n = 0;
  WinHttpQueryHeaders(handle.get(), query, nullptr, nullptr, &n, nullptr);
  if (!n)
    return {};
  wstring b(n / sizeof(wchar_t), 0);
  require(
      WinHttpQueryHeaders(handle.get(), query, nullptr, b.data(), &n, nullptr));
  b.resize(n / sizeof(wchar_t));
  return b;
}
Bytes Request::body(size_t max) {
  Bytes b;
  unsigned char chunk[16384];
  while (auto n = read(chunk, sizeof chunk)) {
    if (n > max - b.size())
      throw std::runtime_error("Clipboard too large");
    b.insert(b.end(), chunk, chunk + n);
  }
  return b;
}

std::optional<wstring> automaticWriteCondition() {
  std::lock_guard lock(revisionMutex);
  if (observedGeneration != generation || !observedRevision)
    return {};
  if (observedRevision->empty())
    return L"If-None-Match: *\r\n";
  return L"If-Match: \"" + *observedRevision + L"\"\r\n";
}
void startEvents() {
  auto gen = ++generation;
  std::thread(stream, gen, false).detach();
}
uint64_t nextEvent() {
  static std::atomic<uint64_t> last{0};
  return ++last;
}
SyncPlan planSync(uint64_t local, uint64_t clipboard, uint64_t files) {
  if (local > clipboard && local > files)
    return {true, false, false};
  // Never replace a copy that is newer than the iPhone's clipboard.
  return {false, clipboard > local, files > 0};
}
void requestSync() {
  // A new stream starts with a full snapshot, so the decision never relies on a
  // connection that dropped without this PC noticing.
  auto gen = ++generation;
  std::thread(stream, gen, true).detach();
}
void runSync() {
  uint64_t clipboard = 0, newestFile = 0;
  std::vector<RemoteFile> files;
  {
    std::lock_guard lock(revisionMutex);
    if (remoteClipEvent && setting(L"LastClipboard") != observedRevision)
      clipboard = remoteClipEvent;
    files = remoteFiles;
  }
  for (const auto &f : files)
    if (!fs::exists(ledgerFolder() / f.id))
      newestFile = std::max(newestFile, f.event);
  // Automatic downloads are already under way and need no decision.
  auto plan = planSync(unsentCopy(), clipboard, autoFiles ? 0 : newestFile);
  if (plan.send)
    sendClipboard(true, true);
  if (plan.clipboard)
    fetchClipboard(true, true);
  if (plan.files)
    downloadFiles(std::move(files), generation, true);
  if (plan.send || plan.clipboard)
    return;
  if (newestFile)
    notify(L"Receiving files...");
  else if (sendingCopy())
    notify(L"Still sending the last copied item.");
  else
    notify(L"Everything is up to date.");
}
void fetchClipboard(bool manual, bool announce) {
  Clip c;
  c.sequence = GetClipboardSequenceNumber();
  c.generation = generation;
  c.manual = manual;
  c.announce = announce;
  c.ticket = ++newestClip;
  clipboardWork.add([c] { getClip(c); }, true);
}
void uploadPaths(std::vector<fs::path> paths, uint64_t copy) {
  if (!uploads.add([paths = std::move(paths), copy] {
        bool allSent = true;
        for (const auto &p : paths) {
          try {
            auto size = fs::file_size(p);
            std::ifstream in(p, std::ios::binary);
            if (!in)
              throw std::runtime_error("Open failed");
            Request req(settings(), L"POST",
                        L"/files?name=" + escape(p.filename().wstring()));
            wstring headers = L"Content-Type: application/octet-stream\r\n";
            if (size >= MAXDWORD)
              headers += L"Content-Length: " + std::to_wstring(size) + L"\r\n";
            req.begin(headers, size >= MAXDWORD
                                   ? WINHTTP_IGNORE_REQUEST_TOTAL_LENGTH
                                   : (DWORD)size);
            char buf[65536];
            uint64_t sent = 0;
            while (sent < size) {
              in.read(buf, std::min<uint64_t>(sizeof buf, size - sent));
              auto n = in.gcount();
              if (n <= 0)
                throw std::runtime_error("File changed");
              req.write(buf, (DWORD)n);
              sent += n;
            }
            if (req.response() != 201)
              throw std::runtime_error("Upload rejected");
            notify(L"Sent " + p.filename().wstring());
          } catch (...) {
            allSent = false;
            notify(L"Could not send " + p.filename().wstring() +
                   L". Check the connection and relay limits.");
          }
        }
        endSend(copy, allSent);
      })) {
    endSend(copy, false);
    notify(L"The file upload queue is full.");
  }
}
