#include "deflate.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "crc32.h"

namespace zorcrate {
namespace {

constexpr size_t kWindowSize = 32768;
constexpr size_t kMinMatch = 3;
constexpr size_t kMaxMatch = 258;

// Сколько данных должно быть доступно впереди, чтобы искать совпадение.
constexpr size_t kMinLookahead = kMaxMatch + kMinMatch + 1;

// Хеш-таблица трёхбайтовых последовательностей. 15 битов — компромисс:
// меньше даёт частые столкновения, больше не улучшает поиск, но хуже
// укладывается в кэш процессора.
constexpr unsigned kHashBits = 15;
constexpr size_t kHashSize = size_t{1} << kHashBits;

// Хеш считается прямо из трёх байт, без переносимого между позициями
// состояния. Скользящий вариант быстрее, но требует обновления на каждой
// позиции: пропуск позиций, закрытых совпадением, его бы испортил.
// Длина совпадения двух последовательностей, не больше limit.
//
// Сравнение идёт машинными словами, а не байтами: поиск совпадений —
// самая горячая часть упаковщика, и побайтовое сравнение здесь означает
// кратное замедление всей работы.
inline size_t MatchLength(const uint8_t* a, const uint8_t* b, size_t limit) {
  size_t length = 0;

  while (length + sizeof(uint64_t) <= limit) {
    uint64_t left = 0;
    uint64_t right = 0;
    std::memcpy(&left, a + length, sizeof(left));
    std::memcpy(&right, b + length, sizeof(right));

    if (left != right) {
      // Номер первого несовпавшего байта. Порядок байт в слове совпадает
      // с порядком в памяти только на машинах с младшим байтом впереди,
      // поэтому для остальных остаётся побайтовый доход.
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
      const uint64_t difference = left ^ right;
#if defined(__GNUC__) || defined(__clang__)
      return length + static_cast<size_t>(__builtin_ctzll(difference)) / 8;
#else
      unsigned byte = 0;
      while (((difference >> (byte * 8)) & 0xFF) == 0) ++byte;
      return length + byte;
#endif
#else
      while (length < limit && a[length] == b[length]) ++length;
      return length;
#endif
    }
    length += sizeof(uint64_t);
  }

  while (length < limit && a[length] == b[length]) ++length;
  return length;
}

inline unsigned HashAt(const uint8_t* data) {
  return ((static_cast<unsigned>(data[0]) << 10) ^
          (static_cast<unsigned>(data[1]) << 5) ^
          static_cast<unsigned>(data[2])) &
         (kHashSize - 1);
}

// Сколько символов накапливается перед выводом блока. Чаще — больше
// служебных данных на таблицы, реже — коды хуже подходят к данным.
constexpr size_t kBlockSymbols = 16384;

// Признак конца блока в алфавите литералов и длин.
constexpr unsigned kEndOfBlock = 256;
constexpr size_t kLiteralSymbols = 288;
constexpr size_t kDistanceSymbols = 30;
constexpr size_t kCodeLengthSymbols = 19;

// Таблицы соответствия длин и дистанций их кодам (RFC 1951, 3.2.5).
constexpr uint16_t kLengthBase[29] = {
    3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistanceBase[30] = {
    1,    2,    3,    4,    5,    7,     9,     13,    17,    25,
    33,   49,   65,   97,   129,  193,   257,   385,   513,   769,
    1025, 1537, 2049, 3073, 4097, 6145,  8193,  12289, 16385, 24577};
constexpr uint8_t kDistanceExtra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
constexpr uint8_t kCodeLengthOrder[kCodeLengthSymbols] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

// Настройки поиска совпадений по уровню сжатия.
//
// good_length  — найдя совпадение такой длины, сокращаем перебор цепочки;
// max_lazy     — совпадение такой длины принимается сразу, без проверки
//                следующей позиции;
// nice_length  — достигнув такой длины, перебор прекращается;
// max_chain    — сколько позиций перебирать в цепочке столкновений.
struct LevelConfig {
  uint16_t good_length;
  uint16_t max_lazy;
  uint16_t nice_length;
  uint16_t max_chain;
  // Быстрый режим: найденное совпадение принимается сразу, без проверки
  // следующей позиции. Отложенный поиск улучшает сжатие на доли процента,
  // но примерно вдвое увеличивает число обращений к цепочке — на низких
  // уровнях это невыгодный размен.
  bool fast;
};

constexpr LevelConfig kLevels[10] = {
    {0, 0, 0, 0, false},        // 0 — без сжатия
    {4, 4, 8, 4, true},         // 1 — быстро
    {4, 5, 16, 8, true},
    {4, 6, 32, 32, true},
    {4, 4, 16, 16, false},
    {8, 16, 32, 32, false},
    {8, 16, 128, 128, false},   // 6 — по умолчанию
    {8, 32, 128, 256, false},
    {32, 128, 258, 1024, false},
    {32, 258, 258, 4096, false}, // 9 — максимально плотно
};

// Код длины совпадения.
unsigned LengthCode(unsigned length) {
  // Таблица короткая, перебор дешевле отдельной карты.
  for (unsigned i = 28; i > 0; --i) {
    if (length >= kLengthBase[i]) return i;
  }
  return 0;
}

// Код дистанции.
unsigned DistanceCode(unsigned distance) {
  for (unsigned i = 29; i > 0; --i) {
    if (distance >= kDistanceBase[i]) return i;
  }
  return 0;
}

}  // namespace

// --------------------------------------------------------------------------

class Deflater::Impl {
 public:
  Impl(Writer* output, const DeflateOptions& options)
      : options_(options),
        config_(kLevels[std::clamp(options.level, 0, 9)]),
        writer_(output) {
    window_.resize(kWindowSize * 2);
    hash_head_.assign(kHashSize, kNoPosition);
    hash_prev_.assign(kWindowSize, kNoPosition);
    literals_.reserve(kBlockSymbols);
    distances_.reserve(kBlockSymbols);
  }

