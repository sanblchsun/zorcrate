// shell_menu.cpp — печатает контекстное меню Проводника для путей.
//
// Нужно, чтобы проверять расширение оболочки, не трогая самого
// Проводника. Меню собирается теми же вызовами, которыми пользуется он:
// у папки запрашивается объект меню для выделенных элементов, и тот
// заполняет обычное всплывающее меню. Все обработчики, в том числе наш,
// при этом загружаются в этот процесс, а не в Проводник, — поэтому
// библиотеку после проверки можно спокойно пересобрать.
//
//   zorcrate_shell_menu C:\путь\архив.7z [ещё пути...]
//
// В поставку не входит.

#include <windows.h>

#include <shlobj.h>
#include <shlwapi.h>

#include <string>
#include <vector>

#include "platform/win/console.h"
#include "shell/clsid.h"

namespace {

void PrintMenu(HMENU menu, int depth) {
  const int count = GetMenuItemCount(menu);
  for (int i = 0; i < count; ++i) {
    MENUITEMINFOW info = {};
    info.cbSize = sizeof(info);
    info.fMask = MIIM_FTYPE | MIIM_SUBMENU | MIIM_STRING;
    info.dwTypeData = nullptr;
    if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info)) continue;

    std::wstring title;
    if ((info.fType & MFT_SEPARATOR) != 0) {
      title = L"---";
    } else if (info.cch > 0) {
      std::wstring buffer(info.cch + 1, L'\0');
      info.dwTypeData = buffer.data();
      info.cch += 1;
      if (GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info)) {
        title.assign(buffer.c_str());
      }
    }
    if (title.empty()) title = L"(без подписи)";

    zorcrate::Console::Out().Line(std::wstring(static_cast<size_t>(depth) * 2, L' ') +
                             title);

    if (info.hSubMenu != nullptr) {
      PrintMenu(info.hSubMenu, depth + 1);
    }
  }
}

}  // namespace

// Создаёт объект расширения напрямую, минуя оболочку: так видно,
// отвечает ли сам COM, если в меню команд не оказалось.
int Probe() {
  IExplorerCommand* command = nullptr;
  const HRESULT result =
      CoCreateInstance(kZorcrateCommandClsid, nullptr, CLSCTX_INPROC_SERVER,
                       IID_IExplorerCommand, reinterpret_cast<void**>(&command));
  wchar_t code[32];
  swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(result));
  if (FAILED(result) || command == nullptr) {
    zorcrate::Console::Out().Line(std::wstring(L"объект не создан: ") + code);
    return 1;
  }

  PWSTR title = nullptr;
  const HRESULT named = command->GetTitle(nullptr, &title);
  zorcrate::Console::Out().Line(
      std::wstring(L"объект создан, подпись: ") +
      (SUCCEEDED(named) && title != nullptr ? title : L"(нет)"));
  if (title != nullptr) CoTaskMemFree(title);
  command->Release();
  return 0;
}

// Строит меню нашим обработчиком напрямую, в обход оболочки: объект
// создаётся, в него передаётся то же выделение, что отдал бы Проводник,
// и у него запрашивается меню. Так видно, в ком дело, если в общем меню
// пункта нет.
int Direct(IShellFolder* folder, const std::vector<PITEMID_CHILD>& children) {
  IDataObject* data = nullptr;
  HRESULT result = folder->GetUIObjectOf(
      nullptr, static_cast<UINT>(children.size()),
      const_cast<PCUITEMID_CHILD*>(children.data()), IID_IDataObject, nullptr,
      reinterpret_cast<void**>(&data));
  if (FAILED(result) || data == nullptr) {
    zorcrate::Console::Out().Line(L"не удалось получить данные выделения");
    return 1;
  }

  wchar_t code[32];
  IShellExtInit* init = nullptr;
  result = CoCreateInstance(kZorcrateCommandClsid, nullptr, CLSCTX_INPROC_SERVER,
                            IID_IShellExtInit, reinterpret_cast<void**>(&init));
  if (FAILED(result) || init == nullptr) {
    swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(result));
    zorcrate::Console::Out().Line(std::wstring(L"IShellExtInit не получен: ") + code);
    return 1;
  }

  result = init->Initialize(nullptr, data, nullptr);
  swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(result));
  zorcrate::Console::Out().Line(std::wstring(L"Initialize: ") + code);

  IContextMenu* context = nullptr;
  result = init->QueryInterface(IID_IContextMenu,
                                reinterpret_cast<void**>(&context));
  if (FAILED(result) || context == nullptr) {
    swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(result));
    zorcrate::Console::Out().Line(std::wstring(L"IContextMenu не получен: ") + code);
    return 1;
  }

  HMENU menu = CreatePopupMenu();
  result = context->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL);
  swprintf(code, 32, L"0x%08lX", static_cast<unsigned long>(result));
  zorcrate::Console::Out().Line(std::wstring(L"QueryContextMenu: ") + code +
                           L", пунктов " +
                           std::to_wstring(GetMenuItemCount(menu)));
  PrintMenu(menu, 0);

  DestroyMenu(menu);
  context->Release();
  init->Release();
  data->Release();
  return 0;
}

