// SMTC media worker: polls Windows.Media.Control via raw WinRT ABI.
#include "common.h"
#include "smtc.h"
#include "smtc_abi.h"
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
static bool dbg() { static int v = -1; if (v < 0) v = getenv("MATETV_DEBUG_MEDIA") ? 1 : 0; return v == 1; }
#define DBG(...) do { if (dbg()) { fprintf(stderr, __VA_ARGS__); fflush(stderr); } } while (0)
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <wincodec.h>

using namespace smtc_abi;

// 会话播放状态用的是 Windows.Media.Control.GlobalSystemMediaTransportControlsSessionPlaybackStatus，
// 不是 Windows.Media.MediaPlaybackStatus（后者是旧版 SMTC 的另一套枚举，数值完全不同）：
//   Closed=0  Opened=1  Changing=2  Stopped=3  Playing=4  Paused=5
// 实测校准（PowerShell 查询真实会话）：
//   cloudmusic.exe 正在播放时 PlaybackStatus=Playing(4)，暂停时 Paused(5)。
// 若沿用 MediaPlaybackStatus 的 3/4，会让"正在播放"被判成 paused、"已停止"被判成 playing。
static constexpr int kStatusClosed = 0;
static constexpr int kStatusOpened = 1;
static constexpr int kStatusChanging = 2;
static constexpr int kStatusStopped = 3;
static constexpr int kStatusPlaying = 4;
static constexpr int kStatusPaused = 5;

namespace {

std::mutex g_mu;
std::condition_variable g_cv;
std::deque<std::string> g_cmds;
std::atomic<bool> g_stop{false};
std::thread g_thread;
IManagerLike* g_manager = nullptr;
std::map<std::string, std::string> g_thumbCache;
std::map<std::string, int> g_thumbTries;
std::map<std::string, uint64_t> g_thumbRetryAt;  // 封面读取失败后的冷却截止（steady_clock ms）：防止每 500ms 重试挂起流
std::deque<std::string> g_thumbOrder;
// 未确认的封面候选：新曲目首次读到的封面先挂在这里，连续两轮轮询读到同一张才提交缓存。
// 播放器切歌瞬间会先更新歌名、约 80~100ms 后才换封面流；窗口内采样得到「新歌名 + 上一首封面」，
// 直接按新歌名缓存会让整首歌一直顶着上一首封面（用户报告的封面错位 n+1）。
std::map<std::string, std::string> g_thumbPending;

uint64_t steadyMs() {
  return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now().time_since_epoch()).count();
}
// 最近一次成功读取的曲目元数据：异步属性获取超时/失败时沿用，避免把正在播放的曲目
// 瞬间刷成"正在播放"+空封面；会话完全结束（无会话）时清空，防止跨会话串台。
std::string g_lastTitle, g_lastArtist, g_lastAlbum, g_lastThumb;
// 当前已发布状态对应的曲目 key（title|artist|album）；用于区分"同一首"与"新切到的曲目"。
std::string g_lastKey;

uint64_t thumbHash(const std::string& s) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : s) { h ^= c; h *= 1099511628211ULL; }
  return h;
}

struct State {
  bool has = false;
  std::string status;
  std::string title;
  std::string artist;
  std::string album;
  std::string app;
  bool canNext = false;
  bool canPrev = false;
  bool canPlayPause = false;
  std::string thumb;
  int64_t pos = 0;
  int64_t dur = 0;
};

// fillState 的三种结果：无会话 / 已发布新状态 / 新曲目封面尚未确认（沿用上次已发布状态）。
enum class FillOutcome { None, Updated, Withheld };
// resolveThumb 的结果：Ready=可直接使用；Pending=已挂起待下一轮确认；Failed=失败冷却中/无封面。
enum class ThumbResult { Ready, Pending, Failed };
// 最近一次已对外发布的完整状态：封面待确认期间原样沿用，界面上不会出现"新歌名+旧封面"的同帧混合。
State g_pub;

std::string takeH(void* h) {
  if (!h) return std::string();
  unsigned int n = 0;
  const wchar_t* p = api().WindowsGetStringRawBuffer(h, &n);
  std::string s = p ? toUtf8(p, (int)n) : std::string();
  api().WindowsDeleteString(h);
  return s;
}

