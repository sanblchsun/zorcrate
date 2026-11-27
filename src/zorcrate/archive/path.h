// path.h — обезвреживание путей, взятых из архива.
//
// Путь внутри архива — недоверенные данные. Архив может содержать
// "..\..\Windows\System32\evil.dll", абсолютный путь "C:\autoexec.bat",
// имя устройства "CON" или поток NTFS "file.txt:hidden". Распаковщик,
// который просто склеивает такой путь с целевым каталогом, позволяет
// записать файл куда угодно — это zip slip.
//
// Все пути из архива обязаны проходить через SanitizeArchivePath, прежде
// чем попасть в файловую систему.
//
// Пути здесь — UTF-8. Проверки касаются только символов ASCII, а байты
// продолжения UTF-8 всегда >= 0x80, поэтому побайтовый разбор не ломает
// многобайтовые символы.

#pragma once

#include <string>

namespace zorcrate {

// Что пришлось изменить. Нужно, чтобы предупредить пользователя: такие
// архивы либо повреждены, либо собраны со злым умыслом.
enum class PathIssue {
  kNone                = 0,
  kLeadingSlash        = 1 << 0,  // "/etc/passwd"
  kDriveLetter         = 1 << 1,  // "C:\..."
  kParentTraversal     = 1 << 2,  // ".." — выход за целевой каталог
  kReservedName        = 1 << 3,  // CON, PRN, NUL, COM1...
  kInvalidCharacter    = 1 << 4,  // < > " | ? * и управляющие
  kTrailingDotOrSpace  = 1 << 5,  // "name." — Windows молча отбрасывает
  kAlternateDataStream = 1 << 6,  // "file.txt:stream"
  kEmptyResult         = 1 << 7,  // от пути ничего не осталось
};

inline PathIssue operator|(PathIssue a, PathIssue b) {
  return static_cast<PathIssue>(static_cast<int>(a) | static_cast<int>(b));
}
inline PathIssue& operator|=(PathIssue& a, PathIssue b) {
  a = a | b;
  return a;
}
inline bool HasIssue(PathIssue set, PathIssue flag) {
  return (static_cast<int>(set) & static_cast<int>(flag)) != 0;
}

struct SanitizedPath {
  // Относительный путь с разделителем '/', безопасный для склейки с целевым
  // каталогом. Пустой, если не осталось ничего пригодного.
  std::string value;
  PathIssue issues = PathIssue::kNone;

  bool ok() const { return !value.empty(); }
  bool was_modified() const { return issues != PathIssue::kNone; }
};

// Гарантия: результат либо пуст, либо, будучи присоединён к каталогу, не
// выводит за его пределы.
//
// Имена, допустимые в Windows, сохраняются без изменений, включая любые
// национальные символы.
SanitizedPath SanitizeArchivePath(const std::string& archive_path);

// Описание проблем для вывода пользователю (UTF-8).
std::string DescribePathIssues(PathIssue issues);

// Проверка, применяемая в тестах и при проверке архива: остаётся ли путь
// внутри целевого каталога.
bool PathStaysInside(const std::string& relative_path);

}  // namespace zorcrate
