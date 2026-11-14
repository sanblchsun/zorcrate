// install.h — установка, обновление и удаление Zor.
//
// Установщик у Zor свой, а не собранный чужим средством. Причина та же,
// по которой пишутся сами форматы: установщик — это первое, что видит
// человек, и именно на этом шаге архиваторы ставят то, чего никто не
// просил. Чужое средство пришлось бы или нести в поставке, или требовать
// от сборщика, а объяснять, почему в установщике оказался ещё чей-то код,
// нечем.
//
// Здесь только то, что нужно обеим сторонам — установщику и программе
// удаления: записи в реестре, ярлык, права, снос поставленных файлов.
// Сами файлы распаковывает установщик, см. src/setup.
//
// Разделение ветвей реестра здесь принципиально. Установка для всех
// пользователей требует прав администратора, а права получает отдельный
// процесс — и его ветвь текущего пользователя уже не та. Поэтому связь
// расширений (ветвь пользователя) выполняется без повышения прав, до или
// после машинной части, но никогда внутри неё.

#pragma once

#include <windows.h>

#include <string>
#include <vector>

#include "zor/zor_status.h"

namespace zor::win {

// Для кого ставится программа.
enum class InstallScope {
  kAllUsers,     // Program Files, записи для всей машины, нужны права
  kCurrentUser,  // AppData\Local\Programs, прав не нужно
};

struct InstallOptions {
  InstallScope scope = InstallScope::kAllUsers;
  std::wstring directory;   // пусто — значение DefaultDirectory
  bool associate = true;    // связать расширения (ветвь пользователя)
  bool shell_menu = true;   // команды в меню Проводника (вся машина)
  bool start_menu = true;   // ярлык в меню «Пуск»
};

// Куда ставить по умолчанию.
std::wstring DefaultDirectory(InstallScope scope);

// Сведения о поставленной копии.
struct Installation {
  InstallScope scope = InstallScope::kAllUsers;
  std::wstring directory;
  std::wstring version;
};

// Ищет поставленную копию: сначала запись для всей машины, потом свою.
bool FindInstallation(Installation* out);

// --------------------------------------------------------------------------
// Список поставленных файлов
// --------------------------------------------------------------------------
//
// Кладётся рядом с программой при установке и читается при удалении.
// Без него пришлось бы сносить каталог целиком, а в каталоге программы
// может лежать что угодно ещё — хотя бы архив, который человек положил
// туда сам. Удаляется ровно то, что было поставлено.

Status WriteInstalledList(const std::wstring& directory,
                          const std::vector<std::wstring>& relative_paths);
Result<std::vector<std::wstring>> ReadInstalledList(
    const std::wstring& directory);

// --------------------------------------------------------------------------
// Запись для «Программ и компонентов»
// --------------------------------------------------------------------------

Status RegisterInstallation(const InstallOptions& options,
                            const std::wstring& version);
Status UnregisterInstallation(InstallScope scope);

// --------------------------------------------------------------------------
// Ярлык в меню «Пуск»
// --------------------------------------------------------------------------

Result<std::wstring> StartMenuShortcutPath(InstallScope scope);
Status CreateStartMenuShortcut(const InstallOptions& options);
Status RemoveStartMenuShortcut(InstallScope scope);

// --------------------------------------------------------------------------
// Снос файлов
// --------------------------------------------------------------------------

struct RemovalReport {
  size_t deleted = 0;
  // Заняты другим процессом — помечены к удалению при перезагрузке.
  std::vector<std::wstring> locked;
  // Не из нашего списка — оставлены на месте вместе с каталогом.
  std::vector<std::wstring> kept;
};

Status DeleteInstalledFiles(const std::wstring& directory,
                            RemovalReport* report);

// --------------------------------------------------------------------------
// Права и перезапуск
// --------------------------------------------------------------------------

std::wstring ExecutablePath();

bool Elevated();

// Запускает программу с правами администратора и ждёт её завершения.
// Согласие спрашивает система; отказ даёт kCancelled.
Result<DWORD> RunElevated(const std::wstring& exe,
                          const std::wstring& arguments, HWND parent);

// Копирует запущенную программу в каталог временных файлов и запускает
// копию с указанными доводами.
//
// Нужно программе удаления: снести каталог, в котором она сама и лежит,
// на ходу нельзя — запущенный файл занят. Копия сносит оригинал и затем
// убирает себя, см. DeleteSelfLater.
Status RelaunchFromTemp(const std::wstring& arguments);

// Удаляет запущенную программу после её завершения. Сделать это самой
// ей нечем: пока процесс жив, файл занят.
void DeleteSelfLater();

// Помечает файл к удалению при следующей перезагрузке. Нужно для
// zor-shell.dll: пока она загружена в Проводник, файл занят, а
// перезапускать Проводник за человека мы не вправе.
bool DeleteOnReboot(const std::wstring& path);

}  // namespace zor::win
