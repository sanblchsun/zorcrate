// registration.h — установка и снятие команд Zor в меню Проводника.
//
// Сами команды живут в zor-shell.dll, которую Проводник загружает внутрь
// себя; здесь только записи в реестр, по которым он её находит. Записи
// ведутся в ветви всей машины — в ветви пользователя Проводник их не
// читает, проверено, — и поэтому требуют прав администратора.

#pragma once

#include <string>

#include "zor/zor_status.h"

namespace zor::shell {

// Путь к zor-shell.dll рядом с запущенной программой.
Result<std::wstring> LibraryPath();

// Записаны ли команды сейчас.
bool MenuRegistered();

Status RegisterMenu();

// То же, но для указанной библиотеки. Нужно установщику: он сам лежит в
// другом месте, а записать должен путь к той копии, которую поставил.
Status RegisterMenu(const std::wstring& library_path);

Status UnregisterMenu();

}  // namespace zor::shell