IManagerLike* createManager() {
  HStr cls(L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager");
  IManagerStaticsLike* st = nullptr;
  HRESULT hr = api().RoGetActivationFactory(cls.h, guids().statics, (void**)&st);
  if (FAILED(hr) || !st) return nullptr;
  void* op = nullptr;
  hr = st->RequestAsync(&op);
  st->Release();
  if (FAILED(hr) || !op) return nullptr;
  return (IManagerLike*)awaitAsync(op, 5000);
}

int sessionStatus(ISessionLike* s) {
  if (!s) return 0;
  IPlaybackInfoLike* pi = nullptr;
  if (FAILED(s->GetPlaybackInfo((void**)&pi)) || !pi) return 0;
  int st = 0;
  pi->get_PlaybackStatus(&st);
  rel(pi);
  return st;
}

bool thumbFormatHasAlpha(const GUID& fmt) {
  return IsEqualGUID(fmt, GUID_WICPixelFormat32bppBGRA) || IsEqualGUID(fmt, GUID_WICPixelFormat32bppPBGRA) ||
         IsEqualGUID(fmt, GUID_WICPixelFormat32bppRGBA) || IsEqualGUID(fmt, GUID_WICPixelFormat32bppPRGBA) ||
         IsEqualGUID(fmt, GUID_WICPixelFormat64bppBGRA) || IsEqualGUID(fmt, GUID_WICPixelFormat64bppRGBA);
}

// 把解码出的封面缩到 256x256 以内再编码：UI 封面显示为 160 CSS px（DPR 缩放后约 200 物理 px），
// 原图几 MB 直转 base64 会产生 5MB+ 单行并导致每次暂停/播放重复跨进程搬运几 MB 字符串。
// 有 alpha 通道用无损 PNG 保透明底，无 alpha 用 JPEG(quality 0.88) 压到几十 KB。
bool encodeThumbScaled(const std::vector<uint8_t>& raw, std::string& outMime, std::vector<uint8_t>& outBytes) {
  IWICImagingFactory* fac = nullptr;
  IWICStream* src = nullptr;
  IWICBitmapDecoder* dec = nullptr;
  IWICBitmapFrameDecode* frame = nullptr;
  IWICFormatConverter* conv = nullptr;
  IWICBitmapScaler* scaler = nullptr;
  IWICBitmapEncoder* enc = nullptr;
  IWICBitmapFrameEncode* dst = nullptr;
  IPropertyBag2* props = nullptr;
  IStream* mem = nullptr;
  bool ok = false;
  do {
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_IWICImagingFactory, (void**)&fac)) || !fac) break;
    if (FAILED(fac->CreateStream(&src)) || !src) break;
    if (FAILED(src->InitializeFromMemory((BYTE*)raw.data(), (DWORD)raw.size()))) break;
    if (FAILED(fac->CreateDecoderFromStream(src, nullptr, WICDecodeMetadataCacheOnLoad, &dec)) || !dec) break;
    if (FAILED(dec->GetFrame(0, &frame)) || !frame) break;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) break;
    WICPixelFormatGUID fmt = GUID_WICPixelFormatDontCare;
    frame->GetPixelFormat(&fmt);
    bool alpha = thumbFormatHasAlpha(fmt);
    double s = (double)256.0 / (double)std::max(w, h);
    if (s > 1.0) s = 1.0;
    UINT tw = (UINT)std::max(1L, (long)std::lround(w * s));
    UINT th = (UINT)std::max(1L, (long)std::lround(h * s));
    if (FAILED(fac->CreateFormatConverter(&conv)) || !conv) break;
    if (FAILED(conv->Initialize(frame, alpha ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR,
                                WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) break;
    if (FAILED(fac->CreateBitmapScaler(&scaler)) || !scaler) break;
    if (FAILED(scaler->Initialize(conv, tw, th, WICBitmapInterpolationModeFant))) break;
    if (FAILED(fac->CreateEncoder(alpha ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg, nullptr, &enc)) || !enc) break;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &mem)) || !mem) break;
    if (FAILED(enc->Initialize(mem, WICBitmapEncoderNoCache))) break;
    if (FAILED(enc->CreateNewFrame(&dst, &props)) || !dst || !props) break;
    if (!alpha) {
      PROPBAG2 bag{}; bag.dwType = PROPBAG2_TYPE_DATA; bag.pstrName = (LPOLESTR)L"ImageQuality";
      VARIANT vq; VariantInit(&vq); vq.vt = VT_R8; vq.dblVal = 0.88;
      props->Write(1, &bag, &vq);
      VariantClear(&vq);
    }
    if (FAILED(dst->Initialize(props))) break;
    if (FAILED(dst->WriteSource(scaler, nullptr))) break;
    if (FAILED(dst->Commit())) break;
    if (FAILED(enc->Commit())) break;
    STATSTG st{};
    if (FAILED(mem->Stat(&st, STATFLAG_NONAME))) break;
    uint64_t sz = (uint64_t)st.cbSize.QuadPart;
    if (sz == 0 || sz > (2ull << 20)) break;
    outBytes.resize((size_t)sz);
    LARGE_INTEGER zero{}; ULONG got = 0;
    if (FAILED(mem->Seek(zero, STREAM_SEEK_SET, nullptr)) || FAILED(mem->Read(outBytes.data(), (ULONG)sz, &got)) || got != (ULONG)sz) break;
    outMime = alpha ? "image/png" : "image/jpeg";
    ok = true;
  } while (0);
  if (props) props->Release();
  if (dst) dst->Release();
  if (enc) enc->Release();
  if (scaler) scaler->Release();
  if (conv) conv->Release();
  if (frame) frame->Release();
  if (dec) dec->Release();
  if (src) src->Release();
  if (fac) fac->Release();
  if (mem) mem->Release();
  return ok;
}

