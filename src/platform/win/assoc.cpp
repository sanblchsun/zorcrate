#include "platform/win/assoc.h"

#include <windows.h>

#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include "platform/win/fs.h"
#include "platform/win/icon_ids.h"
#include "platform/win/registry.h"

namespace zorcrate::win {
namespace {

// Всё пишется в ветвь текущего пользователя: прав администратора не
// нужно, а настройки остальных не затрагиваются.
constexpr wchar_t kClasses[] = L"Software\\Classes\\";
constexpr wchar_t kApplication[] =
    L"Software\\Classes\\Applications\\zorcrate-gui.exe";
constexpr wchar_t kCapabilities[] = L"Software\\Zorcrate\\Capabilities";
constexpr wchar_t kRegistered[] = L"Software\\RegisteredApplications";
constexpr wchar_t kAppName[] = L"Zorcrate";
// Прежние назначения расширений: по значению на расширение, имя
// значения — само расширение. Наличие значения означает, что назначение
// менял Zorcrate; пустая строка — что до него расширение в этой ветви не
// было назначено никому.
constexpr wchar_t kBackup[] = L"Software\\Zorcrate\\Associations";

std::wstring IconReference(const std::wstring& gui, int icon) {
  // Отрицательное число — номер ресурса, а не порядковый номер значка
  // в файле. Порядковый сместился бы от добавления любого другого
  // значка, и Проводник стал бы рисовать архивы чем попало.
  return gui + L",-" + std::to_wstring(icon);
}

std::wstring OpenCommand(const std::wstring& gui) {
  return L"\"" + gui + L"\" \"%1\"";
}

// Название программы, которая открывает такие файлы, глазами системы.
// Осмысленно только для занятого расширения: у свободного система
// назовёт обработчиком себя же, см. IsClaimed.
std::wstring CurrentHandler(const wchar_t* extension) {
  wchar_t buffer[512];
  DWORD size = static_cast<DWORD>(sizeof(buffer) / sizeof(buffer[0]));
  if (AssocQueryStringW(ASSOCF_NONE, ASSOCSTR_FRIENDLYAPPNAME, extension,
                        nullptr, buffer, &size) != S_OK) {
    return std::wstring();
  }
  return buffer;
}

// Какому типу файла назначено расширение сейчас. Пусто — никакому.
//
// Сперва читается своя ветвь, потом объединённая HKEY_CLASSES_ROOT.
// Только объединённую читать нельзя: wine её не сводит, и проверка
// переставала видеть собственную же запись. Только свою — тоже:
// назначение может быть сделано на всю машину, и тогда запись в ветвь
// пользователя перекрыла бы его, то есть как раз перехватила.
std::wstring AssignedType(const FormatAssociation& format) {
  std::wstring type;
  if (RegGetString(HKEY_CURRENT_USER, std::wstring(kClasses) + format.extension,
               nullptr, &type) &&
      !type.empty()) {
    return type;
  }
  type.clear();
  ZORCRATE_UNUSED_OK(
      RegGetString(HKEY_CLASSES_ROOT, format.extension, nullptr, &type));
  return type;
}

// Выбирал ли пользователь, чем открывать такие файлы. Его выбор старше
// всего остального.
bool HasUserChoice(const FormatAssociation& format) {
  const std::wstring choice =
      std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer"
                   L"\\FileExts\\") +
      format.extension + L"\\UserChoice";
  return RegGetString(HKEY_CURRENT_USER, choice, L"ProgId", nullptr);
}

// Занято ли расширение кем-то: есть выбор пользователя или назначен тип
// файла.
//
// Спрашивать об этом систему — AssocQueryString — нельзя. На расширение,
// которым не занимается никто, она отвечает «Выбор приложения»: это
// встроенное окно «Каким образом вы хотите открыть этот файл?», и по
// такому ответу свободных расширений не бывает вовсе.
bool IsClaimed(const FormatAssociation& format) {
  return HasUserChoice(format) || !AssignedType(format).empty();
}

// Что назначено расширению в ветви текущего пользователя — ровно то
// значение, которое мы перебиваем и обязаны вернуть при отмене.
// Отдельно от AssignedType: та смотрит ещё и в ветвь всей машины, а
// вернуть мы можем только своё.
std::wstring OwnAssignedType(const FormatAssociation& format) {
  std::wstring type;
  ZORCRATE_UNUSED_OK(RegGetString(HKEY_CURRENT_USER,
                             std::wstring(kClasses) + format.extension, nullptr,
                             &type));
  return type;
}

// Ведёт ли записанная команда открытия на этот самый файл.
//
// Сравнивается только путь в кавычках, а не вся строка: остальное в
// команде может меняться от выпуска к выпуску, и тогда своя же запись
// выглядела бы чужой.
bool CommandPointsAt(const std::wstring& command, const std::wstring& path) {
  if (command.size() < 2 || command[0] != L'"') return false;
  const size_t end = command.find(L'"', 1);
  if (end == std::wstring::npos) return false;
  const std::wstring quoted = command.substr(1, end - 1);
  return CompareStringOrdinal(quoted.c_str(), -1, path.c_str(), -1, TRUE) ==
         CSTR_EQUAL;
}

// Записи о самой программе: раздел в «Параметрах» Windows и строка в
// списке «Открыть с помощью». От формата они не зависят, зато зависят
// от пути, поэтому переписываются целиком при каждом обращении —
// программу могли перенести или переустановить в другой каталог.
Status WriteApplicationRecords(const std::wstring& path) {
  ZORCRATE_RETURN_IF_ERROR(RegSetString(kCapabilities, L"ApplicationName", kAppName));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(kCapabilities, L"ApplicationDescription",
                               L"Простой бесплатный архиватор"));
  ZORCRATE_RETURN_IF_ERROR(
      RegSetString(kCapabilities, L"ApplicationIcon", IconReference(path, IDI_ZORCRATE)));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(kRegistered, kAppName, kCapabilities));

  ZORCRATE_RETURN_IF_ERROR(RegSetString(kApplication, L"FriendlyAppName", kAppName));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(std::wstring(kApplication) + L"\\DefaultIcon",
                               nullptr, IconReference(path, IDI_ZORCRATE)));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(
      std::wstring(kApplication) + L"\\shell\\open\\command", nullptr,
      OpenCommand(path)));
  return Status::Ok();
}

