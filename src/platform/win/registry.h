// registry.h — короткие обёртки над реестром.
//
// Записи ведутся только в ветви текущего пользователя: прав
// администратора для этого не нужно, и настройки остальных не
// затрагиваются. Чтение бывает и из объединённой ветви — какой тип
// назначен расширению, видно только там.

#pragma once

#include <windows.h>

#include <cstdint>
#include <string>

#include "zorcrate/zorcrate_status.h"

namespace zorcrate::win {

// Записывает строку, создавая раздел. name == nullptr — значение по
// умолчанию раздела. Без указания ветви пишется в ветвь текущего
// пользователя; ветвь всей машины требует прав администратора.
Status RegSetString(HKEY root, const std::wstring& subkey,
                    const wchar_t* name, const std::wstring& value);
Status RegSetString(const std::wstring& subkey, const wchar_t* name,
                    const std::wstring& value);

// Читает строку. out может быть nullptr — тогда проверяется только
// наличие значения.
bool RegGetString(HKEY root, const std::wstring& subkey, const wchar_t* name,
                  std::wstring* out);

// Записывает число. Нужно там, где система ждёт именно DWORD: в записи
// о программе такие значения задают, можно ли её чинить и сколько места
// она занимает.
Status RegSetDword(HKEY root, const std::wstring& subkey, const wchar_t* name,
                   uint32_t value);

// Читает число. out может быть nullptr — тогда проверяется наличие.
bool RegGetDword(HKEY root, const std::wstring& subkey, const wchar_t* name,
                 uint32_t* out);

bool RegKeyExists(HKEY root, const std::wstring& subkey);
bool RegKeyExists(const std::wstring& subkey);

// Раздел без значений и без вложенных разделов. Несуществующий тоже
// считается пустым: вызывающему важно, есть ли там что-нибудь.
bool RegKeyIsEmpty(HKEY root, const std::wstring& subkey);

// Удаляет раздел, если он опустел. Нужно там, где в разделе могли
// оказаться записи других программ.
void RegDeleteEmptyKey(HKEY root, const std::wstring& subkey);
void RegDeleteEmptyKey(const std::wstring& subkey);

// Проводник держит значки, сведения о типах и список команд в своём кэше
// и о записи в реестр сам не узнаёт: без этого оповещения изменения
// появятся лишь после его перезапуска.
void NotifyShellOfRegistryChange();

}  // namespace zorcrate::win
