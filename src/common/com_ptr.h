#pragma once
// Layer 0 — Common: 极简 COM 智能指针与事件处理器基类。
// 不引入 WRL/ATL，避免额外依赖；语义与原 host.cpp 内联实现完全一致。
#include <windows.h>
#include <atomic>

namespace mt {

template <typename T>
struct Ptr {
  T* p = nullptr;
  Ptr() = default;
  Ptr(T* x) : p(x) { if (p) p->AddRef(); }
  Ptr(const Ptr& o) : p(o.p) { if (p) p->AddRef(); }
  Ptr(Ptr&& o) noexcept : p(o.p) { o.p = nullptr; }
  Ptr& operator=(Ptr x) { if (x.p) x.p->AddRef(); if (p) p->Release(); p = x.p; return *this; }
  ~Ptr() { if (p) p->Release(); }
  T* get() const { return p; }
  T* operator->() const { return p; }
  T** put() { if (p) p->Release(); p = nullptr; return &p; }
  void reset(T* x = nullptr) { if (x) x->AddRef(); if (p) p->Release(); p = x; }
  T* release() { T* r = p; p = nullptr; return r; }
  explicit operator bool() const { return p != nullptr; }
};

template <typename IFace, const GUID* PIid>
struct HandlerBase : IFace {
  std::atomic<ULONG> ref{1};
  ULONG STDMETHODCALLTYPE AddRef() override { return ref.fetch_add(1) + 1; }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = ref.fetch_sub(1) - 1;
    if (r == 0) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) return E_POINTER;
    if (IsEqualIID(riid, IID_IUnknown) || (PIid && IsEqualIID(riid, *PIid))) {
      *ppv = static_cast<IFace*>(this); AddRef(); return S_OK;
    }
    *ppv = nullptr; return E_NOINTERFACE;
  }
  virtual ~HandlerBase() = default;
};

} // namespace mt
