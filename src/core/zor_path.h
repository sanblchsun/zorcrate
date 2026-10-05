// zor_path.h — пути файловой системы Windows и обезвреживание путей из архива.
//
// Два отдельных вопроса, которые здесь решаются.
//
// 1. Длинные пути. Обычные функции обрываются на 260 символах, а распаковка
//    глубокого дерева легко выходит за предел. Лечится префиксом \\?\, но он
//    требует абсолютного пути и отключает нормализацию.
//
// 2. Безопасность. Путь внутри архива — это данные из недоверенного источника.
//    Архив может содержать "..\..\Windows\System32\evil.dll", абсолютный путь
//    "C:\autoexec.bat" или имя устройства "CON". Распаковщик, который
//    склеивает такой путь с целевым каталогом, позволяет записать файл куда
//    угодно (zip slip). Все пути из архива обязаны проходить через
//    SanitizeArchivePath.

#pragma once

#include <string>
#include <vector>

namespace zor {

// Префикс \\?\ для обхода предела MAX_PATH. Путь должен быть абсолютным;
// относительный возвращается без изменений.
std::wstring ToExtendedPath(const std::wstring& path);

bool IsAbsolutePath(const std::wstring& path);

// Абсолютный путь на основе текущего каталога.
std::wstring ToAbsolutePath(const std::wstring& path);

std::wstring JoinPath(const std::wstring& base, const std::wstring& tail);

// Каталог из пути ("C:\a\b.txt" -> "C:\a"). Пусто, если каталога нет.
std::wstring ParentDirectory(const std::wstring& path);

// Последний элемент пути ("C:\a\b.txt" -> "b.txt").
std::wstring FileName(const std::wstring& path);

// Создаёт каталог вместе со всеми промежуточными. true, если каталог
// существует по завершении.
bool CreateDirectories(const std::wstring& path);

bool PathExists(const std::wstring& path);
bool IsDirectory(const std::wstring& path);

// Что было изменено при обезвреживании пути — нужно, чтобы предупредить
// пользователя: подобные архивы либо повреждены, либо собраны со злым умыслом.
enum class PathIssue {
  kNone                = 0,
  kLeadingSlash        = 1 << 0,  // "/etc/passwd"
  kDriveLetter         = 1 << 1,  // "C:\..."
  kParentTraversal     = 1 << 2,  // "../.." — выход за целевой каталог
  kReservedName        = 1 << 3,  // CON, PRN, NUL, COM1...
  kInvalidCharacter    = 1 << 4,  // < > : " | ? * и управляющие
  kTrailingDotOrSpace  = 1 << 5,  // "name." — Windows их молча отбрасывает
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
  // Относительный путь, безопасный для склейки с целевым каталогом.
  // Пустой, если от пути не осталось ничего пригодного.
  std::wstring value;
  PathIssue issues = PathIssue::kNone;

  bool ok() const { return !value.empty(); }
  bool was_modified() const { return issues != PathIssue::kNone; }
};

// Превращает путь из архива в безопасный относительный путь.
//
// Гарантия: результат либо пуст, либо, будучи присоединён к каталогу,
// не выводит за его пределы.
SanitizedPath SanitizeArchivePath(const std::wstring& archive_path);

// Человекочитаемое описание проблем — для предупреждения в выводе.
std::wstring DescribePathIssues(PathIssue issues);

}  // namespace zor