  Status Start();
  Status Write(const uint8_t* data, size_t size);
  Status Finish();

  uint64_t bytes_in() const { return bytes_in_; }
  uint64_t bytes_out() const { return writer_.bytes_written(); }

 private:
  // Признак отсутствия позиции. Позиции хранятся полностью, а не младшими
  // битами: восстановить полную позицию из обрезанной нельзя, а ошибка в
  // ней даёт ссылку за пределы окна, которую распаковщик отвергнет.
  static constexpr uint32_t kNoPosition = UINT32_MAX;

  Status Process(bool flush_all);
  Status ProcessFast(bool flush_all);
  Status SlideWindow();
  Status EmitBlock(bool last_block);

  uint32_t InsertHash(size_t position);
  size_t FindLongestMatch(size_t position, uint32_t chain_start,
                          size_t minimum_length, size_t previous_length,
                          size_t* match_start) const;

  void AddLiteral(uint8_t value);
  void AddMatch(unsigned length, unsigned distance);

  // Оценки размеров блока в битах — по ним выбирается его тип.
  Status BuildTrees();
  uint64_t DynamicBlockBits() const;
  uint64_t FixedBlockBits() const;
  uint64_t StoredBlockBits() const;

  Status WriteDynamicBlock(bool last_block);
  Status WriteFixedBlock(bool last_block);
  Status WriteStoredBlock(bool last_block);
  Status WriteSymbols(const HuffmanEncoder& literals,
                      const HuffmanEncoder& distances);

  DeflateOptions options_;
  LevelConfig config_;
  BitWriter writer_;

  std::vector<uint8_t> window_;
  size_t window_end_ = 0;      // сколько данных лежит в окне
  size_t position_ = 0;        // текущая позиция разбора
  size_t lookahead_ = 0;       // данных впереди позиции
  uint64_t total_shift_ = 0;   // сколько уже вытеснено из окна

  std::vector<uint32_t> hash_head_;   // последняя позиция с данным хешем
  std::vector<uint32_t> hash_prev_;   // предыдущая позиция с тем же хешем

  // Состояние отложенного поиска. Приём такой: найдя совпадение, не
  // выводим его сразу, а проверяем следующую позицию — там может оказаться
  // длиннее. Тогда текущий байт выгоднее записать литералом. Это заметно
  // улучшает сжатие на тексте и исходном коде.
  size_t match_length_ = kMinMatch - 1;
  size_t match_start_ = 0;
  bool match_available_ = false;

  std::vector<uint16_t> literals_;
  std::vector<uint16_t> distances_;
  // Сколько байт исходных данных уже представлено символами блока. Считать
  // по position_ нельзя: при отложенном решении последний байт ещё не
  // превращён в символ.
  size_t block_bytes_ = 0;

  // Начало данных текущего блока вычисляется от текущей позиции, а не
  // хранится отдельно.
  //
  // Хранимое значение приходилось бы поправлять при каждом сдвиге окна, и
  // любая пропущенная поправка давала бы указатель за пределы буфера —
  // именно так и возникала запись блока без сжатия из чужой памяти.
  //
  // Отрицательный результат означает, что начало блока уже вытеснено из
  // окна. Блок от этого не портится: его символы накоплены, и подходит
  // любой тип, кроме блока без сжатия, которому нужны исходные данные.
  int64_t BlockStartOffset() const {
    return static_cast<int64_t>(position_) - (match_available_ ? 1 : 0) -
           static_cast<int64_t>(block_bytes_);
  }

  bool StoredBlockPossible() const {
    return BlockStartOffset() >= 0 && block_bytes_ <= 65535;
  }
  std::array<uint32_t, kLiteralSymbols> literal_freq_{};
  std::array<uint32_t, kDistanceSymbols> distance_freq_{};

