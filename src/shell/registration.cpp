#include "shell/registration.h"

#include <windows.h>

#include "platform/win/fs.h"
#include "platform/win/registry.h"
#include "shell/clsid.h"

namespace zorcrate::shell {
namespace {

using zorcrate::win::RegGetString;
using zorcrate::win::RegKeyExists;
using zorcrate::win::RegSetString;

// Всё пишется в ветвь всей машины, и это не прихоть.
//
// Обработчик меню — библиотека, которую Проводник загружает внутрь себя,
// и опознаватель её класса он ищет только в HKEY_LOCAL_MACHINE. Та же
// запись в ветви пользователя не действует: проверено на Windows 10
// 22H2 — библиотека не загружается вовсе, DllGetClassObject у неё никто
// не спрашивает. Записать её в ветвь машины — значит просить прав
// администратора, и обойти это нечем.
const HKEY kRoot = HKEY_LOCAL_MACHINE;

std::wstring ClassKey() {
  return std::wstring(L"Software\\Classes\\CLSID\\") + kZorcrateCommandClsidText;
}

// Где команда появляется. Звёздочка — любой файл, Directory — папка.
// Записи раздельные: Проводник ищет обработчики по типу того, на чём
// щёлкнули, и одной записи на оба случая не бывает.
//
// Раздел shellex, а не shell. Запись ExplorerCommandHandler под
// shell\<действие> описана как способ подключить IExplorerCommand, но
// старое меню — то, которое показывают Windows 10 и «Показать
// дополнительные параметры» в Windows 11 — её не читает: проверено, при
// ней объект создаётся, подпись у него спрашивают, а пункта в меню нет.
// Работает обработчик старого образца, через shellex. IExplorerCommand
// в библиотеке остаётся: он понадобится новому меню Windows 11, которое
// подключается иначе.
const wchar_t* const kHosts[] = {
    L"Software\\Classes\\*\\shellex\\ContextMenuHandlers\\",
    L"Software\\Classes\\Directory\\shellex\\ContextMenuHandlers\\",
};

std::wstring HostKey(const wchar_t* host) {
  return std::wstring(host) + kZorcrateVerbName;
}

// Хватает ли прав писать в ветвь машины.
bool Elevated() {
  HANDLE token = nullptr;
  if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
    return false;
  }
  TOKEN_ELEVATION elevation = {};
  DWORD size = sizeof(elevation);
  const bool known =
      GetTokenInformation(token, TokenElevation, &elevation,
                          sizeof(elevation), &size) != 0;
  CloseHandle(token);
  return known && elevation.TokenIsElevated != 0;
}

Status NeedAdministrator() {
  return Fail(Error::kInternal,
              "нужны права администратора: команды меню ставятся на всю "
              "машину, иначе Проводник их не увидит");
}

}  // namespace

Result<std::wstring> LibraryPath() {
  const std::wstring directory = zorcrate::win::ProgramDirectory();
  if (directory.empty()) {
    return Fail(Error::kInternal, "не удалось узнать путь к программе");
  }

  const std::wstring library = zorcrate::win::JoinPath(directory, L"zorcrate-shell.dll");
  if (!zorcrate::win::PathExists(library)) {
    return Fail(Error::kIoOpen,
                "рядом с программой нет zorcrate-shell.dll (" +
                    zorcrate::win::WideToUtf8(library) +
                    "): в ней и живут команды меню");
  }
  return library;
}

bool MenuRegistered() {
  if (!RegKeyExists(kRoot, ClassKey() + L"\\InprocServer32")) return false;
  for (const wchar_t* host : kHosts) {
    std::wstring handler;
    if (!RegGetString(kRoot, HostKey(host), nullptr, &handler) ||
        handler != kZorcrateCommandClsidText) {
      return false;
    }
  }
  return true;
}

Status RegisterMenu() {
  auto library = LibraryPath();
  if (!library.ok()) return library.status();
  return RegisterMenu(library.value());
}

Status RegisterMenu(const std::wstring& library) {
  if (!zorcrate::win::PathExists(library)) {
    return Fail(Error::kIoOpen, "нет " + zorcrate::win::WideToUtf8(library) +
                                    ": в ней и живут команды меню");
  }
  if (!Elevated()) return NeedAdministrator();

  const std::wstring clsid = ClassKey();
  ZORCRATE_RETURN_IF_ERROR(RegSetString(kRoot, clsid, nullptr, L"Zorcrate"));
  ZORCRATE_RETURN_IF_ERROR(
      RegSetString(kRoot, clsid + L"\\InprocServer32", nullptr, library));
  // Потоковая модель обязательна. Без неё система считает библиотеку
  // написанной для одного-единственного потока и обращается к ней через
  // посредника: меню работает, но с задержкой на каждый щелчок.
  ZORCRATE_RETURN_IF_ERROR(RegSetString(kRoot, clsid + L"\\InprocServer32",
                                   L"ThreadingModel", L"Apartment"));

  // Обработчик указывается значением по умолчанию раздела: так устроен
  // shellex, имя раздела при этом служит лишь для порядка в списке.
  for (const wchar_t* host : kHosts) {
    ZORCRATE_RETURN_IF_ERROR(
        RegSetString(kRoot, HostKey(host), nullptr, kZorcrateCommandClsidText));
  }

  zorcrate::win::NotifyShellOfRegistryChange();
  return Status::Ok();
}

Status UnregisterMenu() {
  if (!Elevated()) return NeedAdministrator();

  for (const wchar_t* host : kHosts) {
    ZORCRATE_UNUSED_OK(RegDeleteTreeW(kRoot, HostKey(host).c_str()));
    // Разделы ContextMenuHandlers и shellex могли быть созданы нами же.
    // Удаляются только опустевшие: туда пишут и другие программы.
    std::wstring key(host);
    while (!key.empty() && key.back() == L'\\') key.pop_back();
    for (int level = 0; level < 2; ++level) {
      zorcrate::win::RegDeleteEmptyKey(kRoot, key);
      const size_t slash = key.find_last_of(L'\\');
      if (slash == std::wstring::npos) break;
      key = key.substr(0, slash);
    }
  }
  ZORCRATE_UNUSED_OK(RegDeleteTreeW(kRoot, ClassKey().c_str()));

  zorcrate::win::NotifyShellOfRegistryChange();
  return Status::Ok();
}

}  // namespace zorcrate::shell
