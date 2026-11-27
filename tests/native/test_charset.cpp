// Перевод имён из однобайтовых кодировок и проверка UTF-8.

#include "framework.h"

#include <string>

#include "zorcrate/codec/charset.h"

ZORCRATE_TEST(Charset_ASCII_не_меняется) {
  const std::string ascii = "readme.txt";
  for (const zorcrate::Charset charset :
       {zorcrate::Charset::kCp437, zorcrate::Charset::kCp866, zorcrate::Charset::kCp1251}) {
    ZORCRATE_EXPECT_EQ(zorcrate::DecodeToUtf8(ascii, charset), ascii);
  }
}

ZORCRATE_TEST(Charset_CP866_переводит_кириллицу) {
  // "привет" в русской кодировке DOS.
  const std::string cp866 = "\xAF\xE0\xA8\xA2\xA5\xE2";
  ZORCRATE_EXPECT_EQ(zorcrate::DecodeToUtf8(cp866, zorcrate::Charset::kCp866),
                std::string("привет"));
}

ZORCRATE_TEST(Charset_CP1251_переводит_кириллицу) {
  // "Привет" в русской кодировке Windows.
  const std::string cp1251 = "\xCF\xF0\xE8\xE2\xE5\xF2";
  ZORCRATE_EXPECT_EQ(zorcrate::DecodeToUtf8(cp1251, zorcrate::Charset::kCp1251),
                std::string("Привет"));
}

ZORCRATE_TEST(Charset_CP437_переводит_западные_символы) {
  // "Über" в стандартной для zip кодировке.
  const std::string cp437 = "\x9A" "ber";
  ZORCRATE_EXPECT_EQ(zorcrate::DecodeToUtf8(cp437, zorcrate::Charset::kCp437),
                std::string("Über"));
}

ZORCRATE_TEST(Charset_одни_и_те_же_байты_в_разных_кодировках_дают_разное) {
  // Это и есть причина, по которой кодировку нельзя угадать: байты
  // одинаковы, а смысл разный.
  const std::string bytes = "\xAF\xE0\xA8";
  const std::string as_cp866 = zorcrate::DecodeToUtf8(bytes, zorcrate::Charset::kCp866);
  const std::string as_cp437 = zorcrate::DecodeToUtf8(bytes, zorcrate::Charset::kCp437);
  ZORCRATE_EXPECT_FALSE(as_cp866 == as_cp437);
}

ZORCRATE_TEST(Charset_UTF8_возвращается_без_изменений) {
  const std::string utf8 = "документ.txt";
  ZORCRATE_EXPECT_EQ(zorcrate::DecodeToUtf8(utf8, zorcrate::Charset::kUtf8), utf8);
}

ZORCRATE_TEST(IsValidUtf8_принимает_правильные_последовательности) {
  ZORCRATE_EXPECT_TRUE(zorcrate::IsValidUtf8(""));
  ZORCRATE_EXPECT_TRUE(zorcrate::IsValidUtf8("plain ascii"));
  ZORCRATE_EXPECT_TRUE(zorcrate::IsValidUtf8("кириллица"));
  ZORCRATE_EXPECT_TRUE(zorcrate::IsValidUtf8("中文"));
  ZORCRATE_EXPECT_TRUE(zorcrate::IsValidUtf8("эмодзи 😀"));
}

ZORCRATE_TEST(IsValidUtf8_отвергает_неправильные_последовательности) {
  // Одиночный байт продолжения.
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\x80"));
  // Начало последовательности без продолжения.
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\xC3"));
  // Продолжение неверного вида.
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\xC3\x28"));
  // Недопустимый префикс.
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\xFE\xFF"));
}

ZORCRATE_TEST(IsValidUtf8_отвергает_переизбыточную_запись) {
  // Символ, который можно записать короче. Такие записи использовались для
  // обхода проверок, поэтому стандарт их запрещает.
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\xC0\xAF"));        // '/' в двух байтах
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\xE0\x80\xAF"));    // '/' в трёх
}

ZORCRATE_TEST(IsValidUtf8_отвергает_половины_суррогатных_пар) {
  // Такие кодовые точки существуют только в UTF-16 и в UTF-8 не кодируются.
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8("\xED\xA0\x80"));
}

ZORCRATE_TEST(IsValidUtf8_отличает_кодировки_имён) {
  // На этом различении держится распознавание имён без признака UTF-8.
  const std::string cp866 = "\xAF\xE0\xA8\xA2\xA5\xE2.txt";
  ZORCRATE_EXPECT_FALSE(zorcrate::IsValidUtf8(cp866));

  const std::string utf8 = "привет.txt";
  ZORCRATE_EXPECT_TRUE(zorcrate::IsValidUtf8(utf8));
}
