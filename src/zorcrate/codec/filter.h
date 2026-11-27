// filter.h — фильтры 7z: обратимые преобразования перед сжатием.
//
// Сами по себе они ничего не сжимают. Delta заменяет значения разностями
// соседних — звук и несжатые изображения после этого сжимаются заметно
// лучше. Преобразования переходов пересчитывают в машинном коде
// относительные адреса вызовов в абсолютные: одинаковые вызовы начинают
// выглядеть одинаково, и сжатие исполняемых файлов улучшается на проценты.
//
// Перестановка байт (Swap2, Swap4) к сжатию отношения не имеет вовсе: она
// меняет порядок байт в двух- и четырёхбайтовых группах. Нужна для данных,
// записанных с обратным порядком байт, — после перестановки значения
// выглядят как на своей архитектуре, и фильтр Delta к ним применим.
//
// Преобразования переходов берутся из LZMA SDK, перестановка байт своя: в
// SDK её нет, а делать там нечего. Остальное здесь — увязка с потоками.
// Тонкость в том, что преобразование переходов работает по выровненным
// кускам и оставляет необработанный хвост: его нельзя отдать наружу, пока
// не подойдут следующие байты.

#pragma once

#include <cstdint>
#include <memory>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class FilterReader : public Reader {
 public:
  enum class Kind {
    kDelta,
    kX86,
    kArm,
    kArmThumb,
    kArm64,
    kPowerPc,
    kSparc,
    kIa64,
    kRiscV,
    kSwap2,
    kSwap4,
  };

  // properties нужны только для Delta: один байт, расстояние минус единица.
  // У остальных фильтров свойств нет.
  static Result<std::unique_ptr<FilterReader>> Create(
      Reader* source, Kind kind, const uint8_t* properties,
      size_t properties_size);

  ~FilterReader() override;

  FilterReader(const FilterReader&) = delete;
  FilterReader& operator=(const FilterReader&) = delete;

  Result<size_t> Read(void* buffer, size_t size) override;

 private:
  struct State;
  explicit FilterReader(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace zorcrate
