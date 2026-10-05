// Разбор путей и расширений: от него зависит выбор формата по имени файла.

#include "framework.h"

#include "core/zor_library.h"

ZOR_TEST(NormalizeExtension_приводит_к_нижнему_регистру_без_точки) {
  ZOR_EXPECT_EQ(zor::NormalizeExtension(L"ZIP"), std::wstring(L"zip"));
  ZOR_EXPECT_EQ(zor::NormalizeExtension(L".RaR"), std::wstring(L"rar"));
  ZOR_EXPECT_EQ(zor::NormalizeExtension(L"7z"), std::wstring(L"7z"));
  ZOR_EXPECT_EQ(zor::NormalizeExtension(L""), std::wstring(L""));
  ZOR_EXPECT_EQ(zor::NormalizeExtension(L"."), std::wstring(L""));
}

ZOR_TEST(ExtensionOf_берёт_последнее_расширение) {
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"archive.zip"), std::wstring(L"zip"));
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"data.part1.rar"), std::wstring(L"rar"));
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"backup.tar.gz"), std::wstring(L"gz"));
  // Многотомники вида .001 — отдельный случай, который нам важен.
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"big.7z.001"), std::wstring(L"001"));
}

ZOR_TEST(ExtensionOf_работает_с_полными_путями) {
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"C:\\Users\\Иван\\файл.ISO"),
                std::wstring(L"iso"));
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"C:/tmp/a.cab"), std::wstring(L"cab"));
}

ZOR_TEST(ExtensionOf_без_расширения_даёт_пусто) {
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"Makefile"), std::wstring(L""));
  ZOR_EXPECT_EQ(zor::ExtensionOf(L""), std::wstring(L""));
  // Точка в имени каталога не должна приниматься за расширение файла.
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"C:\\my.dir\\README"), std::wstring(L""));
  // Имя, заканчивающееся точкой, расширения не имеет.
  ZOR_EXPECT_EQ(zor::ExtensionOf(L"weird."), std::wstring(L""));
}