std::string readThumbStream(void* streamRaw) {
  void* inputRaw = nullptr;
  void* rasRaw = nullptr;
  HRESULT hrq = qI(streamRaw, guids().randomAccessStream, &rasRaw);
  if (SUCCEEDED(hrq) && rasRaw) {
    hrq = ((IRandomAccessStreamLike*)rasRaw)->GetInputStreamAt(0, &inputRaw);
    rel(rasRaw);
  }
  DBG("open input hr=%08lx ptr=%p\n", (unsigned long)hrq, inputRaw);
  if (FAILED(hrq) || !inputRaw) return std::string();
  HStr readerCls(L"Windows.Storage.Streams.DataReader");
  IDataReaderFactoryLike* fac = nullptr;
  HRESULT hr = api().RoGetActivationFactory(readerCls.h, guids().readerFactory, (void**)&fac);
  DBG("reader factory hr=%08lx fac=%p\n", (unsigned long)hr, (void*)fac);
  if (FAILED(hr) || !fac) { rel(inputRaw); return std::string(); }
  IDataReaderLike* reader = nullptr;
  hr = fac->CreateDataReader(inputRaw, (void**)&reader);
  DBG("create reader hr=%08lx reader=%p\n", (unsigned long)hr, (void*)reader);
  fac->Release();
  rel(inputRaw);
  if (FAILED(hr) || !reader) return std::string();

  std::vector<uint8_t> out;
  bool eof = false;
  bool overflow = false;
  // 4MB 上限最多 64 次满载读，再多留几次用于读 EOF（got==0）确认完整。
  for (int i = 0; i < 80; i++) {
    void* op = nullptr;
    HRESULT hrl = reader->LoadAsync(65536, &op);
    DBG("load hr=%08lx op=%p\n", (unsigned long)hrl, op);
    if (FAILED(hrl) || !op) { rel(op); reader->Release(); return std::string(); }
    uint32_t got = 0;
    bool ok = awaitU32(op, &got, 1500);
    DBG("await ok=%d got=%u\n", (int)ok, got);
    if (!ok) { reader->Release(); return std::string(); }
    if (got == 0) { eof = true; break; }
    uint32_t len = 0;
    HRESULT hrlen = reader->get_UnconsumedBufferLength(&len);
    DBG("len hr=%08lx len=%u\n", (unsigned long)hrlen, len);
    if (FAILED(hrlen) || len == 0) { reader->Release(); return std::string(); }
    // 超限直接放弃整张图：原实现 break 后把半截字节当完整图片编码，产生解码失败/半张封面，
    // 且接近 4MB 截断仍逼近宿主单行上限。
    if (out.size() + len > (4u * 1024 * 1024)) { overflow = true; break; }
    void* ibufRaw = nullptr;
    HRESULT hrr = reader->ReadBuffer(len, &ibufRaw);
    uint32_t blen = 0, bcap = 0;
    if (SUCCEEDED(hrr) && ibufRaw) {
      IBufferLike* ib = (IBufferLike*)ibufRaw;
      ib->get_Length(&blen);
      ib->get_Capacity(&bcap);
      void* baRaw = nullptr;
      HRESULT hrb = qI(ibufRaw, guids().bufferByteAccess, &baRaw);
      uint8_t* pdata = nullptr;
      HRESULT hrg = (SUCCEEDED(hrb) && baRaw) ? ((IBufferByteAccessLike*)baRaw)->Buffer(&pdata) : E_FAIL;
      if (SUCCEEDED(hrg) && pdata && blen > 0) out.insert(out.end(), pdata, pdata + blen);
      rel(baRaw);
    }
    rel(ibufRaw);
    if (FAILED(hrr) || blen == 0) { reader->Release(); return std::string(); }
  }
  reader->Release();
  DBG("out size=%u eof=%d overflow=%d\n", (unsigned)out.size(), (int)eof, (int)overflow);
  if (out.empty() || overflow || !eof) return std::string();

  std::string mime;
  std::vector<uint8_t> scaled;
  if (encodeThumbScaled(out, mime, scaled) && !scaled.empty()) {
    return std::string("data:") + mime + ";base64," + base64Encode(scaled.data(), scaled.size());
  }
  // WIC 解码/缩放失败时的回退：只对 <=2MB 的完整原图编码（base64 ~2.7MB，远低于宿主 8MB 单行上限）。
  if (out.size() <= (2u * 1024 * 1024)) {
    const char* rawMime = "image/png";
    if (out.size() > 2 && out[0] == 0xFF && out[1] == 0xD8) rawMime = "image/jpeg";
    else if (out.size() > 2 && out[0] == 0x42 && out[1] == 0x4D) rawMime = "image/bmp";
    else if (out.size() > 3 && out[0] == 0x47 && out[1] == 0x49 && out[2] == 0x46) rawMime = "image/gif";
    return std::string("data:") + rawMime + ";base64," + base64Encode(out.data(), out.size());
  }
  return std::string();
}