// Записи об одном формате: наш тип файла с названием, значком и
// командой открытия, плюс строка в списке «Открыть с помощью».
//
// Назначения расширения здесь нет и быть не должно. Эти записи сами по
// себе ничего не отнимают: они описывают, чем Zorcrate может открыть файл, а
// не чем тот открывается. Поэтому их и можно переписывать при обновлении
// программы, не спрашивая ни о чём заново.
Status WriteFormatRecords(const std::wstring& path,
                          const FormatAssociation& format) {
  const std::wstring progid = std::wstring(kClasses) + format.progid;
  ZORCRATE_RETURN_IF_ERROR(RegSetString(progid, nullptr, format.title));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(progid, L"FriendlyTypeName", format.title));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(progid + L"\\DefaultIcon", nullptr,
                               IconReference(path, format.icon)));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(progid + L"\\shell\\open\\command", nullptr,
                               OpenCommand(path)));

  // Zorcrate в списке «Открыть с помощью» для этого расширения. Нужно и
  // тогда, когда расширение достанется нам целиком: из этого списка
  // человек выбирает, чем открыть файл в обход назначенного типа.
  ZORCRATE_RETURN_IF_ERROR(
      RegSetString(std::wstring(kClasses) + format.extension +
                   L"\\OpenWithProgids",
               format.progid, L""));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(std::wstring(kApplication) +
                                   L"\\SupportedTypes",
                               format.extension, L""));
  ZORCRATE_RETURN_IF_ERROR(RegSetString(std::wstring(kCapabilities) +
                                   L"\\FileAssociations",
                               format.extension, format.progid));
  return Status::Ok();
}

}  // namespace