  HuffmanEncoder literal_tree_;
  HuffmanEncoder distance_tree_;
  HuffmanEncoder code_length_tree_;
  std::vector<uint8_t> code_length_sequence_;
  std::vector<uint8_t> code_length_extra_;
  std::array<uint32_t, kCodeLengthSymbols> code_length_freq_{};
  size_t code_length_count_ = 0;

  uint64_t bytes_in_ = 0;
  Crc32 crc_;
  uint32_t adler_low_ = 1;
  uint32_t adler_high_ = 0;
  bool started_ = false;
};

// --------------------------------------------------------------------------
// Оболочки
// --------------------------------------------------------------------------

Status Deflater::Impl::Start() {
  if (started_) return Status::Ok();
  started_ = true;

  switch (options_.wrapper) {
    case DeflateWrapper::kRaw:
      break;

    case DeflateWrapper::kZlib: {
      // Метод 8 и окно 32 КБ; два байта заголовка подбираются так, чтобы
      // их значение делилось на 31 — это предусмотренная форматом проверка.
      const uint8_t cmf = 0x78;
      uint8_t flg = 0;
      const unsigned level_bits = options_.level >= 9   ? 3u
                                  : options_.level >= 6 ? 2u
                                  : options_.level >= 2 ? 1u
                                                        : 0u;
      flg = static_cast<uint8_t>(level_bits << 6);
      const unsigned remainder =
          ((static_cast<unsigned>(cmf) << 8) | flg) % 31u;
      if (remainder != 0) flg = static_cast<uint8_t>(flg + (31 - remainder));
      ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(cmf, 8));
      ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(flg, 8));
      break;
    }

    case DeflateWrapper::kGzip: {
      // Минимальный заголовок: без имени файла и дополнительных полей.
      const uint8_t header[10] = {0x1F, 0x8B, 8, 0, 0, 0, 0, 0, 0, 0xFF};
      for (const uint8_t byte : header) {
        ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(byte, 8));
      }
      break;
    }
  }
  return Status::Ok();
}

// --------------------------------------------------------------------------
// Подача данных
// --------------------------------------------------------------------------

// Возвращает последнюю позицию с тем же хешем и заносит текущую в таблицу.
uint32_t Deflater::Impl::InsertHash(size_t position) {
  if (position + kMinMatch > window_end_) return kNoPosition;

  const unsigned hash = HashAt(&window_[position]);
  const uint32_t previous = hash_head_[hash];

  hash_prev_[position & (kWindowSize - 1)] = previous;
  hash_head_[hash] = static_cast<uint32_t>(position);
  return previous;
}

// minimum_length — длина, которую новое совпадение обязано превзойти.
// previous_length — что нашлось на предыдущей позиции; по ней решается,
// насколько тщательно искать здесь.
//
// Это разные величины, и смешивать их нельзя: от первой зависит
// правильность отбора, от второй — время работы.
size_t Deflater::Impl::FindLongestMatch(size_t position, uint32_t chain_start,
                                        size_t minimum_length,
                                        size_t previous_length,
                                        size_t* match_start) const {
  const size_t available = std::min(lookahead_, kMaxMatch);
  if (available < kMinMatch) return 0;

  unsigned chain_left = config_.max_chain;
  // Если на предыдущей позиции уже нашлось длинное совпадение, перебирать
  // цепочку целиком незачем: выигрыш от продолжения мал, а время растёт
  // пропорционально. Без этого сокращения упаковщик на высоких уровнях
  // тратит почти всё время на перебор заведомо худших кандидатов.
  if (previous_length >= config_.good_length) chain_left >>= 2;

  const uint8_t* const scan = &window_[position];
  size_t best_length = minimum_length;
  size_t best_start = 0;

  // Дальше этой позиции ссылаться нельзя: предел дистанции в формате.
  const size_t limit = position > kWindowSize ? position - kWindowSize : 0;

  // Отбраковка кандидатов до полного сравнения.
  //
  // Проверяются два места сразу: пара байт на границе лучшего найденного
  // совпадения и пара байт в его начале. Кандидат, не прошедший обе
  // проверки, заведомо не даст совпадения длиннее текущего, а стоят они
  // два чтения вместо полного прохода по данным. На этой проверке
  // отсеивается подавляющее большинство цепочки, и именно она определяет
  // скорость упаковки в целом.
  const auto load16 = [](const uint8_t* p) {
    uint16_t value = 0;
    std::memcpy(&value, p, sizeof(value));
    return value;
  };

  uint16_t scan_start = load16(scan);
  uint16_t scan_end = best_length >= 1 ? load16(scan + best_length - 1) : 0;

  uint32_t candidate = chain_start;

  while (chain_left-- > 0 && candidate != kNoPosition) {
    const size_t at = candidate;
    if (at < limit || at >= position) break;   // вне окна или не позади

    const uint8_t* const match = &window_[at];

    if (best_length >= kMinMatch) {
      if (load16(match + best_length - 1) != scan_end ||
          load16(match) != scan_start) {
        candidate = hash_prev_[at & (kWindowSize - 1)];
        continue;
      }
    }

    const size_t length = MatchLength(scan, match, available);

    if (length > best_length) {
      best_length = length;
      best_start = at;
      if (length >= config_.nice_length) break;   // достаточно хорошо
      if (length >= available) break;             // длиннее некуда
      // Граница сдвинулась — проверять нужно уже по ней.
      scan_end = load16(scan + best_length - 1);
    }

    candidate = hash_prev_[at & (kWindowSize - 1)];
  }

  if (best_length < kMinMatch) return 0;
  *match_start = best_start;
  return best_length;
}

