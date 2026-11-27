#include "dos_time.h"

namespace zorcrate {
namespace {

// Число дней от 1970-01-01 до заданной даты по гражданскому календарю.
//
// Алгоритм Говарда Хиннанта: работает без таблиц и без обращения к
// системным функциям, поэтому результат не зависит от часового пояса и
// настроек машины — для архиватора это обязательное свойство.
int64_t DaysFromCivil(int64_t year, unsigned month, unsigned day) {
  // Год считается с марта: тогда вставной день оказывается последним,
  // и правило високосности применяется без разрывов.
  year -= month <= 2 ? 1 : 0;
  const int64_t era = (year >= 0 ? year : year - 399) / 400;
  const int64_t year_of_era = year - era * 400;                 // [0, 399]
  // Месяц переводится в отсчёт от марта: март даёт 0, февраль — 11.
  const unsigned month_from_march = month > 2 ? month - 3 : month + 9;
  const unsigned day_of_year =
      (153u * month_from_march + 2u) / 5u + day - 1;              // [0, 365]
  const int64_t day_of_era =
      year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;  // сдвиг к эпохе 1970 года
}

// Обратное преобразование: дни от эпохи в гражданскую дату.
void CivilFromDays(int64_t days, int* year, unsigned* month, unsigned* day) {
  days += 719468;
  const int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const unsigned day_of_era = static_cast<unsigned>(days - era * 146097);
  const unsigned year_of_era =
      (day_of_era - day_of_era / 1460 + day_of_era / 36524 -
       day_of_era / 146096) / 365;
  const int64_t civil_year = static_cast<int64_t>(year_of_era) + era * 400;
  const unsigned day_of_year =
      day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const unsigned shifted_month = (5 * day_of_year + 2) / 153;

  *day = day_of_year - (153 * shifted_month + 2) / 5 + 1;
  *month = shifted_month < 10 ? shifted_month + 3 : shifted_month - 9;
  *year = static_cast<int>(civil_year + (*month <= 2 ? 1 : 0));
}

constexpr int kDosEpochYear = 1980;
constexpr int kDosMaxYear = 2107;   // год 1980 + 127

}  // namespace

int64_t UtcToUnixSeconds(int year, unsigned month, unsigned day,
                         unsigned hour, unsigned minute, unsigned second) {
  const int64_t days = DaysFromCivil(year, month, day);
  return days * 86400 + static_cast<int64_t>(hour) * 3600 +
         static_cast<int64_t>(minute) * 60 + static_cast<int64_t>(second);
}

Timestamp DosTimeToTimestamp(uint16_t dos_date, uint16_t dos_time) {
  // Разметка полей задана форматом и одинакова во всех его применениях.
  const unsigned day = dos_date & 0x1F;
  const unsigned month = (dos_date >> 5) & 0x0F;
  const int year = kDosEpochYear + static_cast<int>((dos_date >> 9) & 0x7F);

  const unsigned second = (dos_time & 0x1F) * 2;  // хранится половина секунд
  const unsigned minute = (dos_time >> 5) & 0x3F;
  const unsigned hour = (dos_time >> 11) & 0x1F;

  Timestamp stamp;
  stamp.precision = Timestamp::Precision::kTwoSeconds;

  // Повреждённые или незаполненные метки встречаются часто: архиваторы
  // записывают нули, когда времени нет. Приводим к допустимым значениям,
  // чтобы не получить дату вроде «нулевого февраля».
  const unsigned safe_month = (month >= 1 && month <= 12) ? month : 1;
  const unsigned safe_day = (day >= 1 && day <= 31) ? day : 1;
  const unsigned safe_hour = hour <= 23 ? hour : 0;
  const unsigned safe_minute = minute <= 59 ? minute : 0;
  const unsigned safe_second = second <= 59 ? second : 0;

  stamp.unix_seconds = UtcToUnixSeconds(year, safe_month, safe_day, safe_hour,
                                        safe_minute, safe_second);
  return stamp;
}

void TimestampToDosTime(const Timestamp& stamp, uint16_t* dos_date,
                        uint16_t* dos_time) {
  int64_t seconds = stamp.unix_seconds;

  // Деление с округлением вниз: для дат до 1970 года остаток должен
  // оставаться положительным.
  int64_t days = seconds / 86400;
  int64_t day_seconds = seconds % 86400;
  if (day_seconds < 0) {
    day_seconds += 86400;
    --days;
  }

  int year = 0;
  unsigned month = 0;
  unsigned day = 0;
  CivilFromDays(days, &year, &month, &day);

  unsigned hour = static_cast<unsigned>(day_seconds / 3600);
  unsigned minute = static_cast<unsigned>((day_seconds / 60) % 60);
  unsigned second = static_cast<unsigned>(day_seconds % 60);

  // Диапазон формата: с 1980 по 2107 год. Выход за границы приводим к ним,
  // иначе из-за усечения семи битов год получился бы случайным.
  if (year < kDosEpochYear) {
    year = kDosEpochYear;
    month = 1;
    day = 1;
    hour = minute = second = 0;
  } else if (year > kDosMaxYear) {
    year = kDosMaxYear;
    month = 12;
    day = 31;
    hour = 23;
    minute = 59;
    second = 58;
  }

  *dos_date = static_cast<uint16_t>(
      (static_cast<unsigned>(year - kDosEpochYear) << 9) | (month << 5) | day);
  *dos_time = static_cast<uint16_t>((hour << 11) | (minute << 5) |
                                    (second / 2));
}

}  // namespace zorcrate
