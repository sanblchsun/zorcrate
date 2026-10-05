#include "zor_path.h"

#include <windows.h>

#include <algorithm>
#include <cwctype>

namespace zor {
namespace {

constexpr wchar_t kExtendedPrefix[] = L"\\\\?\\";
constexpr wchar_t kExtendedUncPrefix[] = L"\\\\?\\UNC\\";

bool IsSlash(wchar_t c) { return c == L'\\' || c == L'/'; }

bool HasExtendedPrefix(const std::wstring& path) {
  return path.size() >= 4 && path.compare(0, 4, kExtendedPrefix) == 0;
}

// Имена устройств DOS заняты на любом уровне вложенности: файл "aux.txt"
// создать нельзя, потому что Windows видит в нём устройство AUX.
bool IsReservedDeviceName(const std::wstring& component) {
  // Проверяется часть до первой точки: "con.txt" так же запрещён, как "con".
  std::wstring stem = component.substr(0, component.find(L'.'));
  std::transform(stem.begin(), stem.end(), stem.begin(),
                 [](wchar_t c) { return static_cast<wchar_t>(std::towupper(c)); });

  static const wchar_t* const kNames[] = {
      L"CON", L"PRN", L"AUX", L"NUL",
      L"COM1", L"COM2", L"COM3", L"COM4", L"COM5",
      L"COM6", L"COM7", L"COM8", L"COM9",
      L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5",
      L"LPT6", L"LPT7", L"LPT8", L"LPT9",
      // Добавлены в более новых версиях Windows.
      L"CONIN$", L"CONOUT$",
  };

  for (const wchar_t* name : kNames) {
    if (stem == name) return true;
  }
  return false;
}

bool IsInvalidNameChar(wchar_t c) {
  // ':' обрабатывается отдельно (альтернативные потоки NTFS),
  // слэши отдельно (разделители).
  if (c < 0x20) return true;  // управляющие символы
  switch (c) {
    case L'<':
    case L'>':
    case L'"':
    case L'|':
    case L'?':
    case L'*':
      return true;
    default:
      return false;
  }
}

}  // namespace

// --------------------------------------------------------------------------
// Пути файловой системы
// --------------------------------------------------------------------------

bool IsAbsolutePath(const std::wstring& path) {
  if (path.size() >= 2 && path[1] == L':') return true;      // C:\...
  if (path.size() >= 2 && IsSlash(path[0]) && IsSlash(path[1])) {
    return true;                                              // \\server\share
  }
  return false;
}

std::wstring ToAbsolutePath(const std::wstring& path) {
  if (path.empty()) return path;
  if (IsAbsolutePath(path)) return path;

  const DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
  if (needed == 0) return path;

  std::wstring buf(needed, L'\0');
  const DWORD written =
      GetFullPathNameW(path.c_str(), needed, buf.data(), nullptr);
  if (written == 0 || written >= needed) return path;

  buf.resize(written);
  return buf;
}

std::wstring ToExtendedPath(const std::wstring& path) {
  if (path.empty() || HasExtendedPrefix(path)) return path;

  const std::wstring absolute = ToAbsolutePath(path);
  if (!IsAbsolutePath(absolute)) return absolute;

  // Префикс отключает нормализацию, поэтому прямые слэши нужно заменить
  // самим: с \\?\ путь "C:/a/b" перестал бы работать.
  std::wstring normalized = absolute;
  std::replace(normalized.begin(), normalized.end(), L'/', L'\\');

  // Сетевой путь \\server\share превращается в \\?\UNC\server\share.
  if (normalized.size() >= 2 && normalized[0] == L'\\' &&
      normalized[1] == L'\\') {
    return kExtendedUncPrefix + normalized.substr(2);
  }
  return kExtendedPrefix + normalized;
}

std::wstring JoinPath(const std::wstring& base, const std::wstring& tail) {
  if (base.empty()) return tail;
  if (tail.empty()) return base;
  if (IsSlash(base.back())) return base + tail;
  return base + L"\\" + tail;
}

std::wstring ParentDirectory(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return std::wstring();
  // Корень диска сохраняем вместе со слэшем: "C:\" — это каталог, "C:" — нет.
  if (slash == 2 && path.size() > 2 && path[1] == L':') {
    return path.substr(0, 3);
  }
  return path.substr(0, slash);
}

std::wstring FileName(const std::wstring& path) {
  const size_t slash = path.find_last_of(L"\\/");
  if (slash == std::wstring::npos) return path;
  return path.substr(slash + 1);
}

bool PathExists(const std::wstring& path) {
  if (path.empty()) return false;
  return GetFileAttributesW(ToExtendedPath(path).c_str()) !=
         INVALID_FILE_ATTRIBUTES;
}

bool IsDirectory(const std::wstring& path) {
  if (path.empty()) return false;
  const DWORD attrs = GetFileAttributesW(ToExtendedPath(path).c_str());
  return attrs != INVALID_FILE_ATTRIBUTES &&
         (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool CreateDirectories(const std::wstring& path) {
  if (path.empty()) return false;
  if (IsDirectory(path)) return true;

  const std::wstring absolute = ToAbsolutePath(path);

  // Идём от корня и создаём недостающие звенья. Рекурсия не нужна, а при
  // глубоком дереве ещё и нежелательна.
  size_t pos = 0;
  // Пропускаем корень: "C:\" или "\\server\share\".
  if (absolute.size() >= 2 && absolute[1] == L':') {
    pos = 3;
  } else if (absolute.size() >= 2 && IsSlash(absolute[0]) &&
             IsSlash(absolute[1])) {
    pos = absolute.find_first_of(L"\\/", 2);
    if (pos != std::wstring::npos) {
      pos = absolute.find_first_of(L"\\/", pos + 1);
    }
    if (pos == std::wstring::npos) return false;
    ++pos;
  }

  while (pos <= absolute.size()) {
    const size_t slash = absolute.find_first_of(L"\\/", pos);
    const std::wstring prefix =
        absolute.substr(0, slash == std::wstring::npos ? absolute.size() : slash);

    if (!prefix.empty() && !IsDirectory(prefix)) {
      if (!CreateDirectoryW(ToExtendedPath(prefix).c_str(), nullptr)) {
        const DWORD err = GetLastError();
        // Каталог мог появиться из другого потока — это не ошибка.
        if (err != ERROR_ALREADY_EXISTS) return false;
      }
    }

    if (slash == std::wstring::npos) break;
    pos = slash + 1;
  }

  return IsDirectory(absolute);
}

// --------------------------------------------------------------------------
// Обезвреживание путей из архива
// --------------------------------------------------------------------------

SanitizedPath SanitizeArchivePath(const std::wstring& archive_path) {
  SanitizedPath result;
  if (archive_path.empty()) {
    result.issues |= PathIssue::kEmptyResult;
    return result;
  }

  std::wstring work = archive_path;

  // Диск в начале: "C:\Windows\..." или "C:file".
  if (work.size() >= 2 && work[1] == L':') {
    work.erase(0, 2);
    result.issues |= PathIssue::kDriveLetter;
  }

  // Ведущие слэши делают путь абсолютным от корня текущего диска.
  size_t lead = 0;
  while (lead < work.size() && IsSlash(work[lead])) ++lead;
  if (lead > 0) {
    work.erase(0, lead);
    result.issues |= PathIssue::kLeadingSlash;
  }

  // Разбираем по компонентам и собираем заново, отслеживая глубину.
  std::vector<std::wstring> parts;
  size_t i = 0;
  while (i <= work.size()) {
    const size_t slash = work.find_first_of(L"\\/", i);
    const size_t end = (slash == std::wstring::npos) ? work.size() : slash;
    std::wstring part = work.substr(i, end - i);

    if (part == L"..") {
      // Главная проверка: ".." убирается, а не применяется. Если выходить
      // уже некуда, компонент просто отбрасывается — наружу не выпускаем.
      if (!parts.empty()) parts.pop_back();
      result.issues |= PathIssue::kParentTraversal;
    } else if (part == L"." || part.empty()) {
      // Пустые компоненты от "a//b" и "." просто пропускаем.
    } else {
      // Альтернативный поток NTFS: "file.txt:hidden" пишет скрытые данные.
      const size_t colon = part.find(L':');
      if (colon != std::wstring::npos) {
        part.erase(colon);
        result.issues |= PathIssue::kAlternateDataStream;
        if (part.empty()) {
          if (slash == std::wstring::npos) break;
          i = slash + 1;
          continue;
        }
      }

      // Недопустимые символы заменяем, а не отбрасываем компонент: иначе
      // файлы из архивов Unix с '*' или '?' в имени потерялись бы.
      for (wchar_t& c : part) {
        if (IsInvalidNameChar(c)) {
          c = L'_';
          result.issues |= PathIssue::kInvalidCharacter;
        }
      }

      // Windows молча отбрасывает концевые точки и пробелы, из-за чего
      // "evil.exe." и "evil.exe" оказываются одним файлом.
      const size_t last_good = part.find_last_not_of(L". ");
      if (last_good == std::wstring::npos) {
        // Имя состояло только из точек и пробелов.
        result.issues |= PathIssue::kTrailingDotOrSpace;
        if (slash == std::wstring::npos) break;
        i = slash + 1;
        continue;
      }
      if (last_good + 1 != part.size()) {
        part.erase(last_good + 1);
        result.issues |= PathIssue::kTrailingDotOrSpace;
      }

      if (IsReservedDeviceName(part)) {
        part = L"_" + part;
        result.issues |= PathIssue::kReservedName;
      }

      parts.push_back(std::move(part));
    }

    if (slash == std::wstring::npos) break;
    i = slash + 1;
  }

  if (parts.empty()) {
    result.issues |= PathIssue::kEmptyResult;
    return result;
  }

  for (size_t p = 0; p < parts.size(); ++p) {
    if (p != 0) result.value += L'\\';
    result.value += parts[p];
  }
  return result;
}

std::wstring DescribePathIssues(PathIssue issues) {
  if (issues == PathIssue::kNone) return std::wstring();

  std::wstring out;
  const auto add = [&out](const wchar_t* text) {
    if (!out.empty()) out += L", ";
    out += text;
  };

  if (HasIssue(issues, PathIssue::kParentTraversal)) {
    add(L"выход за пределы каталога");
  }
  if (HasIssue(issues, PathIssue::kDriveLetter)) add(L"абсолютный путь с диском");
  if (HasIssue(issues, PathIssue::kLeadingSlash)) add(L"путь от корня");
  if (HasIssue(issues, PathIssue::kReservedName)) add(L"имя устройства DOS");
  if (HasIssue(issues, PathIssue::kInvalidCharacter)) {
    add(L"недопустимые символы");
  }
  if (HasIssue(issues, PathIssue::kTrailingDotOrSpace)) {
    add(L"точка или пробел на конце");
  }
  if (HasIssue(issues, PathIssue::kAlternateDataStream)) {
    add(L"альтернативный поток NTFS");
  }
  if (HasIssue(issues, PathIssue::kEmptyResult)) add(L"пустое имя");

  return out;
}

}  // namespace zor