void Deflater::Impl::AddLiteral(uint8_t value) {
  literals_.push_back(value);
  distances_.push_back(0);
  ++literal_freq_[value];
  ++block_bytes_;
}

void Deflater::Impl::AddMatch(unsigned length, unsigned distance) {
  literals_.push_back(static_cast<uint16_t>(length - kMinMatch));
  distances_.push_back(static_cast<uint16_t>(distance));
  ++literal_freq_[257 + LengthCode(length)];
  ++distance_freq_[DistanceCode(distance)];
  block_bytes_ += length;
}

Status Deflater::Impl::SlideWindow() {
  // Сдвигаем содержимое на половину окна: старшая половина становится
  // младшей, освобождая место под новые данные. Ссылки назад достают до
  // 32 КБ, поэтому столько истории нужно сохранить.
  std::memmove(window_.data(), window_.data() + kWindowSize, kWindowSize);

  position_ -= kWindowSize;
  window_end_ -= kWindowSize;
  total_shift_ += kWindowSize;
  // Начало блока поправлять не нужно: оно вычисляется от позиции разбора,
  // которая только что сдвинулась вместе с данными.

  // Позиции в таблице сдвигаются вместе с данными; вышедшие за окно
  // помечаются отсутствующими.
  for (uint32_t& entry : hash_head_) {
    entry = (entry == kNoPosition || entry < kWindowSize)
                ? kNoPosition
                : entry - static_cast<uint32_t>(kWindowSize);
  }
  for (uint32_t& entry : hash_prev_) {
    entry = (entry == kNoPosition || entry < kWindowSize)
                ? kNoPosition
                : entry - static_cast<uint32_t>(kWindowSize);
  }
  return Status::Ok();
}

// Разбор без отложенного решения: найденное совпадение принимается сразу.
//
// Отличается от основного ещё одним: позиции внутри длинного совпадения
// не заносятся в таблицу. Поиск по ним почти ничего не даёт, а вставка
// каждой стоит обращения к памяти — на быстрых уровнях это заметная доля
// всей работы.
Status Deflater::Impl::ProcessFast(bool flush_all) {
  const size_t required = flush_all ? 1 : kMinLookahead;

  while (lookahead_ >= required) {
    uint32_t chain = kNoPosition;
    if (lookahead_ >= kMinMatch) chain = InsertHash(position_);

    size_t match_length = 0;
    size_t match_start = 0;
    if (chain != kNoPosition && lookahead_ >= kMinMatch) {
      match_length = FindLongestMatch(position_, chain, kMinMatch - 1, 0,
                                      &match_start);
    }

    if (match_length >= kMinMatch) {
      AddMatch(static_cast<unsigned>(match_length),
               static_cast<unsigned>(position_ - match_start));

      // Внутрь длинного совпадения не заглядываем: пропуск вставок здесь
      // и даёт основной выигрыш в скорости.
      const bool insert_covered = match_length <= config_.max_lazy;
      lookahead_ -= match_length;

      if (insert_covered) {
        size_t left = match_length - 1;
        while (left-- > 0) {
          ++position_;
          if (position_ + kMinMatch <= window_end_) InsertHash(position_);
        }
        ++position_;
      } else {
        position_ += match_length;
      }
    } else {
      AddLiteral(window_[position_]);
      ++position_;
      --lookahead_;
    }

    if (literals_.size() >= kBlockSymbols) {
      ZORCRATE_RETURN_IF_ERROR(EmitBlock(false));
    }
  }
  return Status::Ok();
}

