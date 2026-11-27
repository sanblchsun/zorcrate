// uninstall_main.cpp — удаление Zorcrate.
//
//   zorcrate-uninstall.exe            спросить и удалить
//   zorcrate-uninstall.exe /silent    удалить без вопросов
//   zorcrate-uninstall.exe /stage2 …  внутреннее: снос из временного каталога
//
// Отдельная маленькая программа, а не довод у zorcrate.exe, по трём причинам.
// В списке установленных программ должна стоять ссылка на что-то, что
// умеет ровно удаление, иначе кнопка «Удалить» запускает архиватор.
// Удалить саму себя на ходу нельзя — запущенный файл занят, — поэтому
// программа копируется в каталог временных файлов и доделывает работу
// оттуда; делать так с zorcrate.exe значило бы рисковать настоящей программой.
// И наконец, порядок снятия записей тот же, что при установке, но в
// обратную сторону: сначала записи текущего пользователя, потом машинные
// с правами администратора. Ветвь реестра у процесса с правами другая, и
// связь расширений он снял бы не у того, кто удаляет.

#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>

#include "platform/win/assoc.h"
#include "platform/win/fs.h"
#include "platform/win/install.h"
#include "platform/win/registry.h"
#include "shell/registration.h"

namespace {

using zorcrate::win::InstallScope;

enum : int {
  kExitOk = 0,
  kExitFailed = 1,
  kExitBadArguments = 2,
  kExitCancelled = 3,
};

struct Arguments {
  std::wstring directory;
  InstallScope scope = InstallScope::kAllUsers;
  bool scope_given = false;
  bool silent = false;
  bool stage2 = false;    // работаем из временного каталога
  bool elevated = false;  // нас уже перезапустили с правами
  bool bad = false;
  std::wstring complaint;
};

bool StartsWith(const std::wstring& text, const wchar_t* prefix) {
  const size_t length = wcslen(prefix);
  return text.size() >= length && text.compare(0, length, prefix) == 0;
}

Arguments ParseArguments() {
  Arguments result;
  int count = 0;
  LPWSTR* words = CommandLineToArgvW(GetCommandLineW(), &count);
  if (words == nullptr) return result;

  for (int i = 1; i < count; ++i) {
    const std::wstring word = words[i];
    if (word == L"/silent" || word == L"/S" || word == L"/s") {
      result.silent = true;
    } else if (word == L"/stage2") {
      result.stage2 = true;
    } else if (word == L"/elevated") {
      result.elevated = true;
    } else if (word == L"/all") {
      result.scope = InstallScope::kAllUsers;
      result.scope_given = true;
    } else if (word == L"/user") {
      result.scope = InstallScope::kCurrentUser;
      result.scope_given = true;
    } else if (StartsWith(word, L"/dir=")) {
      result.directory = word.substr(5);
    } else {
      result.bad = true;
      result.complaint = L"непонятный довод: " + word;
    }
  }
  LocalFree(words);
  return result;
}

// Что и откуда удалять. Главный источник — запись о программе; если её
// нет, остаётся собственное местоположение: установка могла быть
// повреждена, но мусор убрать всё равно надо.
void Locate(Arguments* arguments) {
  if (!arguments->directory.empty() && arguments->scope_given) return;

  zorcrate::win::Installation found;
  if (zorcrate::win::FindInstallation(&found)) {
    if (arguments->directory.empty()) arguments->directory = found.directory;
    if (!arguments->scope_given) {
      arguments->scope = found.scope;
      arguments->scope_given = true;
    }
    return;
  }

  if (arguments->directory.empty()) {
    arguments->directory = zorcrate::win::ProgramDirectory();
  }
  if (!arguments->scope_given) {
    // Под Program Files без прав всё равно ничего не удалить, значит это
    // установка для всех; остальное — своя.
    const std::wstring machine =
        zorcrate::win::DefaultDirectory(InstallScope::kAllUsers);
    const std::wstring parent = zorcrate::win::ParentDirectory(machine);
    arguments->scope = StartsWith(arguments->directory, parent.c_str())
                           ? InstallScope::kAllUsers
                           : InstallScope::kCurrentUser;
    arguments->scope_given = true;
  }
}

std::wstring StageArguments(const Arguments& arguments, bool elevated) {
  std::wstring text = L"/stage2";
  text += arguments.scope == InstallScope::kAllUsers ? L" /all" : L" /user";
  text += L" /dir=\"" + arguments.directory + L"\"";
  if (arguments.silent) text += L" /silent";
  if (elevated) text += L" /elevated";
  return text;
}

// Записи текущего пользователя. Снимаются до повышения прав: у процесса
// с правами ветвь пользователя уже другая.
void RemoveUserRecords(std::vector<std::wstring>* problems) {
  std::vector<const zorcrate::win::FormatAssociation*> formats;
  for (const zorcrate::win::FormatAssociation& format : zorcrate::win::KnownFormats()) {
    formats.push_back(&format);
  }
  const zorcrate::Status status = zorcrate::win::UnregisterFormats(formats);
  if (!status.ok()) {
    problems->push_back(L"связь расширений: " +
                        zorcrate::win::Utf8ToWide(status.message()));
  }

  const zorcrate::Status shortcut =
      zorcrate::win::RemoveStartMenuShortcut(InstallScope::kCurrentUser);
  if (!shortcut.ok()) {
    problems->push_back(zorcrate::win::Utf8ToWide(shortcut.message()));
  }
}

// Записи всей машины и сами файлы.
void RemoveMachineRecords(const Arguments& arguments,
                          zorcrate::win::RemovalReport* report,
                          std::vector<std::wstring>* problems) {
  if (zorcrate::shell::MenuRegistered()) {
    const zorcrate::Status status = zorcrate::shell::UnregisterMenu();
    if (!status.ok()) {
      problems->push_back(L"команды меню: " +
                          zorcrate::win::Utf8ToWide(status.message()));
    }
  }

  const zorcrate::Status record = zorcrate::win::UnregisterInstallation(arguments.scope);
  if (!record.ok()) problems->push_back(zorcrate::win::Utf8ToWide(record.message()));

  const zorcrate::Status shortcut =
      zorcrate::win::RemoveStartMenuShortcut(arguments.scope);
  if (!shortcut.ok()) {
    problems->push_back(zorcrate::win::Utf8ToWide(shortcut.message()));
  }

  const zorcrate::Status files =
      zorcrate::win::DeleteInstalledFiles(arguments.directory, report);
  if (!files.ok()) problems->push_back(zorcrate::win::Utf8ToWide(files.message()));

  zorcrate::win::NotifyShellOfRegistryChange();
}

std::wstring Describe(const zorcrate::win::RemovalReport& report,
                      const std::vector<std::wstring>& problems) {
  std::wstring text = L"Zorcrate удалён.";
  if (!report.busy.empty()) {
    // Занятые файлы каталог программы уже не держат: он убран. Но
    // сказать о них всё равно надо — файл ещё существует, и человек
    // вправе знать, где он и когда исчезнет.
    text += L"\n\nБыли заняты другим процессом (обычно Проводником):";
    for (const zorcrate::win::BusyFile& busy : report.busy) {
      text += L"\n" + busy.path;
      if (busy.moved_to.empty()) {
        text += busy.at_reboot
                    ? L"\n    будет удалён при перезагрузке"
                    : L"\n    удалить не удалось, сотрите его сами";
      } else if (busy.at_reboot) {
        text += L"\n    убран из каталога программы, "
                L"будет удалён при перезагрузке";
      } else {
        text += L"\n    убран в " + busy.moved_to;
      }
    }
  }
  if (!report.kept.empty()) {
    text += L"\n\nОставлено на месте — это не наши файлы:";
    for (const std::wstring& path : report.kept) text += L"\n" + path;
  }
  if (!problems.empty()) {
    text += L"\n\nНе получилось:";
    for (const std::wstring& problem : problems) text += L"\n" + problem;
  }
  return text;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
  Arguments arguments = ParseArguments();
  if (arguments.bad) {
    if (!arguments.silent) {
      MessageBoxW(nullptr, arguments.complaint.c_str(), L"Удаление Zorcrate",
                  MB_OK | MB_ICONWARNING);
    }
    return kExitBadArguments;
  }
  Locate(&arguments);

  if (arguments.directory.empty()) {
    if (!arguments.silent) {
      MessageBoxW(nullptr, L"Zorcrate не найден: удалять нечего.", L"Удаление Zorcrate",
                  MB_OK | MB_ICONINFORMATION);
    }
    return kExitFailed;
  }

  // ----------------------------------------------------------------------
  // Первый проход: в каталоге программы
  // ----------------------------------------------------------------------
  if (!arguments.stage2) {
    if (!arguments.silent) {
      const std::wstring question =
          L"Удалить Zorcrate из " + arguments.directory + L"?";
      if (MessageBoxW(nullptr, question.c_str(), L"Удаление Zorcrate",
                      MB_YESNO | MB_ICONQUESTION) != IDYES) {
        return kExitCancelled;
      }
    }

    // Записи этого пользователя снимаются здесь, до повышения прав.
    // Если что-то не вышло, сказать об этом может только этот проход:
    // второй идёт из временного каталога и о первом ничего не знает.
    std::vector<std::wstring> problems;
    RemoveUserRecords(&problems);
    if (!problems.empty() && !arguments.silent) {
      std::wstring text = L"Не сняты записи текущего пользователя:";
      for (const std::wstring& problem : problems) text += L"\n" + problem;
      MessageBoxW(nullptr, text.c_str(), L"Удаление Zorcrate",
                  MB_OK | MB_ICONWARNING);
    }

    const zorcrate::Status relaunch =
        zorcrate::win::RelaunchFromTemp(StageArguments(arguments, false));
    if (!relaunch.ok()) {
      if (!arguments.silent) {
        const std::wstring message = zorcrate::win::Utf8ToWide(relaunch.message());
        MessageBoxW(nullptr, message.c_str(), L"Удаление Zorcrate",
                    MB_OK | MB_ICONWARNING);
      }
      return kExitFailed;
    }
    return kExitOk;
  }

  // ----------------------------------------------------------------------
  // Второй проход: из временного каталога
  // ----------------------------------------------------------------------
  if (arguments.scope == InstallScope::kAllUsers && !zorcrate::win::Elevated()) {
    auto code = zorcrate::win::RunElevated(zorcrate::win::ExecutablePath(),
                                      StageArguments(arguments, true), nullptr);
    zorcrate::win::DeleteSelfLater();
    if (!code.ok()) {
      if (!arguments.silent) {
        const std::wstring message =
            zorcrate::win::Utf8ToWide(code.status().message());
        MessageBoxW(nullptr, message.c_str(), L"Удаление Zorcrate",
                    MB_OK | MB_ICONWARNING);
      }
      return code.status().code() == zorcrate::Error::kCancelled ? kExitCancelled
                                                            : kExitFailed;
    }
    return static_cast<int>(code.value());
  }

  zorcrate::win::RemovalReport report;
  std::vector<std::wstring> problems;
  RemoveMachineRecords(arguments, &report, &problems);

  // Копию из временного каталога удаляет только тот проход, который не
  // был перезапущен с правами: иначе один процесс стирал бы файл,
  // которым ещё пользуется другой.
  if (!arguments.elevated) zorcrate::win::DeleteSelfLater();

  if (!arguments.silent) {
    const std::wstring text = Describe(report, problems);
    MessageBoxW(nullptr, text.c_str(), L"Удаление Zorcrate",
                MB_OK | (problems.empty() ? MB_ICONINFORMATION
                                          : MB_ICONWARNING));
  }
  return problems.empty() ? kExitOk : kExitFailed;
}