std::string readThumbFromProps(IMediaPropsLike* p) {
  std::string data;
  void* refRaw = nullptr;
  HRESULT hrt = p->get_Thumbnail(&refRaw);
  DBG("thumbnail hr=%08lx ptr=%p\n", (unsigned long)hrt, refRaw);
  if (SUCCEEDED(hrt) && refRaw) {
    void* refIf = nullptr;
    HRESULT hrqi = qI(refRaw, guids().randomAccessStreamRef, &refIf);
    rel(refRaw);
    DBG("qi streamref hr=%08lx ptr=%p\n", (unsigned long)hrqi, refIf);
    if (SUCCEEDED(hrqi) && refIf) {
      void* op = nullptr;
      HRESULT hro = ((IRandomAccessStreamReferenceLike*)refIf)->OpenReadAsync(&op);
      rel(refIf);
      DBG("openread hr=%08lx op=%p\n", (unsigned long)hro, op);
      if (SUCCEEDED(hro) && op) {
        void* streamRaw = awaitAsync(op, 1500);
        DBG("stream ptr=%p\n", streamRaw);
        if (streamRaw) {
          data = readThumbStream(streamRaw);
          rel(streamRaw);
        }
      }
    }
  }
  return data;
}

// 封面解析：命中缓存直接返回；新封面必须先挂起，连续两轮轮询读到同一张才提交缓存并返回。
// 失败负缓存冷却沿用旧逻辑：失败结果前 6 次完全不缓存，每 500ms 轮询都会重新 OpenReadAsync +
// LoadAsync，一旦播放器流挂起就会反复阻塞 mediaLoop（播放控制命令也在同一线程消费）。
ThumbResult resolveThumb(IMediaPropsLike* p, const std::string& key, std::string& out) {
  out.clear();
  auto it = g_thumbCache.find(key);
  if (it != g_thumbCache.end()) { out = it->second; return ThumbResult::Ready; }
  uint64_t now = steadyMs();
  auto rit = g_thumbRetryAt.find(key);
  if (rit != g_thumbRetryAt.end() && now < rit->second) return ThumbResult::Failed;
  std::string data = readThumbFromProps(p);
  if (data.empty()) {
    g_thumbRetryAt[key] = steadyMs() + 30000;  // 30s 内不重复拉取，到期允许自愈重试一次
    if (g_thumbRetryAt.size() > 128) {
      uint64_t tNow = steadyMs();
      for (auto it2 = g_thumbRetryAt.begin(); it2 != g_thumbRetryAt.end();) {
        if (it2->second <= tNow) it2 = g_thumbRetryAt.erase(it2); else ++it2;
      }
      if (g_thumbRetryAt.size() > 128) g_thumbRetryAt.clear();
    }
    return ThumbResult::Failed;
  }
  auto pit = g_thumbPending.find(key);
  if (pit == g_thumbPending.end() || pit->second != data) {
    // 首次见到 / 与上一轮不一致：挂起待确认，不写缓存也不外推
    g_thumbPending[key] = data;
    if (g_thumbPending.size() > 8) {
      for (auto it2 = g_thumbPending.begin(); it2 != g_thumbPending.end();)
        it2 = (it2->first == key) ? std::next(it2) : g_thumbPending.erase(it2);
    }
    return ThumbResult::Pending;
  }
  // 连续两轮一致：确认这张封面属于该曲目，提交缓存
  g_thumbPending.erase(pit);
  g_thumbRetryAt.erase(key);
  g_thumbTries[key] = 0;
  g_thumbCache[key] = data;
  g_thumbOrder.push_back(key);
  while (g_thumbOrder.size() > 12) {
    const std::string& old = g_thumbOrder.front();
    g_thumbCache.erase(old);
    g_thumbTries.erase(old);
    g_thumbOrder.pop_front();
  }
  out = data;
  return ThumbResult::Ready;
}

