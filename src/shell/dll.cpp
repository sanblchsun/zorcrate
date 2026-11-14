// dll.cpp — точка входа расширения оболочки.
//
// Библиотека загружается внутрь Проводника и остаётся в его памяти, пока
// он работает. Отсюда два следствия, определивших её устройство: ничего
// тяжёлого она за собой не тянет, а всякая работа выносится в отдельную
// программу — упасть внутри Проводника значит уронить рабочий стол.

#include <windows.h>

#include <new>
#include <unknwn.h>

#include "shell/clsid.h"
#include "shell/commands.h"

namespace {

class Factory final : public IClassFactory {
 public:
  Factory() { zor::shell::AddLiveObject(); }

  IFACEMETHODIMP QueryInterface(REFIID id, void** out) override {
    if (out == nullptr) return E_POINTER;
    if (id == IID_IUnknown || id == IID_IClassFactory) {
      *out = static_cast<IClassFactory*>(this);
      AddRef();
      return S_OK;
    }
    *out = nullptr;
    return E_NOINTERFACE;
  }

  IFACEMETHODIMP_(ULONG) AddRef() override { return ++references_; }

  IFACEMETHODIMP_(ULONG) Release() override {
    const ULONG left = --references_;
    if (left == 0) delete this;
    return left;
  }

  IFACEMETHODIMP CreateInstance(IUnknown* outer, REFIID id,
                                void** out) override {
    if (out == nullptr) return E_POINTER;
    *out = nullptr;
    // Объединение объектов не поддерживается: так требует COM от тех,
    // кто его не умеет.
    if (outer != nullptr) return CLASS_E_NOAGGREGATION;

    IExplorerCommand* command = zor::shell::CreateRootCommand();
    if (command == nullptr) return E_OUTOFMEMORY;

    const HRESULT result = command->QueryInterface(id, out);
    command->Release();
    return result;
  }

  IFACEMETHODIMP LockServer(BOOL lock) override {
    if (lock) {
      zor::shell::AddLiveObject();
    } else {
      zor::shell::ReleaseLiveObject();
    }
    return S_OK;
  }

 private:
  ~Factory() { zor::shell::ReleaseLiveObject(); }

  ULONG references_ = 1;
};

}  // namespace

extern "C" {

BOOL WINAPI DllMain(HINSTANCE module, DWORD reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    zor::shell::SetModule(module);
    // Оповещения о потоках нам не нужны, а Проводник их создаёт много.
    DisableThreadLibraryCalls(module);
  }
  return TRUE;
}

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID clsid, REFIID id,
                                         void** out) {
  if (out == nullptr) return E_POINTER;
  *out = nullptr;
  if (clsid != kZorCommandClsid) return CLASS_E_CLASSNOTAVAILABLE;

  auto* factory = new (std::nothrow) Factory();
  if (factory == nullptr) return E_OUTOFMEMORY;

  const HRESULT result = factory->QueryInterface(id, out);
  factory->Release();
  return result;
}

HRESULT STDAPICALLTYPE DllCanUnloadNow() {
  return zor::shell::LiveObjectCount() == 0 ? S_OK : S_FALSE;
}

}  // extern "C"
