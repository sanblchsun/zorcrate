#include "path.h"

#include <algorithm>
#include <vector>

namespace zorcrate {
namespace {

bool IsSlash(char c) { return c == '/' || c == '\\'; }

char ToUpperAscii(char c) {
  return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 'a' + 'A') : c;
}

// Имена устройств DOS заняты на любом уровне вложенности и с любым
// расширением: файл "aux.txt" создать нельзя, Windows видит устройство AUX.
bool IsReservedDeviceName(const std::string& component) {
  const size_t dot = component.find('.');
  std::string stem = component.substr(0, dot);
  std::transform(stem.begin(), stem.end(), stem.begin(), ToUpperAscii);

  static const char* const kNames[] = {
      "CON", "PRN", "AUX", "NUL",
      "COM1", "COM2", "COM3", "COM4", "COM5",
      "COM6", "COM7", "COM8", "COM9",
      "LPT1", "LPT2", "LPT3", "LPT4", "LPT5",
      "LPT6", "LPT7", "LPT8", "LPT9",
      "CONIN$", "CONOUT$",
  };

  for (const char* name : kNames) {
    if (stem == name) return true;
  }
  return false;
}

bool IsInvalidNameChar(char c) {
  // Управляющие символы. Проверка на unsigned: байты UTF-8 продолжения
  // имеют старший бит и не должны попадать под это условие.
  const unsigned char u = static_cast<unsigned char>(c);
  if (u < 0x20) return true;

  switch (c) {
    case '<':
    case '>':
    case '"':
    case '|':
    case '?':
    case '*':
      return true;
    default:
      // ':' обрабатывается отдельно (потоки NTFS), слэши — разделители.
      return false;
  }
}

}  // namespace

SanitizedPath SanitizeArchivePath(const std::string& archive_path) {
  SanitizedPath result;
  if (archive_path.empty()) {
    result.issues |= PathIssue::kEmptyResult;
    return result;
  }

  std::string work = archive_path;

  // Диск в начале: "C:\Windows\..." или "C:file".
  if (work.size() >= 2 && work[1] == ':') {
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

  // Разбираем по компонентам и собираем заново.
  std::vector<std::string> parts;
  size_t i = 0;
  while (i <= work.size()) {
    size_t slash = work.size();
    for (size_t j = i; j < work.size(); ++j) {
      if (IsSlash(work[j])) {
        slash = j;
        break;
      }
    }
    const bool last = (slash == work.size());
    std::string part = work.substr(i, slash - i);

    if (part == "..") {
      // Главная проверка: ".." убирается, а не применяется. Если выходить
      // уже некуда, компонент просто отбрасывается — наружу не выпускаем.
      if (!parts.empty()) parts.pop_back();
      result.issues |= PathIssue::kParentTraversal;
    } else if (part == "." || part.empty()) {
      // Пустые компоненты от "a//b" и "." пропускаем.
    } else {
      // Поток NTFS: "file.txt:hidden" пишет скрытые данные рядом с файлом.
      const size_t colon = part.find(':');
      if (colon != std::string::npos) {
        part.erase(colon);
        result.issues |= PathIssue::kAlternateDataStream;
      }

      // Недопустимые символы заменяем, а не отбрасываем компонент: иначе
      // файлы из архивов Unix с '*' или '?' в имени просто терялись бы.
      for (char& c : part) {
        if (IsInvalidNameChar(c)) {
          c = '_';
          result.issues |= PathIssue::kInvalidCharacter;
        }
      }

      // Windows молча отбрасывает концевые точки и пробелы, из-за чего
      // "evil.exe." и "evil.exe" оказываются одним файлом.
      const size_t last_good = part.find_last_not_of(". ");
      if (last_good == std::string::npos) {
        // Имя состояло только из точек и пробелов — отбрасываем целиком.
        result.issues |= PathIssue::kTrailingDotOrSpace;
        part.clear();
      } else if (last_good + 1 != part.size()) {
        part.erase(last_good + 1);
        result.issues |= PathIssue::kTrailingDotOrSpace;
      }

      if (!part.empty()) {
        if (IsReservedDeviceName(part)) {
          part = "_" + part;
          result.issues |= PathIssue::kReservedName;
        }
        parts.push_back(std::move(part));
      }
    }

    if (last) break;
    i = slash + 1;
  }

  if (parts.empty()) {
    result.issues |= PathIssue::kEmptyResult;
    return result;
  }

  for (size_t p = 0; p < parts.size(); ++p) {
    if (p != 0) result.value += '/';
    result.value += parts[p];
  }
  return result;
}

std::string DescribePathIssues(PathIssue issues) {
  if (issues == PathIssue::kNone) return std::string();

  std::string out;
  const auto add = [&out](const char* text) {
    if (!out.empty()) out += ", ";
    out += text;
  };

  if (HasIssue(issues, PathIssue::kParentTraversal)) {
    add("выход за пределы каталога");
  }
  if (HasIssue(issues, PathIssue::kDriveLetter)) add("абсолютный путь с диском");
  if (HasIssue(issues, PathIssue::kLeadingSlash)) add("путь от корня");
  if (HasIssue(issues, PathIssue::kReservedName)) add("имя устройства DOS");
  if (HasIssue(issues, PathIssue::kInvalidCharacter)) {
    add("недопустимые символы");
  }
  if (HasIssue(issues, PathIssue::kTrailingDotOrSpace)) {
    add("точка или пробел на конце");
  }
  if (HasIssue(issues, PathIssue::kAlternateDataStream)) {
    add("альтернативный поток NTFS");
  }
  if (HasIssue(issues, PathIssue::kEmptyResult)) add("пустое имя");

  return out;
}

bool PathStaysInside(const std::string& relative_path) {
  if (relative_path.empty()) return true;  // пустой путь никуда не ведёт
  if (IsSlash(relative_path.front())) return false;
  // Диск делает путь абсолютным.
  if (relative_path.size() >= 2 && relative_path[1] == ':') return false;

  int depth = 0;
  size_t i = 0;
  while (i <= relative_path.size()) {
    size_t slash = relative_path.size();
    for (size_t j = i; j < relative_path.size(); ++j) {
      if (IsSlash(relative_path[j])) {
        slash = j;
        break;
      }
    }
    const bool last = (slash == relative_path.size());
    const std::string part = relative_path.substr(i, slash - i);

    if (part == "..") {
      --depth;
      if (depth < 0) return false;
    } else if (!part.empty() && part != ".") {
      ++depth;
    }

    if (last) break;
    i = slash + 1;
  }
  return true;
}

}  // namespace zorcrate
