// zorcrate_com.h — минимальная COM-инфраструктура без ATL и без зависимостей.
//
// 7z.dll ожидает от нас объекты с подсчётом ссылок (потоки и обратные вызовы),
// а сама возвращает объекты, которые нужно освобождать. Здесь обе стороны.

#pragma once

#include <windows.h>
#include <unknwn.h>

#include <atomic>
#include <utility>

namespace zorcrate {

// --------------------------------------------------------------------------
// Владеющий указатель на COM-объект
// --------------------------------------------------------------------------

template <class T>
class ComPtr {
 public:
  ComPtr() = default;
  ComPtr(std::nullptr_t) {}

  // Перехватывает уже существующую ссылку (из CreateObject, QueryInterface).
  explicit ComPtr(T* raw, bool add_ref = false) : p_(raw) {
    if (p_ && add_ref) p_->AddRef();
  }

  ComPtr(const ComPtr& other) : p_(other.p_) {
    if (p_) p_->AddRef();
  }

  ComPtr(ComPtr&& other) noexcept : p_(other.p_) { other.p_ = nullptr; }

  ~ComPtr() { Reset(); }

  ComPtr& operator=(const ComPtr& other) {
    if (this != &other) {
      ComPtr tmp(other);
      Swap(tmp);
    }
    return *this;
  }

  ComPtr& operator=(ComPtr&& other) noexcept {
    if (this != &other) {
      Reset();
      p_ = other.p_;
      other.p_ = nullptr;
    }
    return *this;
  }

  void Reset() {
    if (p_) {
      p_->Release();
      p_ = nullptr;
    }
  }

  void Swap(ComPtr& other) noexcept { std::swap(p_, other.p_); }

  T* Get() const { return p_; }
  T* operator->() const { return p_; }
  explicit operator bool() const { return p_ != nullptr; }

  // Для out-параметров: ComPtr<IInArchive> a; dll.Create(..., a.Receive());
  T** Receive() {
    Reset();
    return &p_;
  }

  void** ReceiveVoid() {
    Reset();
    return reinterpret_cast<void**>(&p_);
  }

  // Отдаёт ссылку наружу, не освобождая её.
  T* Detach() {
    T* tmp = p_;
    p_ = nullptr;
    return tmp;
  }

 private:
  T* p_ = nullptr;
};

// --------------------------------------------------------------------------
// Счётчик ссылок для наших объектов
// --------------------------------------------------------------------------

class RefCount {
 public:
  ULONG Increment() {
    return static_cast<ULONG>(v_.fetch_add(1, std::memory_order_relaxed) + 1);
  }

  ULONG Decrement() {
    const long n = v_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    return static_cast<ULONG>(n);
  }

 private:
  std::atomic<long> v_{1};
};

}  // namespace zorcrate

// --------------------------------------------------------------------------
// Реализация IUnknown
//
// Объекты, которые мы передаём в 7z.dll, живут по правилам COM. Эти макросы
// избавляют от переписывания одного и того же в каждом потоке и колбэке.
// --------------------------------------------------------------------------

// Подставляется в public-секции класса; оставляет секцию public.
#define ZORCRATE_COM_REFCOUNT()                                   \
  ULONG STDMETHODCALLTYPE AddRef() override {                \
    return zorcrate_ref_.Increment();                             \
  }                                                          \
  ULONG STDMETHODCALLTYPE Release() override {               \
    const ULONG left = zorcrate_ref_.Decrement();                 \
    if (left == 0) delete this;                              \
    return left;                                             \
  }                                                          \
                                                             \
 private:                                                    \
  ::zorcrate::RefCount zorcrate_ref_;                                  \
                                                             \
 public:

// PrimaryIface снимает неоднозначность приведения к IUnknown при наследовании
// от нескольких интерфейсов.
#define ZORCRATE_COM_QI_BEGIN(PrimaryIface)                                   \
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out)       \
      override {                                                         \
    if (!out) return E_POINTER;                                          \
    *out = nullptr;                                                      \
    if (iid == IID_IUnknown) {                                           \
      *out = static_cast<IUnknown*>(static_cast<PrimaryIface*>(this));   \
      AddRef();                                                          \
      return S_OK;                                                       \
    }

#define ZORCRATE_COM_QI_ENTRY(Iid, Iface)                                     \
  if (iid == (Iid)) {                                                    \
    *out = static_cast<Iface*>(this);                                    \
    AddRef();                                                            \
    return S_OK;                                                         \
  }

#define ZORCRATE_COM_QI_END()                                                 \
    return E_NOINTERFACE;                                                \
  }
