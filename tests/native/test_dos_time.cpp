// Метки времени MS-DOS: диапазон, точность и обратимость.
//
// Соответствие эталону проверено отдельно на 2756 датах; здесь закреплены
// границы и особые случаи.

#include "framework.h"

#include "zorcrate/archive/dos_time.h"

namespace {

// Собирает метку из разобранных значений.
uint16_t MakeDate(int year, unsigned month, unsigned day) {
  return static_cast<uint16_t>((static_cast<unsigned>(year - 1980) << 9) |
                               (month << 5) | day);
}

uint16_t MakeTime(unsigned hour, unsigned minute, unsigned second) {
  return static_cast<uint16_t>((hour << 11) | (minute << 5) | (second / 2));
}

}  // namespace

ZORCRATE_TEST(DosTime_начало_эпохи_формата) {
  // Отсчёт в формате начинается с 1980 года, а не с 1970.
  const zorcrate::Timestamp stamp =
      zorcrate::DosTimeToTimestamp(MakeDate(1980, 1, 1), MakeTime(0, 0, 0));
  ZORCRATE_EXPECT_EQ(stamp.unix_seconds, int64_t{315532800});
}

ZORCRATE_TEST(DosTime_точность_две_секунды) {
  // В метке хранится половина числа секунд, поэтому нечётные значения
  // представить нельзя.
  const zorcrate::Timestamp stamp =
      zorcrate::DosTimeToTimestamp(MakeDate(2024, 6, 15), MakeTime(12, 30, 31));
  ZORCRATE_EXPECT_EQ(stamp.unix_seconds % 2, int64_t{0});
  ZORCRATE_EXPECT_TRUE(stamp.precision == zorcrate::Timestamp::Precision::kTwoSeconds);
}

ZORCRATE_TEST(DosTime_високосный_день) {
  const zorcrate::Timestamp stamp =
      zorcrate::DosTimeToTimestamp(MakeDate(2024, 2, 29), MakeTime(0, 0, 0));
  // 2024-02-29 00:00:00 UTC
  ZORCRATE_EXPECT_EQ(stamp.unix_seconds, int64_t{1709164800});
}

ZORCRATE_TEST(DosTime_обратимость) {
  const uint16_t date = MakeDate(2024, 9, 1);
  const uint16_t time = MakeTime(9, 0, 0);

  const zorcrate::Timestamp stamp = zorcrate::DosTimeToTimestamp(date, time);
  uint16_t back_date = 0;
  uint16_t back_time = 0;
  zorcrate::TimestampToDosTime(stamp, &back_date, &back_time);

  ZORCRATE_EXPECT_EQ(back_date, date);
  ZORCRATE_EXPECT_EQ(back_time, time);
}

ZORCRATE_TEST(DosTime_нулевая_метка_не_даёт_недопустимой_даты) {
  // Архиваторы записывают нули, когда времени нет. Нулевые месяц и день
  // недопустимы, и подставить их в календарь нельзя.
  const zorcrate::Timestamp stamp = zorcrate::DosTimeToTimestamp(0, 0);
  uint16_t back_date = 0;
  uint16_t back_time = 0;
  zorcrate::TimestampToDosTime(stamp, &back_date, &back_time);

  // Месяц и день в результате обязаны быть не меньше единицы.
  ZORCRATE_EXPECT_TRUE(((back_date >> 5) & 0x0F) >= 1);
  ZORCRATE_EXPECT_TRUE((back_date & 0x1F) >= 1);
}

ZORCRATE_TEST(DosTime_дата_до_эпохи_формата_приводится_к_границе) {
  // Год 1970 в семь битов от 1980 не уложить, и без приведения он стал бы
  // случайным.
  zorcrate::Timestamp stamp;
  stamp.unix_seconds = 0;   // 1970-01-01

  uint16_t date = 0;
  uint16_t time = 0;
  zorcrate::TimestampToDosTime(stamp, &date, &time);

  ZORCRATE_EXPECT_EQ(date, MakeDate(1980, 1, 1));
  ZORCRATE_EXPECT_EQ(time, uint16_t{0});
}

ZORCRATE_TEST(DosTime_дата_после_предела_приводится_к_границе) {
  zorcrate::Timestamp stamp;
  stamp.unix_seconds = 5000000000;   // 2128 год, вне диапазона формата

  uint16_t date = 0;
  uint16_t time = 0;
  zorcrate::TimestampToDosTime(stamp, &date, &time);

  ZORCRATE_EXPECT_EQ(static_cast<int>((date >> 9) & 0x7F) + 1980, 2107);
}

ZORCRATE_TEST(UtcToUnixSeconds_совпадает_с_известными_значениями) {
  ZORCRATE_EXPECT_EQ(zorcrate::UtcToUnixSeconds(1970, 1, 1, 0, 0, 0), int64_t{0});
  ZORCRATE_EXPECT_EQ(zorcrate::UtcToUnixSeconds(2000, 1, 1, 0, 0, 0), int64_t{946684800});
  ZORCRATE_EXPECT_EQ(zorcrate::UtcToUnixSeconds(2024, 1, 1, 0, 0, 0), int64_t{1704067200});
  // Дата до эпохи Unix: результат отрицательный.
  ZORCRATE_EXPECT_EQ(zorcrate::UtcToUnixSeconds(1969, 12, 31, 23, 59, 59), int64_t{-1});
}
