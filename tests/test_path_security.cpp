// Обезвреживание путей из архива.
//
// Гарантия, которую проверяют эти тесты: что бы ни лежало в архиве, результат
// SanitizeArchivePath, присоединённый к целевому каталогу, остаётся внутри
// него. Это защита от zip slip.

#include "framework.h"

#include "core/zor_path.h"

namespace {

// Путь безопасен, если он не абсолютный и ни в какой точке не всплывает
// выше начального уровня.
bool StaysInsideTarget(const std::wstring& path) {
  if (path.empty()) return true;  // пустой путь никуда не ведёт
  if (zor::IsAbsolutePath(path)) return false;
  if (path.front() == L'\\' || path.front() == L'/') return false;

  int depth = 0;
  size_t i = 0;
  while (i <= path.size()) {
    const size_t slash = path.find_first_of(L"\\/", i);
    const size_t end = (slash == std::wstring::npos) ? path.size() : slash;
    const std::wstring part = path.substr(i, end - i);

    if (part == L"..") {
      --depth;
      if (depth < 0) return false;
    } else if (!part.empty() && part != L".") {
      ++depth;
    }

    if (slash == std::wstring::npos) break;
    i = slash + 1;
  }
  return true;
}

}  // namespace

ZOR_TEST(Обычный_путь_не_меняется) {
  const auto result = zor::SanitizeArchivePath(L"docs/readme.txt");
  ZOR_EXPECT_EQ(result.value, std::wstring(L"docs\\readme.txt"));
  ZOR_EXPECT_FALSE(result.was_modified());
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
}

ZOR_TEST(Путь_с_выходом_наверх_обезврежен) {
  const auto result =
      zor::SanitizeArchivePath(L"../../../Windows/System32/evil.dll");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kParentTraversal));
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
  // Имя файла сохраняется, теряется только выход за каталог.
  ZOR_EXPECT_EQ(result.value, std::wstring(L"Windows\\System32\\evil.dll"));
}

ZOR_TEST(Выход_наверх_в_середине_пути_обезврежен) {
  const auto result = zor::SanitizeArchivePath(L"a/b/../../../../etc/passwd");
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"etc\\passwd"));
}

ZOR_TEST(Абсолютный_путь_с_диском_становится_относительным) {
  const auto result = zor::SanitizeArchivePath(L"C:\\Windows\\win.ini");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kDriveLetter));
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"Windows\\win.ini"));
}

ZOR_TEST(Путь_от_корня_становится_относительным) {
  const auto result = zor::SanitizeArchivePath(L"/etc/shadow");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kLeadingSlash));
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"etc\\shadow"));
}

ZOR_TEST(Сетевой_путь_обезврежен) {
  const auto result = zor::SanitizeArchivePath(L"\\\\server\\share\\file.txt");
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
  ZOR_EXPECT_FALSE(zor::IsAbsolutePath(result.value));
}

ZOR_TEST(Имена_устройств_DOS_переименовываются) {
  // Запись в CON или COM1 уходит на устройство, а не в файл.
  for (const wchar_t* name : {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"LPT1"}) {
    const auto result = zor::SanitizeArchivePath(name);
    ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kReservedName));
    ZOR_EXPECT_TRUE(result.ok());
    ZOR_EXPECT_FALSE(result.value == std::wstring(name));
  }
}

ZOR_TEST(Имя_устройства_с_расширением_тоже_переименовывается) {
  // "con.txt" Windows тоже считает устройством.
  const auto result = zor::SanitizeArchivePath(L"con.txt");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kReservedName));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"_con.txt"));
}

ZOR_TEST(Недопустимые_символы_заменяются) {
  const auto result = zor::SanitizeArchivePath(L"bad<name>?.txt");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kInvalidCharacter));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"bad_name__.txt"));
}

ZOR_TEST(Концевые_точки_и_пробелы_убираются) {
  // "evil.exe." и "evil.exe" для Windows — один файл: так можно подменить
  // уже распакованный файл.
  const auto result = zor::SanitizeArchivePath(L"evil.exe. ");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kTrailingDotOrSpace));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"evil.exe"));
}

ZOR_TEST(Альтернативный_поток_NTFS_отрезается) {
  const auto result = zor::SanitizeArchivePath(L"readme.txt:hidden.exe");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kAlternateDataStream));
  ZOR_EXPECT_EQ(result.value, std::wstring(L"readme.txt"));
}

ZOR_TEST(Путь_из_одних_точек_отбрасывается) {
  for (const wchar_t* input : {L"..", L"../..", L".", L"...", L"   "}) {
    const auto result = zor::SanitizeArchivePath(input);
    ZOR_EXPECT_FALSE(result.ok());
    ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
  }
}

ZOR_TEST(Пустой_путь_отбрасывается) {
  const auto result = zor::SanitizeArchivePath(L"");
  ZOR_EXPECT_FALSE(result.ok());
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kEmptyResult));
}

ZOR_TEST(Юникод_в_именах_сохраняется) {
  // Архиватор обязан сохранять имена на любом языке без искажений.
  const auto result = zor::SanitizeArchivePath(L"документы/отчёт 2026.docx");
  ZOR_EXPECT_EQ(result.value, std::wstring(L"документы\\отчёт 2026.docx"));
  ZOR_EXPECT_FALSE(result.was_modified());
}

ZOR_TEST(Смешанные_разделители_приводятся_к_обратному_слэшу) {
  const auto result = zor::SanitizeArchivePath(L"a/b\\c/d.txt");
  ZOR_EXPECT_EQ(result.value, std::wstring(L"a\\b\\c\\d.txt"));
  ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
}

ZOR_TEST(Повторные_разделители_сворачиваются) {
  const auto result = zor::SanitizeArchivePath(L"a//b///c.txt");
  ZOR_EXPECT_EQ(result.value, std::wstring(L"a\\b\\c.txt"));
}

// Сводная проверка: ни один из известных приёмов не выводит за каталог.
ZOR_TEST(Ни_один_опасный_путь_не_выходит_за_каталог) {
  const wchar_t* const attacks[] = {
      L"../evil",
      L"..\\evil",
      L"....//....//evil",
      L"a/../../evil",
      L"/../evil",
      L"C:../evil",
      L"C:\\..\\..\\evil",
      L"\\\\?\\C:\\evil",
      L"....\\\\....\\\\windows\\\\system32\\\\evil.dll",
      L"./../../evil",
      L"a/b/c/../../../../../../evil",
  };

  for (const wchar_t* attack : attacks) {
    const auto result = zor::SanitizeArchivePath(attack);
    ZOR_EXPECT_TRUE(StaysInsideTarget(result.value));
    ZOR_EXPECT_FALSE(zor::IsAbsolutePath(result.value));
  }
}
