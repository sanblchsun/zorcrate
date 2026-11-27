// bit_reader.h — чтение битовых полей из потока, младшими битами вперёд.
//
// Такой порядок задан в deflate (RFC 1951): биты внутри байта берутся от
// младшего к старшему, а многобитовые значения собираются младшей частью
// вперёд. Для кодов Хаффмана это неверно — они читаются по одному биту и
// наращиваются в обратном порядке, поэтому выдача одиночного бита здесь
// отдельная операция.

#pragma once

#include <cstddef>
#include <cstdint>

#include "../io/stream.h"
#include "../zorcrate_status.h"

namespace zorcrate {

class BitReader {
 public:
  explicit BitReader(Reader* source) : source_(source) {}

  // Читает count битов (не больше 32) как число.
  Result<uint32_t> ReadBits(unsigned count);

  // Один бит.
  Result<unsigned> ReadBit();

  // Заглядывает вперёд, не потребляя битов. Нужен для декодирования по
  // таблице: сначала смотрим следующие биты, по ним узнаём длину кода,
  // и только потом потребляем ровно её.
  //
  // У конца данных битов может не хватить — недостающие считаются нулями.
  // Это не ошибка: настоящий код окажется короче, а слишком длинный
  // отсечётся при попытке его потребить.
  Result<uint32_t> PeekBits(unsigned count);

  // Потребляет биты, ранее полученные через PeekBits.
  Status ConsumeBits(unsigned count);

  // Отбрасывает остаток текущего байта. В deflate так начинаются
  // несжатые блоки.
  void AlignToByte();

  // Читает size байт подряд, начиная с границы байта.
  //
  // Нужен для блоков без сжатия, которыми кодируются уже сжатые данные:
  // jpeg, видео, архив внутри архива. Побитовое чтение таких блоков делает
  // распаковку несжимаемых файлов на порядок медленнее, поэтому данные
  // переносятся крупными порциями, минуя битовый накопитель.
  //
  // Вызывать после AlignToByte.
  Status ReadAlignedBytes(uint8_t* destination, size_t size);

  // --- Быстрый путь ---
  //
  // Декодирование символа трогает поток несколько раз подряд, и возвращать
  // из каждого обращения Result нельзя: он содержит Status со строкой, то
  // есть работу с динамической памятью на каждый бит. Поэтому биты на весь
  // шаг набираются одним вызовом Ensure, а дальше читаются без проверок.

  // Набирает в буфер не меньше count битов (не больше 56). Ошибку возвращает
  // только при сбое ввода-вывода: конец данных ошибкой не считается, и
  // недостающие биты остаются нулями.
  Status Ensure(unsigned count);

  // Возвращает следующие count битов, не потребляя. Требует, чтобы биты уже
  // были набраны вызовом Ensure.
  uint32_t Peek(unsigned count) const {
    return static_cast<uint32_t>(bit_buffer_ & ((uint64_t{1} << count) - 1));
  }

  // Отбрасывает count битов. Требует, чтобы они были в буфере.
  void Drop(unsigned count) {
    bit_buffer_ >>= count;
    bit_count_ -= count;
  }

  // Сколько битов сейчас в буфере: по нему видно, не исчерпаны ли данные.
  unsigned buffered() const { return bit_count_; }

  // Байты, уже прочитанные из источника. Нужно, чтобы вызывающий код знал,
  // где закончился сжатый поток: в zip за ним сразу идут другие данные.
  uint64_t bytes_consumed() const { return bytes_read_; }

  // Биты, лежащие в буфере непрочитанными. Вместе с bytes_consumed даёт
  // точную границу потока.
  unsigned bits_buffered() const { return bit_count_; }

  // Прочитан ли весь источник и исчерпан ли буфер.
  bool exhausted() const { return source_done_ && bit_count_ == 0; }

 private:
  Status Refill(unsigned needed);

  // Наполняет буфер, не считая конец данных ошибкой.
  Status FillSoft(unsigned needed);

  Reader* source_;

  // Накопитель: младшие bit_count_ битов — непрочитанные данные.
  uint64_t bit_buffer_ = 0;
  unsigned bit_count_ = 0;

  // Буфер исходных байт: чтение по одному байту из Reader слишком дорого.
  static constexpr size_t kChunkSize = 256 * 1024;
  uint8_t chunk_[kChunkSize] = {};
  size_t chunk_size_ = 0;
  size_t chunk_position_ = 0;

  uint64_t bytes_read_ = 0;
  bool source_done_ = false;
};

}  // namespace zorcrate
