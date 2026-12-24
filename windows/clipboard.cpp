#include "client.hpp"
#include <limits>

namespace {
Bytes pendingPNG;
std::mutex copyMutex;
uint64_t copied{}, sending{}; // event numbers of the unsent and in-flight copy
DWORD sentSequence{};
uint64_t beginSend(DWORD sequence) {
  std::lock_guard lock(copyMutex);
  sentSequence = sequence;
  return sending = copied;
}
struct SendResult {
  uint64_t copy;
  bool sent = false;
  ~SendResult() { endSend(copy, sent); }
};
struct CloseClip {
  ~CloseClip() { CloseClipboard(); }
};
struct Unlock {
  HGLOBAL h;
  ~Unlock() { GlobalUnlock(h); }
};
struct FreeGlobal {
  void operator()(void *h) const { GlobalFree(h); }
};
using Global = std::unique_ptr<void, FreeGlobal>;

HGLOBAL memory(const void *data, size_t size) {
  Global h(GlobalAlloc(GMEM_MOVEABLE, size));
  if (!h)
    throw std::bad_alloc();
  void *p = GlobalLock(h.get());
  if (!p)
    throw std::bad_alloc();
  memcpy(p, data, size);
  GlobalUnlock(h.get());
  return h.release();
}
void put(UINT format, HGLOBAL h) {
  Global owner(h);
  if (!SetClipboardData(format, h))
    throw std::runtime_error("Could not set clipboard");
  owner.release();
}
ComPtr<IWICImagingFactory> factory() {
  ComPtr<IWICImagingFactory> f;
  winrt::check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                                        CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&f)));
  return f;
}
ComPtr<IWICBitmapFrameDecode> decode(IWICImagingFactory *f, const Bytes &bytes,
                                     REFGUID container) {
  ComPtr<IWICStream> stream;
  winrt::check_hresult(f->CreateStream(&stream));
  winrt::check_hresult(stream->InitializeFromMemory(
      const_cast<BYTE *>(bytes.data()), (DWORD)bytes.size()));
  ComPtr<IWICBitmapDecoder> decoder;
  winrt::check_hresult(f->CreateDecoder(container, nullptr, &decoder));
  winrt::check_hresult(
      decoder->Initialize(stream.Get(), WICDecodeMetadataCacheOnDemand));
  ComPtr<IWICBitmapFrameDecode> frame;
  winrt::check_hresult(decoder->GetFrame(0, &frame));
  UINT w, h;
  winrt::check_hresult(frame->GetSize(&w, &h));
  if (!w || !h || uint64_t(w) * h > 16000000)
    throw std::runtime_error("Image exceeds pixel limit");
  return frame;
}
Bytes copyFormat(UINT fmt, size_t limit) {
  auto h = GetClipboardData(fmt);
  if (!h)
    throw std::runtime_error("Clipboard format unavailable");
  auto n = GlobalSize(h);
  if (!n || n > limit)
    throw std::runtime_error("Clipboard exceeds limit");
  auto p = (unsigned char *)GlobalLock(h);
  if (!p)
    throw std::runtime_error("Clipboard unavailable");
  Unlock guard{h};
  return Bytes(p, p + n);
}
bool excluded() {
  if (IsClipboardFormatAvailable(RegisterClipboardFormatW(
          L"ExcludeClipboardContentFromMonitorProcessing")))
    return true;
  for (auto name :
       {L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"}) {
    auto fmt = RegisterClipboardFormatW(name);
    if (!IsClipboardFormatAvailable(fmt))
      continue;
    auto h = GetClipboardData(fmt);
    if (!h || GlobalSize(h) < sizeof(DWORD))
      return true;
    auto p = (DWORD *)GlobalLock(h);
    if (!p)
      return true;
    DWORD allowed = *p;
    GlobalUnlock(h);
    if (!allowed)
      return true;
  }
  return false;
}
} // namespace
UINT pngFormat() {
  static auto fmt = RegisterClipboardFormatW(L"PNG");
  return fmt;
}
DWORD appliedSequence = 0;

void noteClipboardChange() {
  bool sendable = false;
  for (UINT fmt : {(UINT)CF_HDROP, pngFormat(), (UINT)CF_DIBV5, (UINT)CF_DIB,
                   (UINT)CF_UNICODETEXT})
    sendable = sendable || IsClipboardFormatAvailable(fmt);
  auto owner = GetClipboardOwner();
  auto seq = GetClipboardSequenceNumber();
  std::lock_guard lock(copyMutex);
  if (!sendable || (owner && owner == mainWindow) || seq == appliedSequence)
    copied = 0;
  else if (seq != sentSequence) // Reading a delayed format can raise an update.
    copied = nextEvent();
}
uint64_t unsentCopy() {
  std::lock_guard lock(copyMutex);
  return copied == sending ? 0 : copied;
}
bool sendingCopy() {
  std::lock_guard lock(copyMutex);
  return sending != 0;
}
void endSend(uint64_t copy, bool sent) {
  if (!copy)
    return;
  std::lock_guard lock(copyMutex);
  if (sending == copy)
    sending = 0;
  if (sent && copied == copy)
    copied = 0;
}