Status Deflater::Impl::Process(bool flush_all) {
  if (config_.fast) return ProcessFast(flush_all);

  // Пока поток не закончен, впереди нужен запас: совпадение могло бы
  // продолжиться в данных, которых ещё нет. На завершении разбираем всё.
  const size_t required = flush_all ? 1 : kMinLookahead;

  while (lookahead_ >= required) {
    // Текущая позиция заносится в таблицу до поиска, и оттуда же берётся
    // начало цепочки позиций с таким же хешем.
    uint32_t chain = kNoPosition;
    if (lookahead_ >= kMinMatch) chain = InsertHash(position_);

    const size_t previous_length = match_length_;
    const size_t previous_start = match_start_;
    match_length_ = kMinMatch - 1;

    // Искать новое совпадение незачем, если предыдущее уже достаточно
    // длинное: принимаем его без проверки.
    if (chain != kNoPosition && previous_length < config_.max_lazy &&
        lookahead_ >= kMinMatch) {
      size_t found_start = 0;
      const size_t found = FindLongestMatch(position_, chain, kMinMatch - 1,
                                            previous_length, &found_start);
      if (found >= kMinMatch) {
        match_length_ = found;
        match_start_ = found_start;
      }
    }

    if (previous_length >= kMinMatch && match_length_ <= previous_length) {
      // Предыдущее совпадение не хуже нового — выводим его.
      const size_t distance = position_ - 1 - previous_start;
      AddMatch(static_cast<unsigned>(previous_length),
               static_cast<unsigned>(distance));

      // Позиции внутри совпадения тоже заносим в таблицу: по ним будут
      // искать дальнейшие совпадения. За край данных при этом не выходим.
      const size_t insert_until = position_ + lookahead_ - kMinMatch;
      lookahead_ -= previous_length - 1;

      size_t left = previous_length - 2;
      while (left-- > 0) {
        ++position_;
        if (position_ <= insert_until) InsertHash(position_);
      }
      ++position_;

      match_available_ = false;
      match_length_ = kMinMatch - 1;
    } else if (match_available_) {
      // Новое совпадение лучше: предыдущий байт уходит литералом, а
      // решение по текущему откладывается.
      AddLiteral(window_[position_ - 1]);
      ++position_;
      --lookahead_;
    } else {
      // Первое совпадение в цепочке решений: ничего не выводим, ждём
      // следующей позиции.
      match_available_ = true;
      ++position_;
      --lookahead_;
    }

    if (literals_.size() >= kBlockSymbols) {
      ZORCRATE_RETURN_IF_ERROR(EmitBlock(false));
    }
  }

  // На завершении остаётся неразрешённый отложенный байт.
  if (flush_all && match_available_) {
    AddLiteral(window_[position_ - 1]);
    match_available_ = false;
  }
  return Status::Ok();
}

Status Deflater::Impl::Write(const uint8_t* data, size_t size) {
  ZORCRATE_RETURN_IF_ERROR(Start());
  bytes_in_ += size;

  if (options_.wrapper == DeflateWrapper::kGzip) crc_.Update(data, size);
  if (options_.wrapper == DeflateWrapper::kZlib) {
    constexpr uint32_t kModulus = 65521;
    for (size_t i = 0; i < size; ++i) {
      adler_low_ = (adler_low_ + data[i]) % kModulus;
      adler_high_ = (adler_high_ + adler_low_) % kModulus;
    }
  }

  size_t offset = 0;
  while (offset < size) {
    if (window_end_ == window_.size()) {
      ZORCRATE_RETURN_IF_ERROR(Process(false));

      // Отложенное решение разрешаем до сдвига: позиция найденного
      // совпадения иначе могла бы оказаться за пределами окна. Теряется
      // одна возможная ссылка на каждые 32 КБ — на сжатии не отражается.
      if (match_available_) {
        AddLiteral(window_[position_ - 1]);
        match_available_ = false;
        match_length_ = kMinMatch - 1;
      }

      ZORCRATE_RETURN_IF_ERROR(SlideWindow());
    }

    const size_t room = window_.size() - window_end_;
    const size_t chunk = std::min(room, size - offset);
    std::memcpy(&window_[window_end_], data + offset, chunk);
    window_end_ += chunk;
    lookahead_ += chunk;
    offset += chunk;

    ZORCRATE_RETURN_IF_ERROR(Process(false));
  }
  return Status::Ok();
}

Status Deflater::Impl::Finish() {
  ZORCRATE_RETURN_IF_ERROR(Start());
  ZORCRATE_RETURN_IF_ERROR(Process(true));
  ZORCRATE_RETURN_IF_ERROR(EmitBlock(true));
  ZORCRATE_RETURN_IF_ERROR(writer_.AlignToByte());

  switch (options_.wrapper) {
    case DeflateWrapper::kRaw:
      break;

    case DeflateWrapper::kZlib: {
      // Adler-32 записывается старшим байтом вперёд.
      const uint32_t adler = (adler_high_ << 16) | adler_low_;
      for (int shift = 24; shift >= 0; shift -= 8) {
        ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits((adler >> shift) & 0xFF, 8));
      }
      break;
    }

    case DeflateWrapper::kGzip: {
      // Сначала CRC-32, затем размер по модулю 2^32, младшим байтом вперёд.
      const uint32_t crc = crc_.value();
      for (int shift = 0; shift < 32; shift += 8) {
        ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits((crc >> shift) & 0xFF, 8));
      }
      const uint32_t size = static_cast<uint32_t>(bytes_in_);
      for (int shift = 0; shift < 32; shift += 8) {
        ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits((size >> shift) & 0xFF, 8));
      }
      break;
    }
  }

  return writer_.Finish();
}

