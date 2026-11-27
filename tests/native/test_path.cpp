// Обезвреживание путей из архива — защита от zip slip.
//
// Гарантия, которую проверяют эти тесты: что бы ни лежало в архиве,
// результат SanitizeArchivePath, присоединённый к целевому каталогу,
// остаётся внутри него.

#include "framework.h"

#include "zorcrate/archive/path.h"

ZORCRATE_TEST(Обычный_путь_не_меняется) {
  const auto result = zorcrate::SanitizeArchivePath("docs/readme.txt");
  ZORCRATE_EXPECT_EQ(result.value, std::string("docs/readme.txt"));
  ZORCRATE_EXPECT_FALSE(result.was_modified());
  ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(result.value));
}

ZORCRATE_TEST(Выход_наверх_обезврежен) {
  const auto result =
      zorcrate::SanitizeArchivePath("../../../Windows/System32/evil.dll");
  ZORCRATE_EXPECT_TRUE(
      zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kParentTraversal));
  ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(result.value));
  // Имя файла сохраняется, теряется только выход за каталог.
  ZORCRATE_EXPECT_EQ(result.value, std::string("Windows/System32/evil.dll"));
}

ZORCRATE_TEST(Выход_наверх_в_середине_пути_обезврежен) {
  const auto result = zorcrate::SanitizeArchivePath("a/b/../../../../etc/passwd");
  ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(result.value));
  ZORCRATE_EXPECT_EQ(result.value, std::string("etc/passwd"));
}

ZORCRATE_TEST(Абсолютный_путь_с_диском_становится_относительным) {
  const auto result = zorcrate::SanitizeArchivePath("C:\\Windows\\win.ini");
  ZORCRATE_EXPECT_TRUE(zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kDriveLetter));
  ZORCRATE_EXPECT_EQ(result.value, std::string("Windows/win.ini"));
}

ZORCRATE_TEST(Путь_от_корня_становится_относительным) {
  const auto result = zorcrate::SanitizeArchivePath("/etc/shadow");
  ZORCRATE_EXPECT_TRUE(zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kLeadingSlash));
  ZORCRATE_EXPECT_EQ(result.value, std::string("etc/shadow"));
}

ZORCRATE_TEST(Сетевой_путь_обезврежен) {
  const auto result = zorcrate::SanitizeArchivePath("\\\\server\\share\\file.txt");
  ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(result.value));
  ZORCRATE_EXPECT_EQ(result.value, std::string("server/share/file.txt"));
}

ZORCRATE_TEST(Имена_устройств_DOS_переименовываются) {
  // Запись в CON или COM1 уходит на устройство, а не в файл.
  for (const char* name : {"CON", "PRN", "AUX", "NUL", "COM1", "LPT1"}) {
    const auto result = zorcrate::SanitizeArchivePath(name);
    ZORCRATE_EXPECT_TRUE(zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kReservedName));
    ZORCRATE_EXPECT_TRUE(result.ok());
    ZORCRATE_EXPECT_FALSE(result.value == std::string(name));
  }
}

ZORCRATE_TEST(Имя_устройства_с_расширением_тоже_переименовывается) {
  const auto result = zorcrate::SanitizeArchivePath("con.txt");
  ZORCRATE_EXPECT_TRUE(zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kReservedName));
  ZORCRATE_EXPECT_EQ(result.value, std::string("_con.txt"));
}

ZORCRATE_TEST(Недопустимые_символы_заменяются) {
  const auto result = zorcrate::SanitizeArchivePath("bad<name>?.txt");
  ZORCRATE_EXPECT_TRUE(
      zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kInvalidCharacter));
  ZORCRATE_EXPECT_EQ(result.value, std::string("bad_name__.txt"));
}

ZORCRATE_TEST(Концевые_точки_и_пробелы_убираются) {
  // "evil.exe." и "evil.exe" для Windows — один файл: так можно подменить
  // уже распакованный файл.
  const auto result = zorcrate::SanitizeArchivePath("evil.exe. ");
  ZORCRATE_EXPECT_TRUE(
      zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kTrailingDotOrSpace));
  ZORCRATE_EXPECT_EQ(result.value, std::string("evil.exe"));
}

ZORCRATE_TEST(Альтернативный_поток_NTFS_отрезается) {
  const auto result = zorcrate::SanitizeArchivePath("readme.txt:hidden.exe");
  ZORCRATE_EXPECT_TRUE(
      zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kAlternateDataStream));
  ZORCRATE_EXPECT_EQ(result.value, std::string("readme.txt"));
}

ZORCRATE_TEST(Путь_из_одних_точек_отбрасывается) {
  for (const char* input : {"..", "../..", ".", "...", "   ", "./././"}) {
    const auto result = zorcrate::SanitizeArchivePath(input);
    ZORCRATE_EXPECT_FALSE(result.ok());
    ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(result.value));
  }
}

ZORCRATE_TEST(Пустой_путь_отбрасывается) {
  const auto result = zorcrate::SanitizeArchivePath("");
  ZORCRATE_EXPECT_FALSE(result.ok());
  ZORCRATE_EXPECT_TRUE(zorcrate::HasIssue(result.issues, zorcrate::PathIssue::kEmptyResult));
}

ZORCRATE_TEST(Юникод_в_именах_сохраняется) {
  // Архиватор обязан сохранять имена на любом языке без искажений. Важно,
  // что побайтовые проверки не задевают многобайтовые символы UTF-8.
  const auto result = zorcrate::SanitizeArchivePath("документы/отчёт 2026.docx");
  ZORCRATE_EXPECT_EQ(result.value, std::string("документы/отчёт 2026.docx"));
  ZORCRATE_EXPECT_FALSE(result.was_modified());
}

ZORCRATE_TEST(Иероглифы_и_эмодзи_сохраняются) {
  const auto result = zorcrate::SanitizeArchivePath("文件/测试.txt");
  ZORCRATE_EXPECT_EQ(result.value, std::string("文件/测试.txt"));
  ZORCRATE_EXPECT_FALSE(result.was_modified());
}

ZORCRATE_TEST(Смешанные_разделители_приводятся_к_прямому_слэшу) {
  const auto result = zorcrate::SanitizeArchivePath("a/b\\c/d.txt");
  ZORCRATE_EXPECT_EQ(result.value, std::string("a/b/c/d.txt"));
}

ZORCRATE_TEST(Повторные_разделители_сворачиваются) {
  const auto result = zorcrate::SanitizeArchivePath("a//b///c.txt");
  ZORCRATE_EXPECT_EQ(result.value, std::string("a/b/c.txt"));
}

ZORCRATE_TEST(Концевой_слэш_каталога_не_создаёт_пустого_элемента) {
  const auto result = zorcrate::SanitizeArchivePath("docs/subdir/");
  ZORCRATE_EXPECT_EQ(result.value, std::string("docs/subdir"));
}

// Сводная проверка: ни один известный приём не выводит за каталог.
ZORCRATE_TEST(Ни_один_опасный_путь_не_выходит_за_каталог) {
  const char* const attacks[] = {
      "../evil",
      "..\\evil",
      "....//....//evil",
      "a/../../evil",
      "/../evil",
      "C:../evil",
      "C:\\..\\..\\evil",
      "\\\\?\\C:\\evil",
      "./../../evil",
      "a/b/c/../../../../../../evil",
      "..;/evil",
      "..../evil",
      "/%2e%2e/evil",
  };

  for (const char* attack : attacks) {
    const auto result = zorcrate::SanitizeArchivePath(attack);
    ZORCRATE_EXPECT_TRUE(zorcrate::PathStaysInside(result.value));
  }
}