Bytes encodeDib(const void *raw, size_t length) {
  if (length < sizeof(BITMAPINFOHEADER) || length > MaxClip + 4096)
    throw std::runtime_error("Invalid DIB");
  BITMAPINFOHEADER hdr;
  memcpy(&hdr, raw, sizeof hdr);
  if (hdr.biSize < sizeof hdr || hdr.biSize > length)
    throw std::runtime_error("Invalid bitmap header");
  uint64_t colors = hdr.biClrUsed;
  if (!colors && hdr.biBitCount <= 8)
    colors = uint64_t{1} << hdr.biBitCount;
  uint64_t offset =
      sizeof(BITMAPFILEHEADER) + hdr.biSize + colors * sizeof(RGBQUAD);
  if (hdr.biSize == 40 && hdr.biCompression == BI_BITFIELDS)
    offset += 12;
  if (offset > sizeof(BITMAPFILEHEADER) + length)
    throw std::runtime_error("Invalid bitmap offset");
  BITMAPFILEHEADER file{0x4d42, (DWORD)(sizeof file + length), 0, 0,
                        (DWORD)offset};
  Bytes bmp(sizeof file + length);
  memcpy(bmp.data(), &file, sizeof file);
  memcpy(bmp.data() + sizeof file, raw, length);
  auto f = factory();
  auto frame = decode(f.Get(), bmp, GUID_ContainerFormatBmp);
  ComPtr<IStream> dest;
  winrt::check_hresult(CreateStreamOnHGlobal(nullptr, TRUE, &dest));
  ComPtr<IWICBitmapEncoder> enc;
  winrt::check_hresult(
      f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc));
  winrt::check_hresult(enc->Initialize(dest.Get(), WICBitmapEncoderNoCache));
  ComPtr<IWICBitmapFrameEncode> out;
  winrt::check_hresult(enc->CreateNewFrame(&out, nullptr));
  winrt::check_hresult(out->Initialize(nullptr));
  winrt::check_hresult(out->WriteSource(frame.Get(), nullptr));
  winrt::check_hresult(out->Commit());
  winrt::check_hresult(enc->Commit());
  STATSTG stat{};
  winrt::check_hresult(dest->Stat(&stat, STATFLAG_NONAME));
  if (stat.cbSize.QuadPart > MaxClip)
    throw std::runtime_error("Image too large");
  HGLOBAL h;
  winrt::check_hresult(GetHGlobalFromStream(dest.Get(), &h));
  auto p = (BYTE *)GlobalLock(h);
  if (!p)
    throw std::bad_alloc();
  Unlock guard{h};
  return Bytes(p, p + stat.cbSize.LowPart);
}
HGLOBAL decodeDib(const Bytes &png) {
  auto f = factory();
  auto frame = decode(f.Get(), png, GUID_ContainerFormatPng);
  UINT w, h;
  winrt::check_hresult(frame->GetSize(&w, &h));
  ComPtr<IWICFormatConverter> conv;
  winrt::check_hresult(f->CreateFormatConverter(&conv));
  winrt::check_hresult(conv->Initialize(
      frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
      nullptr, 0, WICBitmapPaletteTypeCustom));
  BITMAPV5HEADER hdr{};
  hdr.bV5Size = sizeof hdr;
  hdr.bV5Width = w;
  hdr.bV5Height = -(LONG)h;
  hdr.bV5Planes = 1;
  hdr.bV5BitCount = 32;
  hdr.bV5Compression = BI_BITFIELDS;
  hdr.bV5RedMask = 0x00ff0000;
  hdr.bV5GreenMask = 0xff00;
  hdr.bV5BlueMask = 0xff;
  hdr.bV5AlphaMask = 0xff000000;
  hdr.bV5CSType = LCS_sRGB;
  hdr.bV5SizeImage = w * h * 4;
  Global result(GlobalAlloc(GMEM_MOVEABLE, sizeof hdr + hdr.bV5SizeImage));
  if (!result)
    throw std::bad_alloc();
  {
    auto p = (BYTE *)GlobalLock(result.get());
    if (!p)
      throw std::bad_alloc();
    Unlock guard{result.get()};
    memcpy(p, &hdr, sizeof hdr);
    winrt::check_hresult(
        conv->CopyPixels(nullptr, w * 4, hdr.bV5SizeImage, p + sizeof hdr));
  }
  return result.release();
}
void sendClipboard(bool manual, bool sync) {
  if (!OpenClipboard(mainWindow)) {
    if (manual)
      notify(L"The clipboard is busy. Try sending again.");
    else
      SetTimer(mainWindow, 3, 150, nullptr);
    return;
  }
  CloseClip guard;
  if (!manual &&
      (GetClipboardOwner() == mainWindow ||
       appliedSequence == GetClipboardSequenceNumber() || excluded()))
    return;
  // A sync click infers the direction, so it must not leak a password.
  if (sync && excluded()) {
    notify(L"The last copied item is marked private, so it was not sent. Use "
           L"Send clipboard to send it anyway.");
    return;
  }
  if (IsClipboardFormatAvailable(CF_HDROP)) {
    if (!manual)
      return;
    auto drop = (HDROP)GetClipboardData(CF_HDROP);
    std::vector<fs::path> paths;
    for (UINT i = 0, count = DragQueryFileW(drop, 0xffffffff, nullptr, 0);
         i < count; ++i) {
      auto n = DragQueryFileW(drop, i, nullptr, 0);
      wstring path(n + 1, 0);
      DragQueryFileW(drop, i, path.data(), n + 1);
      path.resize(n);
      paths.emplace_back(path);
    }
    uploadPaths(std::move(paths), beginSend(GetClipboardSequenceNumber()));
    return;
  }
  Bytes body;
  wstring type;
  bool dib = false;
  if (IsClipboardFormatAvailable(pngFormat())) {
    body = copyFormat(pngFormat(), MaxClip);
    type = L"image/png";
  } else if (IsClipboardFormatAvailable(CF_DIBV5) ||
             IsClipboardFormatAvailable(CF_DIB)) {
    body = copyFormat(IsClipboardFormatAvailable(CF_DIBV5) ? CF_DIBV5 : CF_DIB,
                      MaxClip + 4096);
    type = L"image/png";
    dib = true;
  } else if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
    auto raw = copyFormat(CF_UNICODETEXT, MaxClip * 2 + 2);
    auto p = (wchar_t *)raw.data();
    auto n = wcsnlen_s(p, raw.size() / 2);
    auto s = utf8(wstring(p, n));
    body.assign(s.begin(), s.end());
    type = L"text/plain";
  } else {
    if (manual)
      notify(L"Copy text, an image, or files first.");
    return;
  }
  auto seq = GetClipboardSequenceNumber();
  auto condition = manual && !sync ? std::optional<wstring>(L"")
                                   : automaticWriteCondition();
  if (!condition) {
    if (sync)
      PostMessageW(mainWindow, SyncAgain, 0, 0);
    return;
  }
  clipboardSends.add(
      [body = std::move(body), type, dib, manual, sync, seq,
       copy = beginSend(seq), condition = *condition]() mutable {
        SendResult result{copy};
        if (!manual && (!autoSend || seq != GetClipboardSequenceNumber()))
          return;
        if (dib)
          body = encodeDib(body.data(), body.size());
        if (!manual && (!autoSend || seq != GetClipboardSequenceNumber()))
          return;
        Request req(settings(), L"POST", L"/clipboard");
        req.begin(condition + L"Content-Type: " + type + L"\r\n",
                  (DWORD)body.size());
        req.write(body.data(), (DWORD)body.size());
        DWORD status = req.response();
        if (status == 412 && (sync || !manual)) {
          // The iPhone sent something after the snapshot. Decide again.
          if (sync)
            PostMessageW(mainWindow, SyncAgain, 0, 0);
          return;
        }
        if (status != 204)
          throw std::runtime_error("Clipboard upload rejected");
        result.sent = true;
        if (manual)
          notify(L"Clipboard sent.");
      },
      true);
}
bool applyClipboard(Clip &c) {
  if (c.ticket != newestClip || c.generation != generation ||
      (!c.manual && !autoReceive))
    return true;
  if (!c.manual && setting(L"LastClipboard") == c.revision)
    return true;
  Global text;
  if (c.type == L"text/plain") {
    auto s = wide(string(c.bytes.begin(), c.bytes.end()));
    text.reset(memory(s.c_str(), (s.size() + 1) * sizeof(wchar_t)));
  } else if (c.type != L"image/png" || c.bytes.size() < 8)
    return true;
  if (!OpenClipboard(mainWindow))
    return false;
  {
    CloseClip guard;
    if (c.sequence != GetClipboardSequenceNumber() &&
        GetClipboardOwner() != mainWindow) {
      if (!c.manual)
        save(L"LastClipboard", c.revision);
      return true;
    }
    if (!EmptyClipboard())
      throw std::runtime_error("Could not clear clipboard");
    if (text) {
      put(CF_UNICODETEXT, text.release());
    } else {
      pendingPNG = std::move(c.bytes);
      SetClipboardData(pngFormat(), nullptr);
      SetClipboardData(CF_DIBV5, nullptr);
    }
  }
  appliedSequence = GetClipboardSequenceNumber();
  noteClipboardChange();
  save(L"LastClipboard", c.revision);
  if (c.announce)
    notify(L"Clipboard received.");
  return true;
}
void renderImage(HWND window, UINT format) {
  if (pendingPNG.empty() || GetClipboardOwner() != window)
    return;
  if (format == pngFormat())
    put(format, memory(pendingPNG.data(), pendingPNG.size()));
  else if (format == CF_DIBV5)
    put(format, decodeDib(pendingPNG));
}
void discardImage() { Bytes().swap(pendingPNG); }