// --------------------------------------------------------------------------
// Вывод блока
// --------------------------------------------------------------------------

// Собирает последовательность длин кодов с повторами: подряд идущие
// одинаковые длины и серии нулей кодируются особыми символами, иначе
// таблица занимала бы заметную часть блока.
Status Deflater::Impl::BuildTrees() {
  ZORCRATE_RETURN_IF_ERROR(
      literal_tree_.Build(literal_freq_.data(), kLiteralSymbols));
  ZORCRATE_RETURN_IF_ERROR(
      distance_tree_.Build(distance_freq_.data(), kDistanceSymbols));

  // Сколько длин реально передавать: хвостовые нули можно не передавать.
  size_t literal_count = kLiteralSymbols;
  while (literal_count > 257 && literal_tree_.length(literal_count - 1) == 0) {
    --literal_count;
  }
  size_t distance_count = kDistanceSymbols;
  while (distance_count > 1 && distance_tree_.length(distance_count - 1) == 0) {
    --distance_count;
  }

  std::vector<uint8_t> all_lengths;
  all_lengths.reserve(literal_count + distance_count);
  for (size_t i = 0; i < literal_count; ++i) {
    all_lengths.push_back(literal_tree_.length(i));
  }
  for (size_t i = 0; i < distance_count; ++i) {
    all_lengths.push_back(distance_tree_.length(i));
  }

  code_length_sequence_.clear();
  code_length_extra_.clear();
  code_length_freq_.fill(0);

  size_t i = 0;
  while (i < all_lengths.size()) {
    const uint8_t value = all_lengths[i];
    size_t run = 1;
    while (i + run < all_lengths.size() && all_lengths[i + run] == value) {
      ++run;
    }

    if (value == 0) {
      // Серии нулей: 3-10 кодируются символом 17, 11-138 — символом 18.
      while (run >= 11) {
        const size_t take = std::min<size_t>(run, 138);
        code_length_sequence_.push_back(18);
        code_length_extra_.push_back(static_cast<uint8_t>(take - 11));
        ++code_length_freq_[18];
        run -= take;
        i += take;
      }
      while (run >= 3) {
        const size_t take = std::min<size_t>(run, 10);
        code_length_sequence_.push_back(17);
        code_length_extra_.push_back(static_cast<uint8_t>(take - 3));
        ++code_length_freq_[17];
        run -= take;
        i += take;
      }
      while (run > 0) {
        code_length_sequence_.push_back(0);
        code_length_extra_.push_back(0);
        ++code_length_freq_[0];
        --run;
        ++i;
      }
      continue;
    }

    // Первое вхождение передаётся как есть, последующие — повтором.
    code_length_sequence_.push_back(value);
    code_length_extra_.push_back(0);
    ++code_length_freq_[value];
    --run;
    ++i;

    while (run >= 3) {
      const size_t take = std::min<size_t>(run, 6);
      code_length_sequence_.push_back(16);
      code_length_extra_.push_back(static_cast<uint8_t>(take - 3));
      ++code_length_freq_[16];
      run -= take;
      i += take;
    }
    while (run > 0) {
      code_length_sequence_.push_back(value);
      code_length_extra_.push_back(0);
      ++code_length_freq_[value];
      --run;
      ++i;
    }
  }

  code_length_count_ = literal_count * 1000 + distance_count;  // упаковано
  ZORCRATE_RETURN_IF_ERROR(code_length_tree_.Build(code_length_freq_.data(),
                                              kCodeLengthSymbols, 7));
  return Status::Ok();
}

uint64_t Deflater::Impl::DynamicBlockBits() const {
  uint64_t bits = 3 + 5 + 5 + 4;   // заголовок блока и размеры таблиц

  // Длины кодов для таблицы длин: по 3 бита каждая.
  size_t transmitted = kCodeLengthSymbols;
  while (transmitted > 4 &&
         code_length_tree_.length(kCodeLengthOrder[transmitted - 1]) == 0) {
    --transmitted;
  }
  bits += transmitted * 3;

  // Сама последовательность длин.
  for (size_t i = 0; i < code_length_sequence_.size(); ++i) {
    const uint8_t symbol = code_length_sequence_[i];
    bits += code_length_tree_.length(symbol);
    if (symbol == 16) bits += 2;
    if (symbol == 17) bits += 3;
    if (symbol == 18) bits += 7;
  }

  // Данные.
  bits += literal_tree_.EstimateBits(literal_freq_.data());
  bits += distance_tree_.EstimateBits(distance_freq_.data());

  // Дополнительные биты длин и дистанций.
  for (size_t i = 0; i < 29; ++i) {
    bits += static_cast<uint64_t>(literal_freq_[257 + i]) * kLengthExtra[i];
  }
  for (size_t i = 0; i < kDistanceSymbols; ++i) {
    bits += static_cast<uint64_t>(distance_freq_[i]) * kDistanceExtra[i];
  }
  return bits;
}