const std::vector<FormatAssociation>& KnownFormats() {
  // Здесь только то, что Zorcrate действительно открывает. Предлагать себя
  // для формата, который не читается, — худший вид навязчивости: файл
  // перестанет открываться вовсе.
  static const std::vector<FormatAssociation> formats = {
      {L".zip", L"Zorcrate.zip", L"Архив ZIP", IDI_FORMAT_ZIP},
      {L".7z", L"Zorcrate.7z", L"Архив 7z", IDI_FORMAT_7Z},
#ifdef ZORCRATE_HAVE_UNRAR
      // Без чтения RAR предлагать себя для него нельзя: файл перестал бы
      // открываться вовсе.
      {L".rar", L"Zorcrate.rar", L"Архив RAR", IDI_FORMAT_RAR},
#endif
      {L".tar", L"Zorcrate.tar", L"Архив tar", IDI_FORMAT_TAR},
      {L".iso", L"Zorcrate.iso", L"Образ ISO", IDI_FORMAT_ISO},
      {L".cab", L"Zorcrate.cab", L"Архив CAB", IDI_FORMAT_CAB},
      {L".gz", L"Zorcrate.gz", L"Сжатый файл GZ", IDI_FORMAT_GZ},
      {L".tgz", L"Zorcrate.tgz", L"Архив tar.gz", IDI_FORMAT_TGZ},
      {L".bz2", L"Zorcrate.bz2", L"Сжатый файл BZ2", IDI_FORMAT_BZ2},
  };
  return formats;
}

const FormatAssociation* FindFormat(const std::wstring& extension) {
  std::wstring wanted = extension;
  if (!wanted.empty() && wanted[0] != L'.') wanted.insert(wanted.begin(), L'.');
  for (wchar_t& symbol : wanted) {
    if (symbol >= L'A' && symbol <= L'Z') {
      symbol = static_cast<wchar_t>(symbol - L'A' + L'a');
    }
  }
  for (const FormatAssociation& format : KnownFormats()) {
    if (wanted == format.extension) return &format;
  }
  return nullptr;
}

Result<std::wstring> GuiExecutablePath() {
  const std::wstring directory = ProgramDirectory();
  if (directory.empty()) {
    return Fail(Error::kInternal, "не удалось узнать путь к программе");
  }

  const std::wstring gui = JoinPath(directory, L"zorcrate-gui.exe");
  if (!PathExists(gui)) {
    return Fail(Error::kIoOpen,
                "рядом с программой нет zorcrate-gui.exe (" + WideToUtf8(gui) +
                    "): архивы открывает и значки хранит он");
  }
  return gui;
}

Status RegisterFormats(const std::vector<const FormatAssociation*>& formats,
                       RegisterReport* report) {
  auto gui = GuiExecutablePath();
  if (!gui.ok()) return gui.status();
  return RegisterFormats(formats, gui.value(), report);
}

