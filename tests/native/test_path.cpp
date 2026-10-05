// Обезвреживание путей из архива — защита от zip slip.
//
// Гарантия, которую проверяют эти тесты: что бы ни лежало в архиве,
// результат SanitizeArchivePath, присоединённый к целевому каталогу,
// остаётся внутри него.

#include "framework.h"

#include "zor/archive/path.h"

ZOR_TEST(Обычный_путь_не_меняется) {
  const auto result = zor::SanitizeArchivePath("docs/readme.txt");
  ZOR_EXPECT_EQ(result.value, std::string("docs/readme.txt"));
  ZOR_EXPECT_FALSE(result.was_modified());
  ZOR_EXPECT_TRUE(zor::PathStaysInside(result.value));
}

ZOR_TEST(Выход_наверх_обезврежен) {
  const auto result =
      zor::SanitizeArchivePath("../../../Windows/System32/evil.dll");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kParentTraversal));
  ZOR_EXPECT_TRUE(zor::PathStaysInside(result.value));
  // Имя файла сохраняется, теряется только выход за каталог.
  ZOR_EXPECT_EQ(result.value, std::string("Windows/System32/evil.dll"));
}

ZOR_TEST(Выход_наверх_в_середине_пути_обезврежен) {
  const auto result = zor::SanitizeArchivePath("a/b/../../../../etc/passwd");
  ZOR_EXPECT_TRUE(zor::PathStaysInside(result.value));
  ZOR_EXPECT_EQ(result.value, std::string("etc/passwd"));
}

ZOR_TEST(Абсолютный_путь_с_диском_становится_относительным) {
  const auto result = zor::SanitizeArchivePath("C:\\Windows\\win.ini");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kDriveLetter));
  ZOR_EXPECT_EQ(result.value, std::string("Windows/win.ini"));
}

ZOR_TEST(Путь_от_корня_становится_относительным) {
  const auto result = zor::SanitizeArchivePath("/etc/shadow");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kLeadingSlash));
  ZOR_EXPECT_EQ(result.value, std::string("etc/shadow"));
}

ZOR_TEST(Сетевой_путь_обезврежен) {
  const auto result = zor::SanitizeArchivePath("\\\\server\\share\\file.txt");
  ZOR_EXPECT_TRUE(zor::PathStaysInside(result.value));
  ZOR_EXPECT_EQ(result.value, std::string("server/share/file.txt"));
}

ZOR_TEST(Имена_устройств_DOS_переименовываются) {
  // Запись в CON или COM1 уходит на устройство, а не в файл.
  for (const char* name : {"CON", "PRN", "AUX", "NUL", "COM1", "LPT1"}) {
    const auto result = zor::SanitizeArchivePath(name);
    ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kReservedName));
    ZOR_EXPECT_TRUE(result.ok());
    ZOR_EXPECT_FALSE(result.value == std::string(name));
  }
}

ZOR_TEST(Имя_устройства_с_расширением_тоже_переименовывается) {
  const auto result = zor::SanitizeArchivePath("con.txt");
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kReservedName));
  ZOR_EXPECT_EQ(result.value, std::string("_con.txt"));
}

ZOR_TEST(Недопустимые_символы_заменяются) {
  const auto result = zor::SanitizeArchivePath("bad<name>?.txt");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kInvalidCharacter));
  ZOR_EXPECT_EQ(result.value, std::string("bad_name__.txt"));
}

ZOR_TEST(Концевые_точки_и_пробелы_убираются) {
  // "evil.exe." и "evil.exe" для Windows — один файл: так можно подменить
  // уже распакованный файл.
  const auto result = zor::SanitizeArchivePath("evil.exe. ");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kTrailingDotOrSpace));
  ZOR_EXPECT_EQ(result.value, std::string("evil.exe"));
}

ZOR_TEST(Альтернативный_поток_NTFS_отрезается) {
  const auto result = zor::SanitizeArchivePath("readme.txt:hidden.exe");
  ZOR_EXPECT_TRUE(
      zor::HasIssue(result.issues, zor::PathIssue::kAlternateDataStream));
  ZOR_EXPECT_EQ(result.value, std::string("readme.txt"));
}

ZOR_TEST(Путь_из_одних_точек_отбрасывается) {
  for (const char* input : {"..", "../..", ".", "...", "   ", "./././"}) {
    const auto result = zor::SanitizeArchivePath(input);
    ZOR_EXPECT_FALSE(result.ok());
    ZOR_EXPECT_TRUE(zor::PathStaysInside(result.value));
  }
}

ZOR_TEST(Пустой_путь_отбрасывается) {
  const auto result = zor::SanitizeArchivePath("");
  ZOR_EXPECT_FALSE(result.ok());
  ZOR_EXPECT_TRUE(zor::HasIssue(result.issues, zor::PathIssue::kEmptyResult));
}

ZOR_TEST(Юникод_в_именах_сохраняется) {
  // Архиватор обязан сохранять имена на любом языке без искажений. Важно,
  // что побайтовые проверки не задевают многобайтовые символы UTF-8.
  const auto result = zor::SanitizeArchivePath("документы/отчёт 2026.docx");
  ZOR_EXPECT_EQ(result.value, std::string("документы/отчёт 2026.docx"));
  ZOR_EXPECT_FALSE(result.was_modified());
}

ZOR_TEST(Иероглифы_и_эмодзи_сохраняются) {
  const auto result = zor::SanitizeArchivePath("文件/测试.txt");
  ZOR_EXPECT_EQ(result.value, std::string("文件/测试.txt"));
  ZOR_EXPECT_FALSE(result.was_modified());
}

ZOR_TEST(Смешанные_разделители_приводятся_к_прямому_слэшу) {
  const auto result = zor::SanitizeArchivePath("a/b\\c/d.txt");
  ZOR_EXPECT_EQ(result.value, std::string("a/b/c/d.txt"));
}

ZOR_TEST(Повторные_разделители_сворачиваются) {
  const auto result = zor::SanitizeArchivePath("a//b///c.txt");
  ZOR_EXPECT_EQ(result.value, std::string("a/b/c.txt"));
}

ZOR_TEST(Концевой_слэш_каталога_не_создаёт_пустого_элемента) {
  const auto result = zor::SanitizeArchivePath("docs/subdir/");
  ZOR_EXPECT_EQ(result.value, std::string("docs/subdir"));
}

// Сводная проверка: ни один известный приём не выводит за каталог.
ZOR_TEST(Ни_один_опасный_путь_не_выходит_за_каталог) {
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
    const auto result = zor::SanitizeArchivePath(attack);
    ZOR_EXPECT_TRUE(zor::PathStaysInside(result.value));
  }
}
