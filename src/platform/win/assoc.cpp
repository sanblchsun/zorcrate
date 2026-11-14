#include "platform/win/assoc.h"

#include <windows.h>

#include <shlobj.h>
#include <shlwapi.h>

#include "platform/win/fs.h"
#include "platform/win/icon_ids.h"
#include "platform/win/registry.h"

namespace zor::win {
namespace {

// Всё пишется в ветвь текущего пользователя: прав администратора не
// нужно, а настройки остальных не затрагиваются.
constexpr wchar_t kClasses[] = L"Software\\Classes\\";
constexpr wchar_t kApplication[] =
    L"Software\\Classes\\Applications\\zor-gui.exe";
constexpr wchar_t kCapabilities[] = L"Software\\Zor\\Capabilities";
constexpr wchar_t kRegistered[] = L"Software\\RegisteredApplications";
constexpr wchar_t kAppName[] = L"Zor";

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
  ZOR_UNUSED_OK(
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

// Можно ли назначить расширение нашему типу: оно либо не занято никем,
// либо занято уже нами.
bool CanClaim(const FormatAssociation& format) {
  if (HasUserChoice(format)) return false;
  const std::wstring type = AssignedType(format);
  return type.empty() || type == format.progid;
}

}  // namespace

const std::vector<FormatAssociation>& KnownFormats() {
  // Здесь только то, что Zor действительно открывает. Предлагать себя
  // для формата, который не читается, — худший вид навязчивости: файл
  // перестанет открываться вовсе.
  static const std::vector<FormatAssociation> formats = {
      {L".zip", L"Zor.zip", L"Архив ZIP", IDI_FORMAT_ZIP},
      {L".7z", L"Zor.7z", L"Архив 7z", IDI_FORMAT_7Z},
#ifdef ZOR_HAVE_UNRAR
      // Без чтения RAR предлагать себя для него нельзя: файл перестал бы
      // открываться вовсе.
      {L".rar", L"Zor.rar", L"Архив RAR", IDI_FORMAT_RAR},
#endif
      {L".tar", L"Zor.tar", L"Архив tar", IDI_FORMAT_TAR},
      {L".iso", L"Zor.iso", L"Образ ISO", IDI_FORMAT_ISO},
      {L".cab", L"Zor.cab", L"Архив CAB", IDI_FORMAT_CAB},
      {L".gz", L"Zor.gz", L"Сжатый файл GZ", IDI_FORMAT_GZ},
      {L".tgz", L"Zor.tgz", L"Архив tar.gz", IDI_FORMAT_GZ},
      {L".bz2", L"Zor.bz2", L"Сжатый файл BZ2", IDI_FORMAT_BZ2},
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

  const std::wstring gui = JoinPath(directory, L"zor-gui.exe");
  if (!PathExists(gui)) {
    return Fail(Error::kIoOpen,
                "рядом с программой нет zor-gui.exe (" + WideToUtf8(gui) +
                    "): архивы открывает и значки хранит он");
  }
  return gui;
}

Status RegisterFormats(const std::vector<const FormatAssociation*>& formats) {
  auto gui = GuiExecutablePath();
  if (!gui.ok()) return gui.status();
  return RegisterFormats(formats, gui.value());
}

Status RegisterFormats(const std::vector<const FormatAssociation*>& formats,
                       const std::wstring& path) {
  if (formats.empty()) {
    return Fail(Error::kInvalidArgument, "не указано ни одного формата");
  }
  if (!PathExists(path)) {
    return Fail(Error::kIoOpen, "нет " + WideToUtf8(path) +
                                    ": архивы открывает и значки хранит он");
  }
  const std::wstring command = OpenCommand(path);

  // Сведения о программе целиком. По ним Zor появляется в «Параметрах»,
  // в списке приложений по умолчанию: без этого раздела пользователь не
  // может назначить его обработчиком, даже если захочет.
  ZOR_RETURN_IF_ERROR(RegSetString(kCapabilities, L"ApplicationName", kAppName));
  ZOR_RETURN_IF_ERROR(RegSetString(kCapabilities, L"ApplicationDescription",
                               L"Простой бесплатный архиватор"));
  ZOR_RETURN_IF_ERROR(
      RegSetString(kCapabilities, L"ApplicationIcon", IconReference(path, IDI_ZOR)));
  ZOR_RETURN_IF_ERROR(RegSetString(kRegistered, kAppName, kCapabilities));

  // Сама программа в списке «Открыть с помощью».
  ZOR_RETURN_IF_ERROR(RegSetString(kApplication, L"FriendlyAppName", kAppName));
  ZOR_RETURN_IF_ERROR(RegSetString(std::wstring(kApplication) + L"\\DefaultIcon",
                               nullptr, IconReference(path, IDI_ZOR)));
  ZOR_RETURN_IF_ERROR(RegSetString(
      std::wstring(kApplication) + L"\\shell\\open\\command", nullptr, command));

  for (const FormatAssociation* format : formats) {
    const std::wstring progid = std::wstring(kClasses) + format->progid;
    ZOR_RETURN_IF_ERROR(RegSetString(progid, nullptr, format->title));
    ZOR_RETURN_IF_ERROR(RegSetString(progid, L"FriendlyTypeName", format->title));
    ZOR_RETURN_IF_ERROR(RegSetString(progid + L"\\DefaultIcon", nullptr,
                                 IconReference(path, format->icon)));
    ZOR_RETURN_IF_ERROR(
        RegSetString(progid + L"\\shell\\open\\command", nullptr, command));

    // Предложение, а не назначение: имя нашего типа добавляется в список
    // OpenWithProgids, а значение по умолчанию у расширения — то самое,
    // которым и назначается обработчик, — не трогается.
    ZOR_RETURN_IF_ERROR(
        RegSetString(std::wstring(kClasses) + format->extension +
                     L"\\OpenWithProgids",
                 format->progid, L""));
    ZOR_RETURN_IF_ERROR(RegSetString(std::wstring(kApplication) +
                                     L"\\SupportedTypes",
                                 format->extension, L""));
    ZOR_RETURN_IF_ERROR(RegSetString(std::wstring(kCapabilities) +
                                     L"\\FileAssociations",
                                 format->extension, format->progid));

    // Занимается только то, что никем не занято.
    //
    // Без этого значок формата не появится вовсе: Проводник рисует файл
    // значком того типа, который для расширения назначен, а список
    // «Открыть с помощью» на вид файла не влияет никак. Перехватывать
    // чужое нельзя — но и оставлять .7z безымянным файлом, который не
    // открывает никто, значило бы сделать работу наполовину.
    if (CanClaim(*format)) {
      ZOR_RETURN_IF_ERROR(RegSetString(std::wstring(kClasses) + format->extension,
                                   nullptr, format->progid));
    }
  }

  NotifyShellOfRegistryChange();
  return Status::Ok();
}

Status UnregisterFormats(const std::vector<const FormatAssociation*>& formats) {
  if (formats.empty()) {
    return Fail(Error::kInvalidArgument, "не указано ни одного формата");
  }

  for (const FormatAssociation* format : formats) {
    ZOR_UNUSED_OK(RegDeleteTreeW(
        HKEY_CURRENT_USER, (std::wstring(kClasses) + format->progid).c_str()));

    const std::wstring extension = std::wstring(kClasses) + format->extension;

    // Назначение снимается, только если назначены мы: расширение могло
    // с тех пор достаться другой программе, и отнимать его у неё — то
    // самое поведение, от которого мы и отказались.
    std::wstring assigned;
    if (RegGetString(HKEY_CURRENT_USER, extension, nullptr, &assigned) &&
        assigned == format->progid) {
      ZOR_UNUSED_OK(
          RegDeleteKeyValueW(HKEY_CURRENT_USER, extension.c_str(), nullptr));
    }

    ZOR_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER,
                                     (extension + L"\\OpenWithProgids").c_str(),
                                     format->progid));
    // Разделы удаляются, только если опустели: в них могли оказаться
    // записи других программ.
    RegDeleteEmptyKey(extension + L"\\OpenWithProgids");
    RegDeleteEmptyKey(extension);

    ZOR_UNUSED_OK(RegDeleteKeyValueW(
        HKEY_CURRENT_USER, (std::wstring(kApplication) + L"\\SupportedTypes").c_str(),
        format->extension));
    ZOR_UNUSED_OK(RegDeleteKeyValueW(
        HKEY_CURRENT_USER,
        (std::wstring(kCapabilities) + L"\\FileAssociations").c_str(),
        format->extension));
  }

  // Когда не осталось ни одного связанного расширения, убираются и
  // сведения о программе: иначе Zor останется в «Параметрах» пустой
  // строкой, которой ничего нельзя назначить.
  if (RegKeyIsEmpty(HKEY_CURRENT_USER,
                    std::wstring(kCapabilities) + L"\\FileAssociations")) {
    // RegDeleteTree с указанным именем раздела удаляет и сам раздел,
    // а не только его содержимое.
    ZOR_UNUSED_OK(RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Zor"));
    ZOR_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegistered, kAppName));
    ZOR_UNUSED_OK(RegDeleteTreeW(HKEY_CURRENT_USER, kApplication));
  }

  NotifyShellOfRegistryChange();
  return Status::Ok();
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
  // У незанятого расширения система назовёт обработчиком себя же, окно
  // выбора программы; показывать это как «открывает» было бы ложью.
  state.opens_now =
      IsClaimed(format) ? CurrentHandler(format.extension) : std::wstring();
  return state;
}

}  // namespace zor::win