uint64_t Deflater::Impl::FixedBlockBits() const {
  uint64_t bits = 3;   // заголовок блока

  // Длины кодов в фиксированной таблице заданы форматом.
  for (size_t symbol = 0; symbol < kLiteralSymbols; ++symbol) {
    const unsigned length = symbol < 144   ? 8
                            : symbol < 256 ? 9
                            : symbol < 280 ? 7
                                           : 8;
    bits += static_cast<uint64_t>(literal_freq_[symbol]) * length;
  }
  for (size_t i = 0; i < kDistanceSymbols; ++i) {
    bits += static_cast<uint64_t>(distance_freq_[i]) * 5;
  }
  for (size_t i = 0; i < 29; ++i) {
    bits += static_cast<uint64_t>(literal_freq_[257 + i]) * kLengthExtra[i];
  }
  for (size_t i = 0; i < kDistanceSymbols; ++i) {
    bits += static_cast<uint64_t>(distance_freq_[i]) * kDistanceExtra[i];
  }
  return bits;
}

uint64_t Deflater::Impl::StoredBlockBits() const {
  // Заголовок, выравнивание и две длины — пять байт служебных данных.
  return (block_bytes_ + 5) * 8 + 7;
}

Status Deflater::Impl::WriteSymbols(const HuffmanEncoder& literals,
                                    const HuffmanEncoder& distances) {
  for (size_t i = 0; i < literals_.size(); ++i) {
    const uint16_t value = literals_[i];
    const uint16_t distance = distances_[i];

    if (distance == 0) {
      ZORCRATE_RETURN_IF_ERROR(
          writer_.WriteCode(literals.code(value), literals.length(value)));
      continue;
    }

    const unsigned length = value + kMinMatch;
    const unsigned length_code = LengthCode(length);
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteCode(literals.code(257 + length_code),
                                          literals.length(257 + length_code)));
    if (kLengthExtra[length_code] != 0) {
      ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(length - kLengthBase[length_code],
                                            kLengthExtra[length_code]));
    }

    const unsigned distance_code = DistanceCode(distance);
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteCode(distances.code(distance_code),
                                          distances.length(distance_code)));
    if (kDistanceExtra[distance_code] != 0) {
      ZORCRATE_RETURN_IF_ERROR(
          writer_.WriteBits(distance - kDistanceBase[distance_code],
                            kDistanceExtra[distance_code]));
    }
  }

  return writer_.WriteCode(literals.code(kEndOfBlock),
                           literals.length(kEndOfBlock));
}

Status Deflater::Impl::WriteDynamicBlock(bool last_block) {
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(last_block ? 1 : 0, 1));
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(2, 2));   // тип: свои коды

  const size_t literal_count = code_length_count_ / 1000;
  const size_t distance_count = code_length_count_ % 1000;

  size_t transmitted = kCodeLengthSymbols;
  while (transmitted > 4 &&
         code_length_tree_.length(kCodeLengthOrder[transmitted - 1]) == 0) {
    --transmitted;
  }

  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(
      static_cast<uint32_t>(literal_count - 257), 5));
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(
      static_cast<uint32_t>(distance_count - 1), 5));
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(
      static_cast<uint32_t>(transmitted - 4), 4));

  for (size_t i = 0; i < transmitted; ++i) {
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(
        code_length_tree_.length(kCodeLengthOrder[i]), 3));
  }

  for (size_t i = 0; i < code_length_sequence_.size(); ++i) {
    const uint8_t symbol = code_length_sequence_[i];
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteCode(code_length_tree_.code(symbol),
                                          code_length_tree_.length(symbol)));
    if (symbol == 16) {
      ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(code_length_extra_[i], 2));
    } else if (symbol == 17) {
      ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(code_length_extra_[i], 3));
    } else if (symbol == 18) {
      ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(code_length_extra_[i], 7));
    }
  }

  return WriteSymbols(literal_tree_, distance_tree_);
}

