// registration.h — установка и снятие команд Zor в меню Проводника.
//
// Сами команды живут в zor-shell.dll, которую Проводник загружает внутрь
// себя; здесь только записи в реестр, по которым он её находит. Записи
// ведутся в ветви текущего пользователя, прав администратора не нужно.

#pragma once

#include <string>

#include "zor/zor_status.h"

namespace zor::shell {

// Путь к zor-shell.dll рядом с запущенной программой.
Result<std::wstring> LibraryPath();

// Записаны ли команды сейчас.
bool MenuRegistered();

Status RegisterMenu();
Status UnregisterMenu();

}  // namespace zor::shell
