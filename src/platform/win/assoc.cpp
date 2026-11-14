#include "platform/win/assoc.h"

#include <windows.h>

#include <shlobj.h>
#include <shlwapi.h>

#include "platform/win/fs.h"
#include "platform/win/icon_ids.h"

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

Status RegistryError(const char* what, const std::wstring& subkey,
                     LSTATUS code) {
  return Fail(Error::kInternal,
              std::string(what) + " HKCU\\" + WideToUtf8(subkey) + ": ошибка " +
                  std::to_string(code));
}

// Записывает строку; name == nullptr — значение по умолчанию раздела.
Status SetValue(const std::wstring& subkey, const wchar_t* name,
                const std::wstring& value) {
  HKEY key = nullptr;
  LSTATUS code =
      RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr,
                      REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key,
                      nullptr);
  if (code != ERROR_SUCCESS) return RegistryError("не создан раздел", subkey, code);

  const DWORD bytes =
      static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
  code = RegSetValueExW(key, name, 0, REG_SZ,
                        reinterpret_cast<const BYTE*>(value.c_str()), bytes);
  RegCloseKey(key);
  if (code != ERROR_SUCCESS) {
    return RegistryError("не записано значение в", subkey, code);
  }
  return Status::Ok();
}

bool GetValue(HKEY root, const std::wstring& subkey, const wchar_t* name,
              std::wstring* out) {
  DWORD bytes = 0;
  if (RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr,
                   &bytes) != ERROR_SUCCESS) {
    return false;
  }
  std::wstring buffer(bytes / sizeof(wchar_t) + 1, L'\0');
  if (RegGetValueW(root, subkey.c_str(), name, RRF_RT_REG_SZ, nullptr,
                   buffer.data(), &bytes) != ERROR_SUCCESS) {
    return false;
  }
  buffer.resize(wcslen(buffer.c_str()));
  if (out != nullptr) *out = buffer;
  return true;
}

bool KeyExists(const std::wstring& subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return false;
  }
  RegCloseKey(key);
  return true;
}

// Раздел без значений и без вложенных разделов. Нужно при отмене связи:
// в «.zip» могли оказаться настройки других программ, и удалять его
// целиком нельзя — только опустевший.
bool KeyIsEmpty(const std::wstring& subkey) {
  HKEY key = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &key) !=
      ERROR_SUCCESS) {
    return true;  // раздела нет — считаем пустым
  }
  DWORD subkeys = 0;
  DWORD values = 0;
  const LSTATUS code =
      RegQueryInfoKeyW(key, nullptr, nullptr, nullptr, &subkeys, nullptr,
                       nullptr, &values, nullptr, nullptr, nullptr, nullptr);
  RegCloseKey(key);
  return code == ERROR_SUCCESS && subkeys == 0 && values == 0;
}

void DeleteEmptyKey(const std::wstring& subkey) {
  if (KeyIsEmpty(subkey)) {
    ZOR_UNUSED_OK(RegDeleteKeyW(HKEY_CURRENT_USER, subkey.c_str()));
  }
}

// Проводник держит значки и сведения о типах в своём кэше и о записи в
// реестр сам не узнаёт: без этого вызова значок появится лишь после
// перезапуска Проводника.
void NotifyChanged() {
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST | SHCNF_FLUSH, nullptr,
                 nullptr);
}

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
  if (GetValue(HKEY_CURRENT_USER, std::wstring(kClasses) + format.extension,
               nullptr, &type) &&
      !type.empty()) {
    return type;
  }
  type.clear();
  ZOR_UNUSED_OK(
      GetValue(HKEY_CLASSES_ROOT, format.extension, nullptr, &type));
  return type;
}

// Выбирал ли пользователь, чем открывать такие файлы. Его выбор старше
// всего остального.
bool HasUserChoice(const FormatAssociation& format) {
  const std::wstring choice =
      std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer"
                   L"\\FileExts\\") +
      format.extension + L"\\UserChoice";
  return GetValue(HKEY_CURRENT_USER, choice, L"ProgId", nullptr);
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
      {L".rar", L"Zor.rar", L"Архив RAR", IDI_FORMAT_RAR},
      {L".tar", L"Zor.tar", L"Архив tar", IDI_FORMAT_TAR},
      {L".iso", L"Zor.iso", L"Образ ISO", IDI_FORMAT_ISO},
      {L".cab", L"Zor.cab", L"Архив CAB", IDI_FORMAT_CAB},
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
  std::wstring buffer(MAX_PATH, L'\0');
  for (;;) {
    const DWORD written = GetModuleFileNameW(nullptr, buffer.data(),
                                             static_cast<DWORD>(buffer.size()));
    if (written == 0) {
      return Fail(Error::kInternal, "не удалось узнать путь к программе");
    }
    if (written < buffer.size()) {
      buffer.resize(written);
      break;
    }
    buffer.resize(buffer.size() * 2);
  }

  const std::wstring gui = JoinPath(ParentDirectory(buffer), L"zor-gui.exe");
  if (!PathExists(gui)) {
    return Fail(Error::kIoOpen,
                "рядом с программой нет zor-gui.exe (" + WideToUtf8(gui) +
                    "): архивы открывает и значки хранит он");
  }
  return gui;
}