Status Deflater::Impl::WriteFixedBlock(bool last_block) {
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(last_block ? 1 : 0, 1));
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(1, 2));   // тип: готовые коды

  // Длины фиксированной таблицы заданы форматом (RFC 1951, 3.2.6) и не
  // подбираются: распаковщик ожидает в точности эти значения.
  HuffmanEncoder literals;
  std::array<uint8_t, kLiteralSymbols> literal_lengths{};
  for (size_t symbol = 0; symbol < kLiteralSymbols; ++symbol) {
    literal_lengths[symbol] = symbol < 144   ? 8
                              : symbol < 256 ? 9
                              : symbol < 280 ? 7
                                             : 8;
  }
  ZORCRATE_RETURN_IF_ERROR(
      literals.BuildFromLengths(literal_lengths.data(), kLiteralSymbols));

  // Дистанций в формате 30, но пятибитный код вмещает 32 значения, и
  // объявить нужно все: иначе канонические коды разойдутся со стандартом.
  HuffmanEncoder distances;
  std::array<uint8_t, 32> distance_lengths{};
  distance_lengths.fill(5);
  ZORCRATE_RETURN_IF_ERROR(
      distances.BuildFromLengths(distance_lengths.data(), 32));

  return WriteSymbols(literals, distances);
}

Status Deflater::Impl::WriteStoredBlock(bool last_block) {
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(last_block ? 1 : 0, 1));
  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(0, 2));   // тип: без сжатия
  ZORCRATE_RETURN_IF_ERROR(writer_.AlignToByte());

  const size_t raw_size = block_bytes_;
  const int64_t start = BlockStartOffset();

  // Защита от собственной ошибки: сюда нельзя попасть, когда данных блока
  // в окне уже нет, но цена промаха — чтение чужой памяти.
  if (start < 0 || static_cast<size_t>(start) + raw_size > window_end_) {
    return Fail(Error::kInternal,
                "данные блока без сжатия вне окна: начало " +
                    std::to_string(start) + ", длина " +
                    std::to_string(raw_size) + ", в окне " +
                    std::to_string(window_end_));
  }

  ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(static_cast<uint32_t>(raw_size), 16));
  ZORCRATE_RETURN_IF_ERROR(
      writer_.WriteBits(static_cast<uint32_t>(~raw_size & 0xFFFF), 16));
  return writer_.WriteBytes(&window_[static_cast<size_t>(start)], raw_size);
}

Status Deflater::Impl::EmitBlock(bool last_block) {
  if (literals_.empty() && !last_block) return Status::Ok();


  // Пустой последний блок всё равно нужен: поток обязан завершаться блоком
  // с признаком последнего.
  if (literals_.empty() && last_block) {
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(1, 1));
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(1, 2));   // фиксированные коды
    // Признак конца блока в фиксированной таблице — семибитный нулевой код.
    ZORCRATE_RETURN_IF_ERROR(writer_.WriteBits(0, 7));
    return Status::Ok();
  }

  ++literal_freq_[kEndOfBlock];   // признак конца тоже кодируется
  ZORCRATE_RETURN_IF_ERROR(BuildTrees());

  const uint64_t dynamic_bits = DynamicBlockBits();
  const uint64_t fixed_bits = FixedBlockBits();
  // Блок без сжатия хранит длину в 16 битах, поэтому длиннее не бывает,
  // и требует исходных данных в окне.
  const uint64_t stored_bits =
      StoredBlockPossible() ? StoredBlockBits() : UINT64_MAX;

  // Выбираем самый дешёвый способ. Для несжимаемых данных это блок без
  // сжатия, для коротких — готовые коды, иначе свои.
  if (stored_bits <= dynamic_bits && stored_bits <= fixed_bits) {
    ZORCRATE_RETURN_IF_ERROR(WriteStoredBlock(last_block));
  } else if (fixed_bits <= dynamic_bits) {
    ZORCRATE_RETURN_IF_ERROR(WriteFixedBlock(last_block));
  } else {
    ZORCRATE_RETURN_IF_ERROR(WriteDynamicBlock(last_block));
  }

  literals_.clear();
  distances_.clear();
  literal_freq_.fill(0);
  distance_freq_.fill(0);
  block_bytes_ = 0;
  return Status::Ok();
}

// --------------------------------------------------------------------------

Deflater::Deflater(Writer* output, const DeflateOptions& options)
    : impl_(std::make_unique<Impl>(output, options)) {}

Deflater::~Deflater() = default;

Status Deflater::Write(const void* data, size_t size) {
  if (size == 0) return Status::Ok();
  return impl_->Write(static_cast<const uint8_t*>(data), size);
}

Status Deflater::Finish() { return impl_->Finish(); }

uint64_t Deflater::bytes_in() const { return impl_->bytes_in(); }
uint64_t Deflater::bytes_out() const { return impl_->bytes_out(); }

Status Deflate(Reader* input, Writer* output, const DeflateOptions& options) {
  if (input == nullptr || output == nullptr) {
    return Fail(Error::kInvalidArgument, "поток не задан");
  }

  Deflater deflater(output, options);
  std::vector<uint8_t> buffer(256 * 1024);

  for (;;) {
    Result<size_t> got = input->Read(buffer.data(), buffer.size());
    if (!got.ok()) return got.status();
    if (got.value() == 0) break;
    ZORCRATE_RETURN_IF_ERROR(deflater.Write(buffer.data(), got.value()));
  }
  return deflater.Finish();
}

}  // namespace zorcrate
