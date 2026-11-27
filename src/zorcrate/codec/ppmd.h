// ppmd.h — распаковка PPMd вариант H (PPMd7), метода сжатия 7z и zip.
//
// Устройство принципиально иное, чем у LZMA и deflate: совпадений здесь нет
// вовсе. Вместо них строится модель — для каждого контекста (несколько
// предыдущих байт) ведётся статистика того, какие байты за ним встречались,
// и следующий байт кодируется арифметически по этой статистике. Модель
// обновляется на ходу, поэтому распаковщик обязан повторять её шаги в
// точности: любое расхождение — и дальше идёт мусор.
//
// Из этого следуют два свойства, заметных пользователю. Текст и однородные
// данные PPMd сжимает лучше LZMA, а уже сжатое — хуже. И памяти он требует
// столько, сколько задал сжиматель: поле в заголовке архива, до 4 ГБ.
//
// Код модели взят из LZMA SDK (общественное достояние), где он происходит
// от PPMd var.H Дмитрия Шкарина. Повторять его с нуля нельзя: совместимость
// требует побитового совпадения правил обновления модели, то есть всё равно
// получился бы перевод того же кода.

#pragma once

#include <cstdint>
#include <memory>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class PpmdDecoder : public Reader {
 public:
  // properties — 5 байт заголовка 7z: порядок модели и размер памяти.
  // unpacked_size нужен, потому что признак конца данных в 7z не ставится.
  // max_memory — предохранитель против заявленных в архиве гигабайт.
  static Result<std::unique_ptr<PpmdDecoder>> Create(Reader* source,
                                                     const uint8_t* properties,
                                                     size_t properties_size,
                                                     uint64_t unpacked_size,
                                                     uint64_t max_memory);

  ~PpmdDecoder() override;

  PpmdDecoder(const PpmdDecoder&) = delete;
  PpmdDecoder& operator=(const PpmdDecoder&) = delete;

  Result<size_t> Read(void* buffer, size_t size) override;

 private:
  struct State;
  explicit PpmdDecoder(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

// Сколько памяти потребует распаковка. Проверить предел нужно до выделения.
Result<uint64_t> PpmdMemorySize(const uint8_t* properties,
                                size_t properties_size);

}  // namespace zorcrate
