#pragma once
// Bridge 内部工具：在文件字节区间上实现 IStream（支持 Range 请求的按需读取）。
#include <windows.h>
#include <atomic>
#include <cstring>
#include <string>
#include <vector>

namespace mt {

class FileRangeStream : public IStream {
 public:
  std::atomic<ULONG> ref{1};
  HANDLE hFile = nullptr;
  uint64_t base = 0, cur = 0, length = 0;

  FileRangeStream(const std::wstring& path, uint64_t start, uint64_t len) {
    hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) hFile = nullptr;
    base = start;
    cur = start;
    length = len;
    if (hFile) {
      LARGE_INTEGER li{};
      li.QuadPart = (LONGLONG)start;
      SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN);
    }
  }
  virtual ~FileRangeStream() { if (hFile) CloseHandle(hFile); }

  ULONG STDMETHODCALLTYPE AddRef() override { return ref.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = ref.fetch_sub(1) - 1;
    if (r == 0) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IStream) || IsEqualIID(riid, IID_ISequentialStream)) {
      *ppv = static_cast<IStream*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE Read(void* pv, ULONG cb, ULONG* pcbRead) override {
    if (!pcbRead) return STG_E_INVALIDPOINTER;
    *pcbRead = 0;
    if (!hFile || !pv) return S_FALSE;
    uint64_t consumed = cur - base;
    uint64_t remain = consumed < length ? (length - consumed) : 0;
    DWORD toRead = (DWORD)(cb > remain ? remain : cb);
    if (toRead == 0) return S_FALSE;
    DWORD rd = 0;
    if (!ReadFile(hFile, pv, toRead, &rd, nullptr)) return STG_E_READFAULT;
    cur += rd;
    *pcbRead = rd;
    return rd == cb ? S_OK : S_FALSE;
  }
  HRESULT STDMETHODCALLTYPE Write(const void*, ULONG, ULONG*) override { return STG_E_CANTSAVE; }
  HRESULT STDMETHODCALLTYPE Seek(LARGE_INTEGER move, DWORD origin, ULARGE_INTEGER* posOut) override {
    uint64_t consumed = cur - base;
    int64_t next = 0;
    if (origin == STREAM_SEEK_SET) next = (int64_t)move.QuadPart;
    else if (origin == STREAM_SEEK_CUR) next = (int64_t)consumed + move.QuadPart;
    else if (origin == STREAM_SEEK_END) next = (int64_t)length + move.QuadPart;
    if (next < 0) return STG_E_INVALIDFUNCTION;
    consumed = (uint64_t)next > length ? length : (uint64_t)next;
    cur = base + consumed;
    LARGE_INTEGER absPos{};
    absPos.QuadPart = (LONGLONG)cur;
    LARGE_INTEGER newPtr{};
    if (!SetFilePointerEx(hFile, absPos, &newPtr, FILE_BEGIN)) return STG_E_CANTSAVE;
    if (posOut) posOut->QuadPart = consumed;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE SetSize(ULARGE_INTEGER) override { return STG_E_CANTSAVE; }
  HRESULT STDMETHODCALLTYPE CopyTo(IStream* pstm, ULARGE_INTEGER cb, ULARGE_INTEGER* read, ULARGE_INTEGER* written) override {
    if (read) read->QuadPart = 0;
    if (written) written->QuadPart = 0;
    std::vector<char> tmp(65536);
    ULARGE_INTEGER total = {};
    ULARGE_INTEGER remain = cb;
    while (remain.QuadPart > 0) {
      ULONG chunk = (ULONG)std::min<uint64_t>(tmp.size(), remain.QuadPart);
      ULONG r = 0;
      HRESULT hr = Read(tmp.data(), chunk, &r);
      if (r > 0) {
        ULONG w = 0;
        HRESULT hrW = pstm->Write(tmp.data(), r, &w);
        if (written) written->QuadPart += w;
        if (FAILED(hrW) || w != r) break;
      }
      total.QuadPart += r;
      remain.QuadPart -= r;
      if (FAILED(hr) || r == 0) break;
    }
    if (read) read->QuadPart = total.QuadPart;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Commit(DWORD) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE Revert() override { return S_OK; }
  HRESULT STDMETHODCALLTYPE LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INSUFFICIENTMEMORY; }
  HRESULT STDMETHODCALLTYPE UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return STG_E_INSUFFICIENTMEMORY; }
  HRESULT STDMETHODCALLTYPE Stat(STATSTG* pstatstg, DWORD) override {
    if (!pstatstg) return STG_E_INVALIDPOINTER;
    memset(pstatstg, 0, sizeof(STATSTG));
    pstatstg->type = STGTY_STREAM;
    pstatstg->cbSize.QuadPart = length;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE Clone(IStream** ppstm) override {
    if (!ppstm) return STG_E_INVALIDPOINTER;
    wchar_t path[MAX_PATH]{};
    DWORD n = GetFinalPathNameByHandleW(hFile, path, MAX_PATH, FILE_NAME_NORMALIZED);
    std::wstring wp = (n > 4) ? std::wstring(path + 4, n - 4) : std::wstring();
    auto* s = new FileRangeStream(wp, base, length);
    LARGE_INTEGER off{};
    off.QuadPart = (LONGLONG)(cur - base);
    s->Seek(off, STREAM_SEEK_SET, nullptr);
    *ppstm = s;
    return S_OK;
  }
};

} // namespace mt