Status RegisterFormats(const std::vector<const FormatAssociation*>& formats) {
  if (formats.empty()) {
    return Fail(Error::kInvalidArgument, "не указано ни одного формата");
  }

  auto gui = GuiExecutablePath();
  if (!gui.ok()) return gui.status();
  const std::wstring& path = gui.value();
  const std::wstring command = OpenCommand(path);

  // Сведения о программе целиком. По ним Zor появляется в «Параметрах»,
  // в списке приложений по умолчанию: без этого раздела пользователь не
  // может назначить его обработчиком, даже если захочет.
  ZOR_RETURN_IF_ERROR(SetValue(kCapabilities, L"ApplicationName", kAppName));
  ZOR_RETURN_IF_ERROR(SetValue(kCapabilities, L"ApplicationDescription",
                               L"Простой бесплатный архиватор"));
  ZOR_RETURN_IF_ERROR(
      SetValue(kCapabilities, L"ApplicationIcon", IconReference(path, IDI_ZOR)));
  ZOR_RETURN_IF_ERROR(SetValue(kRegistered, kAppName, kCapabilities));

  // Сама программа в списке «Открыть с помощью».
  ZOR_RETURN_IF_ERROR(SetValue(kApplication, L"FriendlyAppName", kAppName));
  ZOR_RETURN_IF_ERROR(SetValue(std::wstring(kApplication) + L"\\DefaultIcon",
                               nullptr, IconReference(path, IDI_ZOR)));
  ZOR_RETURN_IF_ERROR(SetValue(
      std::wstring(kApplication) + L"\\shell\\open\\command", nullptr, command));

  for (const FormatAssociation* format : formats) {
    const std::wstring progid = std::wstring(kClasses) + format->progid;
    ZOR_RETURN_IF_ERROR(SetValue(progid, nullptr, format->title));
    ZOR_RETURN_IF_ERROR(SetValue(progid, L"FriendlyTypeName", format->title));
    ZOR_RETURN_IF_ERROR(SetValue(progid + L"\\DefaultIcon", nullptr,
                                 IconReference(path, format->icon)));
    ZOR_RETURN_IF_ERROR(
        SetValue(progid + L"\\shell\\open\\command", nullptr, command));

    // Предложение, а не назначение: имя нашего типа добавляется в список
    // OpenWithProgids, а значение по умолчанию у расширения — то самое,
    // которым и назначается обработчик, — не трогается.
    ZOR_RETURN_IF_ERROR(
        SetValue(std::wstring(kClasses) + format->extension +
                     L"\\OpenWithProgids",
                 format->progid, L""));
    ZOR_RETURN_IF_ERROR(SetValue(std::wstring(kApplication) +
                                     L"\\SupportedTypes",
                                 format->extension, L""));
    ZOR_RETURN_IF_ERROR(SetValue(std::wstring(kCapabilities) +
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
      ZOR_RETURN_IF_ERROR(SetValue(std::wstring(kClasses) + format->extension,
                                   nullptr, format->progid));
    }
  }

  NotifyChanged();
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
    if (GetValue(HKEY_CURRENT_USER, extension, nullptr, &assigned) &&
        assigned == format->progid) {
      ZOR_UNUSED_OK(
          RegDeleteKeyValueW(HKEY_CURRENT_USER, extension.c_str(), nullptr));
    }

    ZOR_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER,
                                     (extension + L"\\OpenWithProgids").c_str(),
                                     format->progid));
    // Разделы удаляются, только если опустели: в них могли оказаться
    // записи других программ.
    DeleteEmptyKey(extension + L"\\OpenWithProgids");
    DeleteEmptyKey(extension);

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
  if (KeyIsEmpty(std::wstring(kCapabilities) + L"\\FileAssociations")) {
    // RegDeleteTree с указанным именем раздела удаляет и сам раздел,
    // а не только его содержимое.
    ZOR_UNUSED_OK(RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Zor"));
    ZOR_UNUSED_OK(RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegistered, kAppName));
    ZOR_UNUSED_OK(RegDeleteTreeW(HKEY_CURRENT_USER, kApplication));
  }

  NotifyChanged();
  return Status::Ok();
}

Result<AssociationState> QueryFormat(const FormatAssociation& format) {
  AssociationState state;
  state.registered = KeyExists(std::wstring(kClasses) + format.progid +
                               L"\\shell\\open\\command");
  state.offered = GetValue(HKEY_CURRENT_USER,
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