bool readProps(ISessionLike* s, std::string& title, std::string& artist, std::string& album, IMediaPropsLike** outP) {
  *outP = nullptr;
  void* op = nullptr;
  if (FAILED(s->TryGetMediaPropertiesAsync(&op)) || !op) return false;
  IMediaPropsLike* p = (IMediaPropsLike*)awaitAsync(op, 1500);
  if (!p) return false;
  void* hTitle = nullptr;
  void* hArtist = nullptr;
  void* hAlbum = nullptr;
  if (SUCCEEDED(p->get_Title(&hTitle))) title = takeH(hTitle);
  if (SUCCEEDED(p->get_Artist(&hArtist))) artist = takeH(hArtist);
  if (SUCCEEDED(p->get_AlbumTitle(&hAlbum))) album = takeH(hAlbum);
  *outP = p;
  return true;
}

FillOutcome fillState(ISessionLike* s, State& st) {
  IPlaybackInfoLike* pi = nullptr;
  if (FAILED(s->GetPlaybackInfo((void**)&pi)) || !pi) return FillOutcome::None;
  int status = 0;
  pi->get_PlaybackStatus(&status);
  const std::string name = mediaStatusName(status);
  // 只有"已关闭"才算没有会话；Playing/Paused/Stopped/Changing 都是有效会话。
  if (name == "none") { rel(pi); return FillOutcome::None; }
  st.status = (name == "unknown") ? "stopped" : name;
  IPlaybackControlsLike* c = nullptr;
  if (SUCCEEDED(pi->get_Controls((void**)&c)) && c) {
    BOOL b = FALSE;
    if (SUCCEEDED(c->get_IsNextEnabled(&b))) st.canNext = (b != FALSE);
    b = FALSE;
    if (SUCCEEDED(c->get_IsPreviousEnabled(&b))) st.canPrev = (b != FALSE);
    b = FALSE;
    if (SUCCEEDED(c->get_IsPlayPauseToggleEnabled(&b))) st.canPlayPause = (b != FALSE);
    rel(c);
  }
  rel(pi);

  void* appH = nullptr;
  if (SUCCEEDED(s->get_SourceAppUserModelId(&appH))) st.app = takeH(appH);

  std::string t, a, al;
  IMediaPropsLike* p = nullptr;
  if (readProps(s, t, a, al, &p) && p) {
    std::string key = t + "|" + a + "|" + al;
    if (key == g_lastKey) {
      // 同一曲目：封面此前失败/为空时借这轮重试
      if (g_lastThumb.empty()) {
        std::string d;
        if (resolveThumb(p, key, d) == ThumbResult::Ready) g_lastThumb = d;
      }
    } else {
      // 切到新曲目：清掉其它曲目的未确认候选，避免跨曲目误确认
      for (auto it = g_thumbPending.begin(); it != g_thumbPending.end();)
        it = (it->first == key) ? std::next(it) : g_thumbPending.erase(it);
      std::string d;
      ThumbResult r = resolveThumb(p, key, d);
      if (r == ThumbResult::Pending) {
        // 新曲目封面尚未稳定：本帧不更新对外状态，保持上一首的完整快照（宁慢不错）
        rel(p);
        st = g_pub;
        return FillOutcome::Withheld;
      }
      // 确认的缓存封面，或确实没有封面（Failed）：整组提交新曲目元数据 + 封面
      g_lastTitle = t;
      g_lastArtist = a;
      g_lastAlbum = al;
      g_lastKey = key;
      g_lastThumb = (r == ThumbResult::Ready) ? d : std::string();
    }
    rel(p);
  }
  // 属性异步获取超时/失败时沿用上次成功的元数据，不把空曲目推给界面
  st.title = g_lastTitle;
  st.artist = g_lastArtist;
  st.album = g_lastAlbum;
  st.thumb = g_lastThumb;
  st.has = true;
  return FillOutcome::Updated;
}

