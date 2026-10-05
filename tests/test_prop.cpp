// PropVariant — единственный канал метаданных из движка, поэтому проверяем
// в том числе «пустые» случаи: для многих форматов свойств просто нет.

#include "framework.h"

#include <windows.h>
#include <oleauto.h>

#include "core/zor_prop.h"

ZOR_TEST(PropVariant_пустой_отдаёт_значения_по_умолчанию) {
  zor::PropVariant prop;
  ZOR_EXPECT_TRUE(prop.IsEmpty());
  ZOR_EXPECT_FALSE(prop.AsBool());
  ZOR_EXPECT_TRUE(prop.AsBool(true));          // значение по умолчанию
  ZOR_EXPECT_EQ(prop.AsUInt64(), 0ull);
  ZOR_EXPECT_EQ(prop.AsUInt64(42), 42ull);
  ZOR_EXPECT_EQ(prop.AsString(), std::wstring(L""));
  ZOR_EXPECT_EQ(prop.AsString(L"нет"), std::wstring(L"нет"));
}

ZOR_TEST(PropVariant_читает_целые_любой_ширины) {
  // Размер файла разные обработчики отдают как UI4 или UI8.
  {
    zor::PropVariant prop;
    PROPVARIANT* raw = prop.Receive();
    raw->vt = VT_UI4;
    raw->ulVal = 123456;
    ZOR_EXPECT_EQ(prop.AsUInt64(), 123456ull);
    ZOR_EXPECT_EQ(prop.AsUInt32(), 123456u);
  }
  {
    zor::PropVariant prop;
    PROPVARIANT* raw = prop.Receive();
    raw->vt = VT_UI8;
    raw->uhVal.QuadPart = 5368709120ull;  // 5 ГБ — больше 32 бит
    ZOR_EXPECT_EQ(prop.AsUInt64(), 5368709120ull);
  }
}

ZOR_TEST(PropVariant_читает_строку) {
  zor::PropVariant prop;
  PROPVARIANT* raw = prop.Receive();
  raw->vt = VT_BSTR;
  raw->bstrVal = SysAllocString(L"папка/файл.txt");
  ZOR_EXPECT_EQ(prop.AsString(), std::wstring(L"папка/файл.txt"));
  // Освобождение — на совести PropVariantClear в деструкторе.
}

ZOR_TEST(PropVariant_нулевая_метка_времени_считается_отсутствующей) {
  zor::PropVariant prop;
  PROPVARIANT* raw = prop.Receive();
  raw->vt = VT_FILETIME;
  raw->filetime.dwLowDateTime = 0;
  raw->filetime.dwHighDateTime = 0;

  FILETIME out{};
  // Иначе в списке файлов вместо прочерка показывался бы 1601 год.
  ZOR_EXPECT_FALSE(prop.AsFileTime(&out));
}

ZOR_TEST(PropVariant_читает_непустую_метку_времени) {
  zor::PropVariant prop;
  PROPVARIANT* raw = prop.Receive();
  raw->vt = VT_FILETIME;
  raw->filetime.dwLowDateTime = 0xD53E8000;
  raw->filetime.dwHighDateTime = 0x01DA0000;

  FILETIME out{};
  ZOR_EXPECT_TRUE(prop.AsFileTime(&out));
  ZOR_EXPECT_EQ(out.dwHighDateTime, 0x01DA0000u);
}

ZOR_TEST(PropVariant_читает_GUID_из_двоичного_BSTR) {
  // Так движок отдаёт kClassID: BSTR, внутри 16 байт, а не текст.
  const GUID expected = {0x23170F69, 0x40C1, 0x278A,
                         {0x10, 0x00, 0x00, 0x01, 0x10, 0x07, 0x00, 0x00}};

  zor::PropVariant prop;
  PROPVARIANT* raw = prop.Receive();
  raw->vt = VT_BSTR;
  raw->bstrVal = SysAllocStringByteLen(reinterpret_cast<const char*>(&expected),
                                       sizeof(GUID));

  GUID actual{};
  ZOR_EXPECT_TRUE(prop.AsGuid(&actual));
  ZOR_EXPECT_TRUE(actual == expected);
}

ZOR_TEST(PropVariant_не_принимает_GUID_неверной_длины) {
  zor::PropVariant prop;
  PROPVARIANT* raw = prop.Receive();
  raw->vt = VT_BSTR;
  raw->bstrVal = SysAllocStringByteLen("short", 5);

  GUID actual{};
  ZOR_EXPECT_FALSE(prop.AsGuid(&actual));
}