Status RegisterFormats(const std::vector<const FormatAssociation*>& formats,
                       const std::wstring& path, RegisterReport* report) {
  if (report != nullptr) report->kept_by_user.clear();

  if (formats.empty()) {
    return Fail(Error::kInvalidArgument, "не указано ни одного формата");
  }
  if (!PathExists(path)) {
    return Fail(Error::kIoOpen, "нет " + WideToUtf8(path) +
                                    ": архивы открывает и значки хранит он");
  }
  ZORCRATE_RETURN_IF_ERROR(WriteApplicationRecords(path));

  for (const FormatAssociation* format : formats) {
    ZORCRATE_RETURN_IF_ERROR(WriteFormatRecords(path, *format));

    // Собственно связь: расширение назначается нашему типу файла.
    //
    // Ради этого всё и делается. Значок Проводник берёт у назначенного
    // типа, и двойным щелчком открывает его же; список «Открыть с
    // помощью» на вид файла не влияет никак.
    //
    // Единственное, перед чем мы отступаем, — выбор, сделанный
    // человеком в «Параметрах». Он хранится в UserChoice с проверочной
    // подписью, старше любой записи в реестре, и подделывать его мы не
    // станем. Расширение при этом остаётся связанным наполовину: Zorcrate
    // в списке есть, открывать не открывает; об этом и сообщается.
    if (HasUserChoice(*format)) {
      if (report != nullptr) {
        report->kept_by_user.push_back(format->extension);
      }
      continue;
    }

    const std::wstring previous = OwnAssignedType(*format);
    if (previous != format->progid) {
      // Прежнее значение запоминается до записи своего: иначе отменить
      // связь можно было бы только стиранием, а стирание — не то же
      // самое, что возврат к тому, что было.
      ZORCRATE_RETURN_IF_ERROR(
          RegSetString(kBackup, format->extension, previous));
      ZORCRATE_RETURN_IF_ERROR(RegSetString(
          std::wstring(kClasses) + format->extension, nullptr,
          format->progid));
    }
  }

  NotifyShellOfRegistryChange();
  return Status::Ok();
}

Status RefreshFormats(const std::wstring& path, RefreshScope scope,
                      std::vector<std::wstring>* refreshed) {
  if (refreshed != nullptr) refreshed->clear();
  if (!PathExists(path)) {
    return Fail(Error::kIoOpen, "нет " + WideToUtf8(path) +
                                    ": архивы открывает и значки хранит он");
  }
  const std::wstring command = OpenCommand(path);

  // Берутся те форматы, для которых наш тип файла уже заведён, — то
  // есть ровно те, что человек когда-то связал сам. Ничего нового тут
  // не появляется: формат, которого в списке нет, так и останется
  // несвязанным.
  std::vector<const FormatAssociation*> stale;
  for (const FormatAssociation& format : KnownFormats()) {
    const std::wstring progid = std::wstring(kClasses) + format.progid;
    std::wstring recorded;
    if (!RegGetString(HKEY_CURRENT_USER, progid + L"\\shell\\open\\command",
                      nullptr, &recorded)) {
      continue;   // формат не связан — не наше дело
    }
    if (scope == RefreshScope::kThisCopyOnly &&
        !CommandPointsAt(recorded, path)) {
      continue;   // запись ведёт на другую копию программы
    }

    std::wstring icon;
    std::wstring title;
    ZORCRATE_UNUSED_OK(RegGetString(HKEY_CURRENT_USER, progid + L"\\DefaultIcon",
                               nullptr, &icon));
    ZORCRATE_UNUSED_OK(RegGetString(HKEY_CURRENT_USER, progid, nullptr, &title));
    if (recorded == command && icon == IconReference(path, format.icon) &&
        title == format.title) {
      continue;   // и так верно
    }
    stale.push_back(&format);
  }
  if (stale.empty()) return Status::Ok();

  ZORCRATE_RETURN_IF_ERROR(WriteApplicationRecords(path));
  for (const FormatAssociation* format : stale) {
    ZORCRATE_RETURN_IF_ERROR(WriteFormatRecords(path, *format));
    if (refreshed != nullptr) refreshed->push_back(format->extension);
  }

  NotifyShellOfRegistryChange();
  return Status::Ok();
}

