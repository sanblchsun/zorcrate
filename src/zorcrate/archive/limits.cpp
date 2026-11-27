#include "limits.h"

namespace zorcrate {
namespace {

std::string Bytes(uint64_t value) {
  // Пределы называются в единицах, понятных человеку: сообщение об ошибке
  // читает пользователь, а не разработчик.
  const char* const units[] = {"Б", "КБ", "МБ", "ГБ", "ТБ"};
  double scaled = static_cast<double>(value);
  size_t unit = 0;
  while (scaled >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
    scaled /= 1024.0;
    ++unit;
  }
  std::string number = std::to_string(static_cast<uint64_t>(scaled + 0.5));
  return number + " " + units[unit];
}

}  // namespace

Limits Limits::Unlimited() {
  Limits limits;
  limits.max_entries = UINT64_MAX;
  limits.max_total_unpacked = UINT64_MAX;
  limits.max_entry_unpacked = UINT64_MAX;
  limits.max_compression_ratio = UINT64_MAX;
  limits.max_nesting_depth = UINT32_MAX;
  limits.max_dictionary_size = UINT64_MAX;
  limits.max_path_length = UINT32_MAX;
  return limits;
}

Status LimitTracker::AddUnpacked(uint64_t bytes) {
  // Переполнение здесь означало бы обход предела, поэтому проверяем до
  // сложения.
  if (bytes > limits_.max_total_unpacked - total_unpacked_) {
    return Fail(Error::kLimitExceeded,
                "суммарный размер распакованных данных превысил " +
                    Bytes(limits_.max_total_unpacked) +
                    ". Если архив действительно такой большой, предел можно "
                    "поднять");
  }
  total_unpacked_ += bytes;
  return Status::Ok();
}

Status LimitTracker::CheckEntrySize(uint64_t declared_size) const {
  if (declared_size > limits_.max_entry_unpacked) {
    return Fail(Error::kLimitExceeded,
                "элемент объявляет размер " + Bytes(declared_size) +
                    ", предел для одного элемента " +
                    Bytes(limits_.max_entry_unpacked));
  }
  return Status::Ok();
}

Status LimitTracker::CheckRatio(uint64_t unpacked, uint64_t packed) const {
  // У мелких файлов отношение скачет из-за служебных данных формата.
  if (unpacked < limits_.ratio_check_threshold) return Status::Ok();
  if (packed == 0) return Status::Ok();  // нечего сравнивать

  const uint64_t ratio = unpacked / packed;
  if (ratio > limits_.max_compression_ratio) {
    return Fail(Error::kLimitExceeded,
                "подозрительное отношение сжатия " + std::to_string(ratio) +
                    ":1 (" + Bytes(packed) + " разворачиваются в " +
                    Bytes(unpacked) +
                    "). Похоже на архив-бомбу; если архив доверенный, проверку "
                    "можно отключить");
  }
  return Status::Ok();
}

Status LimitTracker::CheckEntryCount(uint64_t count) const {
  if (count > limits_.max_entries) {
    return Fail(Error::kLimitExceeded,
                "архив объявляет " + std::to_string(count) +
                    " элементов, предел " +
                    std::to_string(limits_.max_entries));
  }
  return Status::Ok();
}

Status LimitTracker::CheckDictionarySize(uint64_t bytes) const {
  if (bytes > limits_.max_dictionary_size) {
    return Fail(Error::kLimitExceeded,
                "для распаковки требуется словарь " + Bytes(bytes) +
                    ", предел " + Bytes(limits_.max_dictionary_size));
  }
  return Status::Ok();
}

Status LimitTracker::CheckNesting(uint32_t depth) const {
  if (depth > limits_.max_nesting_depth) {
    return Fail(Error::kLimitExceeded,
                "глубина вложенности архивов " + std::to_string(depth) +
                    " превысила предел " +
                    std::to_string(limits_.max_nesting_depth));
  }
  return Status::Ok();
}

}  // namespace zorcrate