void fillTimeline(ISessionLike* s, State& st) {
  TimelinePropsRaw tl{};
  if (FAILED(s->GetTimelineProperties(&tl))) return;
  int64_t start = tl.startTime, end = tl.endTime, pos = tl.position, last = tl.lastUpdatedTime;
  double d = (double)(end - start) / 10000.0;
  if (d <= 0 || d > 604800000.0) return;
  double delta = 0;
  if (st.status == "playing") {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    int64_t nowTicks = ((int64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    double el = (double)(nowTicks - last) / 10000.0;
    if (el > 0 && el <= 604800000.0) delta = el;
  }
  double p = (double)(pos - start) / 10000.0 + delta;
  if (p < 0) p = 0;
  if (p > d) p = d;
  st.dur = (int64_t)llround(d);
  st.pos = (int64_t)llround(p);
}

// 会话优先级：正在播放 > 已暂停 > 停止/切换中 > 已关闭（无效）。
// 原实现只认 st==4（Paused）：正在播放的会话永远选不中；而循环一旦选中就 break，
// 后面 GetAt 取出的会话引用没人 Release —— 每轮轮询泄漏一批引用。
// 诊断：把 statics 的虚表槽位逐个试一遍，打印"调用是否成功 + 异步结果的运行时类名"。
// 手写 WinRT ABI 最容易错的就是槽位顺序（IInspectable 之后第一个方法不一定是 RequestAsync），
// 用运行时类名就能确定哪个槽才是我们要的方法。
void probeStaticsSlotsImpl() {
  HStr cls(L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager");
  void* stRaw = nullptr;
  HRESULT hr = api().RoGetActivationFactory(cls.h, guids().statics, &stRaw);
  DBG("[smtc] statics activate hr=0x%08x ptr=%p\n", (unsigned)hr, stRaw);
  if (FAILED(hr) || !stRaw) return;
  for (int slot = 6; slot <= 10; slot++) {
    void* op = nullptr;
    void** vt = *(void***)stRaw;
    HRESULT h = ((HRESULT (WINAPI*)(void**))vt[slot])(&op);
    DBG("[smtc] slot %d call hr=0x%08x op=%p\n", slot, (unsigned)h, op);
    if (SUCCEEDED(h) && op) {
      void* res = awaitAsync(op, 3000);
      if (res) {
        void* cn = nullptr;
        HRESULT hc = ((IInspectableLike*)res)->GetRuntimeClassName(&cn);
        DBG("[smtc] slot %d result hr=0x%08x class=%s\n", slot, (unsigned)hc, takeH(cn).c_str());
        rel(res);
      } else {
        DBG("[smtc] slot %d result=null\n", slot);
      }
    }
  }
  ((IInspectableLike*)stRaw)->Release();
}

ISessionLike* pickSession() {
  if (!g_manager) return nullptr;
  void* curRaw = nullptr;
  void* listRaw = nullptr;
  HRESULT hrCur = g_manager->GetCurrentSession(&curRaw);
  HRESULT hrList = g_manager->GetSessions(&listRaw);
  DBG("[smtc] current hr=0x%08x ptr=%p | sessions hr=0x%08x ptr=%p\n",
      (unsigned)hrCur, curRaw, (unsigned)hrList, listRaw);
  ISessionLike* cur = (ISessionLike*)curRaw;
  IVectorViewLike* vec = (IVectorViewLike*)listRaw;
  ISessionLike* pick = nullptr;
  int pickRank = 0;

  auto rankOf = [](int st) {
    switch (st) {
      case kStatusPlaying: return 4;
      case kStatusPaused: return 3;
      case kStatusStopped: return 2;
      case kStatusChanging: return 1;
      case kStatusOpened: return 1;
      default: return 0;
    }
  };
  // cur 与 vec->GetAt 每次都返回一份独立 AddRef 引用，pick 也持有一份；
  // 即使两处返回同一 COM 指针也是两份独立引用，必须按份释放，不能按指针跳过。
  auto consider = [&](ISessionLike* s) {
    if (!s) return;
    int r = rankOf(sessionStatus(s));
    if (r > pickRank) {
      if (pick) rel(pick);
      pick = s;
      pickRank = r;
    } else {
      rel(s);
    }
  };

  if (cur) consider(cur);
  if (vec) {
    uint32_t n = 0;
    vec->get_Size(&n);
    DBG("[smtc] session count=%u\n", (unsigned)n);
    for (uint32_t i = 0; i < n; i++) {
      void* sRaw = nullptr;
      HRESULT hrAt = vec->GetAt(i, &sRaw);
      DBG("[smtc] session[%u] hr=0x%08x ptr=%p status=%d\n", (unsigned)i, (unsigned)hrAt, sRaw,
          sRaw ? sessionStatus((ISessionLike*)sRaw) : -1);
      if (SUCCEEDED(hrAt) && sRaw) consider((ISessionLike*)sRaw);
    }
  }
  if (vec) rel(vec);
  return pick;
}

void invokeAction(const std::string& cmd) {
  ISessionLike* s = pickSession();
  if (!s) return;
  IPlaybackInfoLike* pi = nullptr;
  if (FAILED(s->GetPlaybackInfo((void**)&pi)) || !pi) { rel(s); return; }
  IPlaybackControlsLike* c = nullptr;
  if (SUCCEEDED(pi->get_Controls((void**)&c)) && c) {
    int status = 0;
    pi->get_PlaybackStatus(&status);
    BOOL canToggle = FALSE, canPlay = FALSE, canPause = FALSE, canNext = FALSE, canPrev = FALSE;
    c->get_IsPlayPauseToggleEnabled(&canToggle);
    c->get_IsPlayEnabled(&canPlay);
    c->get_IsPauseEnabled(&canPause);
    c->get_IsNextEnabled(&canNext);
    c->get_IsPreviousEnabled(&canPrev);
    void* op = nullptr;
    HRESULT hr = E_FAIL;
    if (cmd == "toggle") {
      if (canToggle) hr = s->TryTogglePlayPauseAsync(&op);
      else if (status == kStatusPlaying && canPause) hr = s->TryPauseAsync(&op);
      else if (canPlay) hr = s->TryPlayAsync(&op);
    } else if (cmd == "play") {
      if (canPlay) hr = s->TryPlayAsync(&op);
    } else if (cmd == "pause") {
      if (canPause) hr = s->TryPauseAsync(&op);
    } else if (cmd == "next") {
      if (canNext) hr = s->TrySkipNextAsync(&op);
    } else if (cmd == "prev") {
      if (canPrev) hr = s->TrySkipPreviousAsync(&op);
    }
    if (SUCCEEDED(hr) && op) awaitAsync(op, 2000);
    rel(c);
  }
  rel(pi);
  rel(s);
}

std::string stateJson(const State& st) {
  if (!st.has) return "{\"has\":false,\"pos\":0,\"dur\":0}";
  std::string j = "{\"has\":true,\"status\":";
  j += jsonString(st.status);
  j += ",\"title\":" + jsonString(st.title);
  j += ",\"artist\":" + jsonString(st.artist);
  j += ",\"album\":" + jsonString(st.album);
  j += ",\"app\":" + jsonString(st.app);
  j += ",\"canNext\":"; j += st.canNext ? "true" : "false";
  j += ",\"canPrev\":"; j += st.canPrev ? "true" : "false";
  j += ",\"canPlayPause\":"; j += st.canPlayPause ? "true" : "false";
  j += ",\"thumb\":"; j += st.thumb.empty() ? "null" : jsonString(st.thumb);
  j += ",\"pos\":" + std::to_string(st.pos);
  j += ",\"dur\":" + std::to_string(st.dur);
  j += "}";
  return j;
}

std::string signature(const State& st) {
  if (!st.has) return "0";
  std::string s = "1";
  const char sep = '\x1f';
  s += sep; s += st.status;
  s += sep; s += st.title;
  s += sep; s += st.artist;
  s += sep; s += st.album;
  s += sep; s += st.app;
  s += sep; s += st.canNext ? '1' : '0';
  s += sep; s += st.canPrev ? '1' : '0';
  s += sep; s += st.canPlayPause ? '1' : '0';
  s += sep; s += std::to_string(thumbHash(st.thumb));
  return s;
}

void mediaLoop() {
  bool ro = api().RoInitialize && SUCCEEDED(api().RoInitialize(1));
  if (!ro) CoInitializeEx(nullptr, COINIT_MULTITHREADED);

  bool apiOk = api().load() && guids().init();
  if (apiOk) {
    HStr cls(L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager");
    IManagerStaticsLike* fac = nullptr;
    HRESULT hr = api().RoGetActivationFactory(cls.h, guids().statics, (void**)&fac);
    if (FAILED(hr) || !fac) apiOk = false;
    else fac->Release();
  }
  if (!apiOk) {
    outLine("{\"has\":false,\"unsupported\":true}");
    // SMTC 服务可能晚于应用启动就绪（如刚登录 Windows）：周期重试，不再永久停在空态。
    for (;;) {
      std::unique_lock<std::mutex> lk(g_mu);
      g_cv.wait_for(lk, std::chrono::milliseconds(3000), [] { return g_stop.load(); });
      if (g_stop.load()) return;
      lk.unlock();
      if (!api().load() || !guids().init()) continue;
      HStr cls(L"Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager");
      IManagerStaticsLike* fac = nullptr;
      HRESULT hr = api().RoGetActivationFactory(cls.h, guids().statics, (void**)&fac);
      if (SUCCEEDED(hr) && fac) { fac->Release(); break; }
    }
  }

  std::string lastSig = "?";
  int64_t lastPos = -1;
  int64_t lastDur = -1;
  int64_t lastProgressAt = 0;
  int waitMs = 700;

  for (;;) {
    std::deque<std::string> cmds;
    {
      std::unique_lock<std::mutex> lk(g_mu);
      g_cv.wait_for(lk, std::chrono::milliseconds(waitMs), [] { return g_stop.load() || !g_cmds.empty(); });
      cmds.swap(g_cmds);
    }
    if (g_stop.load()) break;
    bool handled = false;
    for (const auto& c : cmds) {
      invokeAction(c);
      handled = true;
    }
    if (handled) Sleep(150);

    if (!g_manager) g_manager = createManager();
    State st;
    FillOutcome fo = FillOutcome::None;
    if (g_manager) {
      ISessionLike* s = pickSession();
      if (s) {
        fo = fillState(s, st);
        if (fo == FillOutcome::Updated) fillTimeline(s, st);
        rel(s);
      }
    }
    if (fo == FillOutcome::Withheld) {
      // 新曲目封面待确认：不推送状态（界面保持上一首的完整快照），缩短等待尽快确认
      waitMs = 250;
      continue;
    }
    if (fo == FillOutcome::Updated) g_pub = st;
    if (!st.has) {
      g_lastTitle.clear(); g_lastArtist.clear(); g_lastAlbum.clear(); g_lastThumb.clear();
      g_lastKey.clear();
      g_pub = State();
    }

    int64_t now = (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::string sig = signature(st);
    bool active = st.has;
    if (sig != lastSig) {
      lastSig = sig;
      outLine(stateJson(st));
      lastPos = active ? st.pos : 0;
      lastDur = active ? st.dur : 0;
      lastProgressAt = now;
    } else if (active && now - lastProgressAt >= 1000 && (st.pos != lastPos || st.dur != lastDur)) {
      lastPos = st.pos;
      lastDur = st.dur;
      lastProgressAt = now;
      outLine("{\"type\":\"progress\",\"pos\":" + std::to_string(st.pos) + ",\"dur\":" + std::to_string(st.dur) + "}");
    } else if (!active && lastPos != 0) {
      lastPos = 0;
      lastDur = 0;
    }
    waitMs = active ? 500 : 700;
  }
  rel(g_manager);
  g_manager = nullptr;
  if (ro) CoUninitialize();
}

}  // namespace

// 播放状态数值 → 对外状态名。导出到匿名 namespace 之外，自测钩子（statusmap N）与
// 实际取值（fillState）共用同一份映射，避免两处定义漂移。
std::string mediaStatusName(int status) {
  switch (status) {
    case kStatusClosed: return "none";
    // Opened＝会话已建立但尚未开始播放，按中性 stopped 处理，不冒充 paused（避免误亮暂停点）
    case kStatusOpened: return "stopped";
    case kStatusChanging: return "changing";
    case kStatusStopped: return "stopped";
    case kStatusPlaying: return "playing";
    case kStatusPaused: return "paused";
    default: return "unknown";
  }
}

// 导出包装：实现放在匿名 namespace 内（要用 awaitAsync/takeH 等内部工具），对外只暴露入口。
void probeStaticsSlots() { probeStaticsSlotsImpl(); }

void startMediaThread() {
  g_stop.store(false);
  g_thread = std::thread(mediaLoop);
}

void sendMediaCommand(const std::string& cmd) {
  {
    std::lock_guard<std::mutex> lk(g_mu);
    g_cmds.push_back(cmd);
  }
  g_cv.notify_all();
}

void stopMediaThread() {
  g_stop.store(true);
  g_cv.notify_all();
  if (g_thread.joinable()) g_thread.join();
}