int wmain(int argc, wchar_t** argv) {
  if (argc < 2) {
    zorcrate::Console::Err().Line(
        L"использование: zorcrate_shell_menu <путь...> | --probe");
    return 2;
  }

  const HRESULT started = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  if (FAILED(started)) {
    zorcrate::Console::Err().Line(L"не удалось начать работу с COM");
    return 1;
  }

  if (std::wstring(argv[1]) == L"--probe") {
    const int code = Probe();
    CoUninitialize();
    return code;
  }

  // Отдельный разбор: --direct строит меню нашим обработчиком, минуя
  // общий механизм оболочки.
  int first_path = 1;
  bool direct = false;
  if (std::wstring(argv[1]) == L"--direct") {
    direct = true;
    first_path = 2;
    if (argc < 3) {
      zorcrate::Console::Err().Line(L"использование: zorcrate_shell_menu --direct <путь>");
      return 2;
    }
  }

  // Все пути обязаны лежать в одной папке: объект меню выдаёт именно
  // она, для своих элементов. Так же устроен и Проводник — выделение в
  // нём всегда внутри одного окна.
  IShellFolder* folder = nullptr;
  std::vector<PITEMID_CHILD> children;
  std::vector<LPITEMIDLIST> owned;

  for (int i = first_path; i < argc; ++i) {
    LPITEMIDLIST full = nullptr;
    if (FAILED(SHParseDisplayName(argv[i], nullptr, &full, 0, nullptr))) {
      zorcrate::Console::Err().Line(std::wstring(L"не найден путь: ") + argv[i]);
      return 1;
    }
    owned.push_back(full);

    PCUITEMID_CHILD child = nullptr;
    IShellFolder* parent = nullptr;
    if (FAILED(SHBindToParent(full, IID_IShellFolder,
                              reinterpret_cast<void**>(&parent), &child))) {
      zorcrate::Console::Err().Line(L"не удалось найти папку элемента");
      return 1;
    }
    if (folder == nullptr) {
      folder = parent;
    } else {
      parent->Release();
    }
    children.push_back(const_cast<PITEMID_CHILD>(child));
  }

  if (direct) return Direct(folder, children);

  IContextMenu* context = nullptr;
  HRESULT result = folder->GetUIObjectOf(
      nullptr, static_cast<UINT>(children.size()),
      const_cast<PCUITEMID_CHILD*>(children.data()), IID_IContextMenu, nullptr,
      reinterpret_cast<void**>(&context));
  if (FAILED(result) || context == nullptr) {
    zorcrate::Console::Err().Line(L"не удалось получить меню элементов");
    return 1;
  }

  HMENU menu = CreatePopupMenu();
  result = context->QueryContextMenu(menu, 0, 1, 0x7FFF, CMF_NORMAL);
  if (FAILED(result)) {
    zorcrate::Console::Err().Line(L"не удалось собрать меню");
    return 1;
  }

  PrintMenu(menu, 0);

  DestroyMenu(menu);
  context->Release();
  folder->Release();
  for (LPITEMIDLIST item : owned) CoTaskMemFree(item);
  CoUninitialize();
  return 0;
}
