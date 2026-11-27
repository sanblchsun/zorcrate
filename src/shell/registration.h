// registration.h — установка и снятие команд Zorcrate в меню Проводника.
//
// Сами команды живут в zorcrate-shell.dll, которую Проводник загружает внутрь
// себя; здесь только записи в реестр, по которым он её находит. Записи
// ведутся в ветви всей машины — в ветви пользователя Проводник их не
// читает, проверено, — и поэтому требуют прав администратора.

#pragma once

#include <string>

#include "zorcrate/zorcrate_status.h"

namespace zorcrate::shell {

// Путь к zorcrate-shell.dll рядом с запущенной программой.
Result<std::wstring> LibraryPath();

// Записаны ли команды сейчас.
bool MenuRegistered();

Status RegisterMenu();

// То же, но для указанной библиотеки. Нужно установщику: он сам лежит в
// другом месте, а записать должен путь к той копии, которую поставил.
Status RegisterMenu(const std::wstring& library_path);

Status UnregisterMenu();

}  // namespace zorcrate::shell
