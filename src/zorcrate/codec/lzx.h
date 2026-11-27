// lzx.h — распаковка LZX, метода сжатия архивов CAB и справки CHM.
//
// LZX похож на deflate по устройству — совпадения и литералы, кодированные
// по Хаффману, — но плотнее за счёт четырёх отличий:
//
//   1. Повторяемые смещения. Три последних использованных расстояния
//      хранятся отдельно и кодируются одним символом: повторные ссылки на
//      те же места обходятся почти даром.
//   2. Отдельное дерево для выровненных смещений: младшие три бита
//      расстояния кодируются своим кодом, а не читаются как есть.
//   3. Преобразование вызовов x86: относительные адреса команд CALL
//      переводятся в абсолютные, отчего одинаковые вызовы в машинном коде
//      становятся похожими и лучше сжимаются.
//   4. Длины кодов передаются разностями от предыдущего блока, а не
//      целиком.
//
// Поток читается кадрами по 32 КБ: столько же, сколько содержит один блок
// данных CAB.

#pragma once

#include <cstdint>
#include <memory>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class LzxDecoder {
 public:
  // Размер кадра задан форматом и совпадает с размером блока данных CAB.
  static constexpr size_t kFrameSize = 32768;

  // window_bits — двоичный логарифм размера окна, от 15 до 21. В CAB он
  // записан в старшем байте поля метода сжатия.
  static Result<std::unique_ptr<LzxDecoder>> Create(uint32_t window_bits);

  ~LzxDecoder();

  LzxDecoder(const LzxDecoder&) = delete;
  LzxDecoder& operator=(const LzxDecoder&) = delete;

  // Распаковывает очередной кадр. size не больше kFrameSize; меньше он
  // бывает только у последнего кадра.
  Status DecodeFrame(Reader* source, uint8_t* out, size_t size);

 private:
  struct State;
  explicit LzxDecoder(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace zorcrate