Status UnregisterFormats(const std::vector<const FormatAssociation*>& formats) {
  if (formats.empty()) {
    return Fail(Error::kInvalidArgument, "не указано ни одного формата");
  }

  for (const FormatAssociation* format : formats) {
    ZORCRATE_UNUSED_OK(RegDeleteTreeW(
        HKEY_CURRENT_USER, (std::wstring(kClasses) + format->progid).c_str()));

    const std::wstring extension = std::wstring(kClasses) + format->extension;

    // Назначение снимается, только если назначены мы: расширение могло
    // с тех пор достаться другой программе, и отнимать его у неё — то
    // самое поведение, от которого мы и отказались.
    std::wstring assigned;
    if (RegGetString(HKEY_CURRENT_USER, extension, nullptr, &assigned) &&
        assigned == format->progid) {
      std::wstring previous;
      const bool remembered = RegGetString(HKEY_CURRENT_USER, kBackup,
                                           format->extension, &previous);
      if (remembered && !previous.empty()) {
        // Было назначено другой программе — возвращаем ей.
        ZORCRATE_UNUSED_OK(RegSetString(extension, nullptr, previous));
      } else {
        // Не было назначено никому в этой ветви: стираем своё, и
        // расширение снова достаётся записи для всей машины, если она
        // есть.
        ZORCRATE_UNUSED_OK(
            RegDeleteKeyValueW(HKEY_CURRENT_USER, extension.c_str(), nullptr));
      }
    }
    ZORCRATE_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER, kBackup,
                                     format->extension));

    ZORCRATE_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER,
                                     (extension + L"\\OpenWithProgids").c_str(),
                                     format->progid));
    // Разделы удаляются, только если опустели: в них могли оказаться
    // записи других программ.
    RegDeleteEmptyKey(extension + L"\\OpenWithProgids");
    RegDeleteEmptyKey(extension);

    ZORCRATE_UNUSED_OK(RegDeleteKeyValueW(
        HKEY_CURRENT_USER, (std::wstring(kApplication) + L"\\SupportedTypes").c_str(),
        format->extension));
    ZORCRATE_UNUSED_OK(RegDeleteKeyValueW(
        HKEY_CURRENT_USER,
        (std::wstring(kCapabilities) + L"\\FileAssociations").c_str(),
        format->extension));
  }

  // Когда не осталось ни одного связанного расширения, убираются и
  // сведения о программе: иначе Zorcrate останется в «Параметрах» пустой
  // строкой, которой ничего нельзя назначить.
  if (RegKeyIsEmpty(HKEY_CURRENT_USER,
                    std::wstring(kCapabilities) + L"\\FileAssociations")) {
    // Удаляются только сведения о связях. Раздел Software\\Zorcrate целиком
    // сносить нельзя: в нём лежит ещё и выбор оформления, а человек,
    // отменивший связь расширений, о тёмной теме не просил.
    ZORCRATE_UNUSED_OK(RegDeleteTreeW(HKEY_CURRENT_USER, kCapabilities));
    ZORCRATE_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegistered, kAppName));
    ZORCRATE_UNUSED_OK(RegDeleteTreeW(HKEY_CURRENT_USER, kApplication));
  }
  RegDeleteEmptyKey(kBackup);

  NotifyShellOfRegistryChange();
  return Status::Ok();
}

void OpenDefaultAppsSettings() {
  // Адрес раздела задан самой Windows; на системах до Windows 10 его
  // нет, и ShellExecute просто ничего не откроет.
  ZORCRATE_UNUSED_OK(reinterpret_cast<INT_PTR>(ShellExecuteW(
      nullptr, L"open", L"ms-settings:defaultapps", nullptr, nullptr,
      SW_SHOWNORMAL)));
}

Result<AssociationState> QueryFormat(const FormatAssociation& format) {
  AssociationState state;
  state.registered = RegKeyExists(std::wstring(kClasses) + format.progid +
                               L"\\shell\\open\\command");
  state.offered = RegGetString(HKEY_CURRENT_USER,
                           std::wstring(kClasses) + format.extension +
                               L"\\OpenWithProgids",
                           format.progid, nullptr);

  state.is_default = AssignedType(format) == format.progid;
  state.user_choice = HasUserChoice(format);
  // У незанятого расширения система назовёт обработчиком себя же, окно
  // выбора программы; показывать это как «открывает» было бы ложью.
  state.opens_now =
      IsClaimed(format) ? CurrentHandler(format.extension) : std::wstring();
  return state;
}

}  // namespace zorcrate::win
