// Перевод имён из однобайтовых кодировок и проверка UTF-8.

#include "framework.h"

#include <string>

#include "zor/codec/charset.h"

ZOR_TEST(Charset_ASCII_не_меняется) {
  const std::string ascii = "readme.txt";
  for (const zor::Charset charset :
       {zor::Charset::kCp437, zor::Charset::kCp866, zor::Charset::kCp1251}) {
    ZOR_EXPECT_EQ(zor::DecodeToUtf8(ascii, charset), ascii);
  }
}

ZOR_TEST(Charset_CP866_переводит_кириллицу) {
  // "привет" в русской кодировке DOS.
  const std::string cp866 = "\xAF\xE0\xA8\xA2\xA5\xE2";
  ZOR_EXPECT_EQ(zor::DecodeToUtf8(cp866, zor::Charset::kCp866),
                std::string("привет"));
}

ZOR_TEST(Charset_CP1251_переводит_кириллицу) {
  // "Привет" в русской кодировке Windows.
  const std::string cp1251 = "\xCF\xF0\xE8\xE2\xE5\xF2";
  ZOR_EXPECT_EQ(zor::DecodeToUtf8(cp1251, zor::Charset::kCp1251),
                std::string("Привет"));
}

ZOR_TEST(Charset_CP437_переводит_западные_символы) {
  // "Über" в стандартной для zip кодировке.
  const std::string cp437 = "\x9A" "ber";
  ZOR_EXPECT_EQ(zor::DecodeToUtf8(cp437, zor::Charset::kCp437),
                std::string("Über"));
}

ZOR_TEST(Charset_одни_и_те_же_байты_в_разных_кодировках_дают_разное) {
  // Это и есть причина, по которой кодировку нельзя угадать: байты
  // одинаковы, а смысл разный.
  const std::string bytes = "\xAF\xE0\xA8";
  const std::string as_cp866 = zor::DecodeToUtf8(bytes, zor::Charset::kCp866);
  const std::string as_cp437 = zor::DecodeToUtf8(bytes, zor::Charset::kCp437);
  ZOR_EXPECT_FALSE(as_cp866 == as_cp437);
}

ZOR_TEST(Charset_UTF8_возвращается_без_изменений) {
  const std::string utf8 = "документ.txt";
  ZOR_EXPECT_EQ(zor::DecodeToUtf8(utf8, zor::Charset::kUtf8), utf8);
}

ZOR_TEST(IsValidUtf8_принимает_правильные_последовательности) {
  ZOR_EXPECT_TRUE(zor::IsValidUtf8(""));
  ZOR_EXPECT_TRUE(zor::IsValidUtf8("plain ascii"));
  ZOR_EXPECT_TRUE(zor::IsValidUtf8("кириллица"));
  ZOR_EXPECT_TRUE(zor::IsValidUtf8("中文"));
  ZOR_EXPECT_TRUE(zor::IsValidUtf8("эмодзи 😀"));
}

ZOR_TEST(IsValidUtf8_отвергает_неправильные_последовательности) {
  // Одиночный байт продолжения.
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\x80"));
  // Начало последовательности без продолжения.
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\xC3"));
  // Продолжение неверного вида.
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\xC3\x28"));
  // Недопустимый префикс.
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\xFE\xFF"));
}

ZOR_TEST(IsValidUtf8_отвергает_переизбыточную_запись) {
  // Символ, который можно записать короче. Такие записи использовались для
  // обхода проверок, поэтому стандарт их запрещает.
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\xC0\xAF"));        // '/' в двух байтах
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\xE0\x80\xAF"));    // '/' в трёх
}

ZOR_TEST(IsValidUtf8_отвергает_половины_суррогатных_пар) {
  // Такие кодовые точки существуют только в UTF-16 и в UTF-8 не кодируются.
  ZOR_EXPECT_FALSE(zor::IsValidUtf8("\xED\xA0\x80"));
}

ZOR_TEST(IsValidUtf8_отличает_кодировки_имён) {
  // На этом различении держится распознавание имён без признака UTF-8.
  const std::string cp866 = "\xAF\xE0\xA8\xA2\xA5\xE2.txt";
  ZOR_EXPECT_FALSE(zor::IsValidUtf8(cp866));

  const std::string utf8 = "привет.txt";
  ZOR_EXPECT_TRUE(zor::IsValidUtf8(utf8));
}
