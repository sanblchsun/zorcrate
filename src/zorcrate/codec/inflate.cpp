#include "inflate.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "bit_reader.h"
#include "crc32.h"

namespace zorcrate {
namespace {

constexpr size_t kWindowSize = 32768;      // максимальная дистанция ссылки
constexpr size_t kWindowSize64 = 65536;    // она же в Deflate64
constexpr unsigned kMaxMatch = 258;        // самое длинное совпадение
constexpr unsigned kMaxMatch64 = 65538;    // оно же в Deflate64
constexpr unsigned kMaxCodeBits = 15;      // предел длины кода Хаффмана
constexpr unsigned kMaxSymbols = 288;      // литералы, длины и конец блока
constexpr unsigned kEndOfBlock = 256;

// Таблицы из RFC 1951, раздел 3.2.5. Код длины 257+i даёт длину
// kLengthBase[i] плюс kLengthExtra[i] дополнительных битов.
constexpr uint16_t kLengthBase[29] = {
    3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
    31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLengthExtra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
    2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};

// Кодов расстояния 32, но в обычном deflate последние два недопустимы:
// они достают дальше, чем окно в 32 КБ. В Deflate64 они как раз и
// покрывают вторую половину окна.
constexpr uint16_t kDistanceBase[32] = {
    1,    2,    3,    4,    5,    7,     9,     13,    17,    25,
    33,   49,   65,   97,   129,  193,   257,   385,   513,   769,
    1025, 1537, 2049, 3073, 4097, 6145,  8193,  12289, 16385, 24577,
    32769, 49153};
constexpr uint8_t kDistanceExtra[32] = {
    0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
    6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13,
    14, 14};

// Длины кодов для таблицы длин кодов передаются в этом порядке: частые
// значения идут первыми, чтобы хвост можно было не передавать.
constexpr uint8_t kCodeLengthOrder[19] = {16, 17, 18, 0, 8,  7, 9,  6, 10,
                                          5,  11, 4,  12, 3, 13, 2, 14, 1, 15};

// --------------------------------------------------------------------------
// Таблица Хаффмана
//
// Коды канонические: восстанавливаются по одним длинам. Декодирование идёт
// по биту с наращиванием кода, как в образцовой реализации RFC. Этот способ
// медленнее табличного поиска, зато проверяет корректность набора кодов и
// не требует таблиц на 32 КБ для каждого блока.
// --------------------------------------------------------------------------

// Декодирование идёт в два уровня.
//
// Большинство символов закодированы короткими кодами, поэтому для первых
// kFastBits битов строится таблица прямого поиска: по значению битов сразу
// известен символ и длина его кода. Один взгляд в таблицу вместо обхода по
// биту ускоряет распаковку примерно на порядок.
//
// Редкие длинные коды в таблицу не помещаются — для них остаётся обход по
// биту с наращиванием кода, как в образцовой реализации RFC.
class HuffmanTable {
 public:
  Status Build(const uint8_t* lengths, size_t symbol_count);

  // Возвращает символ, либо -1 если код не распознан.
  //
  // Результат намеренно не Result<>: он содержит Status со строкой, и его
  // создание на каждый символ стоит дороже самого декодирования. Ошибку
  // вызывающий код оформляет сам — один раз, уже вне горячего цикла.
  //
  // Требует, чтобы биты были набраны: вызывающий делает Ensure на весь шаг.
  int Decode(BitReader* bits) const;

 private:
  static constexpr unsigned kFastBits = 9;
  static constexpr size_t kFastSize = size_t{1} << kFastBits;

  struct FastEntry {
    uint16_t symbol = 0;
    // 0 означает, что код длиннее kFastBits и нужен медленный путь.
    uint8_t length = 0;
  };

  int DecodeSlow(BitReader* bits) const;

  std::array<FastEntry, kFastSize> fast_{};

  // Сколько кодов имеет каждую длину.
  std::array<uint16_t, kMaxCodeBits + 1> count_{};
  // Символы, упорядоченные по длине кода, затем по значению.
  std::vector<uint16_t> symbols_;
};

// Код Хаффмана наращивается от старшего бита, а из потока биты приходят от
// младшего. Чтобы искать по таблице прямо по сырым битам потока, код
// записывается в неё в обращённом порядке.
unsigned ReverseBits(unsigned value, unsigned bit_count) {
  unsigned result = 0;
  for (unsigned i = 0; i < bit_count; ++i) {
    result = (result << 1) | ((value >> i) & 1u);
  }
  return result;
}

Status HuffmanTable::Build(const uint8_t* lengths, size_t symbol_count) {
  count_.fill(0);
  for (size_t i = 0; i < symbol_count; ++i) {
    if (lengths[i] > kMaxCodeBits) {
      return Fail(Error::kDataError, "длина кода Хаффмана превышает 15 битов");
    }
    ++count_[lengths[i]];
  }

  // Проверка набора по неравенству Крафта. Переполнение означает, что
  // кодов больше, чем вместимо при таких длинах, — данные повреждены.
  int left = 1;
  for (unsigned length = 1; length <= kMaxCodeBits; ++length) {
    left <<= 1;
    left -= count_[length];
    if (left < 0) {
      return Fail(Error::kDataError,
                  "набор кодов Хаффмана переполнен на длине " +
                      std::to_string(length));
    }
  }

  // left > 0 означает неполный набор: существуют последовательности битов,
  // которым не соответствует символ. В общем случае это повреждение, но
  // есть законное исключение — набор не более чем из одного кода.
  //
  // Так кодируются два частых случая: пустой поток, где из литералов нужен
  // только признак конца блока, и блок без ссылок назад, где таблица
  // дистанций пуста. Условие проверяет, что все символы либо не
  // используются (длина 0), либо имеют длину 1, то есть кодов не больше
  // одного.
  if (left > 0 && symbol_count != static_cast<size_t>(count_[0]) +
                                      static_cast<size_t>(count_[1])) {
    return Fail(Error::kDataError, "набор кодов Хаффмана неполон");
  }

  // Смещение первого символа каждой длины.
  std::array<uint16_t, kMaxCodeBits + 2> offsets{};
  offsets[1] = 0;
  for (unsigned length = 1; length <= kMaxCodeBits; ++length) {
    offsets[length + 1] = static_cast<uint16_t>(offsets[length] +
                                                count_[length]);
  }

  symbols_.assign(symbol_count, 0);
  {
    std::array<uint16_t, kMaxCodeBits + 2> cursor = offsets;
    for (size_t i = 0; i < symbol_count; ++i) {
      if (lengths[i] != 0) {
        symbols_[cursor[lengths[i]]++] = static_cast<uint16_t>(i);
      }
    }
  }

  // Таблица прямого поиска для коротких кодов.
  fast_.fill(FastEntry{});

  unsigned code = 0;
  for (unsigned length = 1; length <= kMaxCodeBits; ++length) {
    const unsigned codes_here = count_[length];

    if (length <= kFastBits) {
      for (unsigned i = 0; i < codes_here; ++i) {
        const uint16_t symbol = symbols_[offsets[length] + i];
        const unsigned reversed = ReverseBits(code + i, length);
        // Все значения старших битов, не входящих в код, ведут к тому же
        // символу, поэтому заполняется каждая подходящая ячейка.
        const unsigned step = 1u << length;
        for (unsigned index = reversed; index < kFastSize; index += step) {
          fast_[index].symbol = symbol;
          fast_[index].length = static_cast<uint8_t>(length);
        }
      }
    }

    code = (code + codes_here) << 1;
  }

  return Status::Ok();
}

int HuffmanTable::Decode(BitReader* bits) const {
  const FastEntry& entry = fast_[bits->Peek(kFastBits)];
  if (entry.length != 0) {
    // Код мог «найтись» на нулях, которыми дополнен исчерпанный поток.
    if (entry.length > bits->buffered()) return -1;
    bits->Drop(entry.length);
    return entry.symbol;
  }
  return DecodeSlow(bits);
}

int HuffmanTable::DecodeSlow(BitReader* bits) const {
  int code = 0;    // накопленный код
  int first = 0;   // первый код текущей длины
  int index = 0;   // позиция первого символа текущей длины

  for (unsigned length = 1; length <= kMaxCodeBits; ++length) {
    if (bits->buffered() == 0) return -1;
    code |= static_cast<int>(bits->Peek(1));
    bits->Drop(1);

    const int count = count_[length];
    if (code - first < count) {
      return static_cast<int>(symbols_[static_cast<size_t>(index) +
                                       static_cast<size_t>(code - first)]);
    }

    index += count;
    first = (first + count) << 1;
    code <<= 1;
  }
  return -1;  // код длиннее 15 битов: данные повреждены
}

// --------------------------------------------------------------------------
// Окно вывода
//
// Ссылки назад достают до 32 КБ, поэтому столько уже выданных данных нужно
// держать под рукой. Буфер вдвое больше: в его свободную часть пишутся новые
// данные, а по заполнении отдаются наружу, и последние 32 КБ сдвигаются
// в начало.
// --------------------------------------------------------------------------

class OutputWindow {
 public:
  // window — наибольшая дистанция ссылки, max_match — самое длинное
  // совпадение. Буфер берётся на два окна плюс совпадение: запас в целое
  // окно нужен, чтобы сдвиг происходил не на каждом шаге распаковки.
  OutputWindow(Writer* output, uint64_t limit, size_t window, size_t max_match)
      : output_(output), limit_(limit), window_(window) {
    buffer_.resize(window * 2 + max_match);
  }

  size_t max_distance() const { return window_; }

  // Заполняет окно данными, которые уже «как бы выданы»: на них можно
  // ссылаться назад, но наружу они не идут и в контрольные суммы не входят.
  void Preset(const uint8_t* data, size_t size) {
    if (size > window_) {
      data += size - window_;
      size = window_;
    }
    std::memcpy(buffer_.data(), data, size);
    size_ = size;
    pending_ = 0;
    dictionary_ = size;
  }

  // Готовит место под bytes байт, при необходимости отдавая накопленное.
  // Вызывается один раз на шаг распаковки, а не на каждый байт.
  Status Reserve(unsigned bytes) {
    if (buffer_.size() - size_ < bytes) return Drain();
    return Status::Ok();
  }

  // Запись без возврата Status: он содержит строку, и его создание на
  // каждый байт стоит дороже самой записи. Требует предварительного
  // Reserve; false означает, что исчерпан предел вывода, и ошибку
  // оформляет вызывающий код.
  bool PutLiteral(uint8_t value) {
    if (total_ >= limit_) return false;
    buffer_[size_++] = value;
    ++pending_;
    ++total_;
    return true;
  }

  // Проверяет ссылку назад. Вынесено из копирования, чтобы горячий путь
  // не содержал построения сообщений об ошибках.
  bool MatchIsValid(unsigned distance) const {
    // Выход за начало данных означает повреждённый поток, а выход за окно —
    // чтение чужой памяти; после сдвига буфера в нём последние 32 КБ.
    return distance != 0 &&
           static_cast<uint64_t>(distance) <= total_ + dictionary_ &&
           distance <= size_;
  }

  // Копирует length байт, отстоящих назад на distance. Требует
  // предварительного Reserve на length байт. false означает исчерпанный
  // предел вывода.
  //
  // Области могут пересекаться: при distance меньше length это повторение,
  // которым кодируются длинные однообразные участки.
  bool CopyMatch(unsigned distance, unsigned length) {
    if (length > limit_ - total_) return false;

    const size_t source = size_ - distance;

    if (distance >= length) {
      // Перекрытия нет — копируется одним куском.
      std::memcpy(&buffer_[size_], &buffer_[source], length);
    } else {
      // Перекрытие: содержимое удваивается, пока не наберётся нужная длина.
      // Так повторение длиной 258 при дистанции 1 обходится несколькими
      // вызовами вместо 258 присваиваний.
      size_t written = 0;
      while (written < length) {
        const size_t chunk =
            std::min<size_t>(distance + written, length - written);
        std::memcpy(&buffer_[size_ + written], &buffer_[source], chunk);
        written += chunk;
      }
    }

    size_ += length;
    pending_ += length;
    total_ += length;
    return true;
  }

  // Участок для записи size байт напрямую, без промежуточного буфера.
  // Требует предварительного Reserve; после записи вызывается Commit.
  uint8_t* WriteSpace() { return &buffer_[size_]; }

  void Commit(size_t size) {
    size_ += size;
    pending_ += size;
    total_ += size;
  }

  // Сколько ещё можно записать до предела вывода.
  uint64_t remaining_limit() const { return limit_ - total_; }

  // Отдаёт накопленное, не завершая поток. Нужно вытягивающему чтению:
  // данные должны доходить до запрашивающего, не дожидаясь, пока
  // заполнится буфер окна.
  Status Flush() { return FlushPending(); }

  Status Finish() { return FlushPending(); }

  uint64_t total() const { return total_; }

  // Хвост окна: продолжение следующего блока MSZIP ссылается именно на него.
  const uint8_t* window_data() const { return buffer_.data(); }
  size_t window_size() const { return size_; }

  // Контрольная сумма всех выданных данных: нужна оболочкам zlib и gzip.
  void EnableChecksums(bool crc32, bool adler32) {
    compute_crc32_ = crc32;
    compute_adler32_ = adler32;
  }

  uint32_t crc32() const { return crc_.value(); }
  uint32_t adler32() const { return (adler_high_ << 16) | adler_low_; }

 private:
  // Отдаёт накопленное наружу, попутно обновляя контрольные суммы. Через
  // этот путь обязаны проходить все данные, включая последнюю порцию,
  // иначе суммы считаются не по всему потоку.
  Status FlushPending() {
    if (pending_ == 0) return Status::Ok();
    const uint8_t* start = &buffer_[size_ - pending_];
    if (compute_crc32_) crc_.Update(start, pending_);
    if (compute_adler32_) UpdateAdler(start, pending_);
    ZORCRATE_RETURN_IF_ERROR(output_->Write(start, pending_));
    pending_ = 0;
    return Status::Ok();
  }

  Status Drain() {
    ZORCRATE_RETURN_IF_ERROR(FlushPending());
    // Оставляем последнее окно — на него могут ссылаться следующие блоки.
    const size_t keep = std::min(size_, window_);
    std::memmove(buffer_.data(), &buffer_[size_ - keep], keep);
    size_ = keep;
    return Status::Ok();
  }

  void UpdateAdler(const uint8_t* data, size_t size) {
    // Adler-32 по RFC 1950: две суммы по модулю 65521.
    constexpr uint32_t kModulus = 65521;
    uint32_t low = adler_low_;
    uint32_t high = adler_high_;
    for (size_t i = 0; i < size; ++i) {
      low = (low + data[i]) % kModulus;
      high = (high + low) % kModulus;
    }
    adler_low_ = low;
    adler_high_ = high;
  }

  Writer* output_;
  uint64_t limit_;
  size_t window_;
  std::vector<uint8_t> buffer_;
  size_t size_ = 0;       // занято в буфере, включая сохранённое окно
  size_t pending_ = 0;    // из них ещё не отдано наружу
  size_t dictionary_ = 0; // сколько из окна пришло из начального словаря
  uint64_t total_ = 0;

  bool compute_crc32_ = false;
  bool compute_adler32_ = false;
  Crc32 crc_;
  uint32_t adler_low_ = 1;
  uint32_t adler_high_ = 0;
};

// --------------------------------------------------------------------------
// Таблицы для блоков с фиксированными кодами (RFC 1951, 3.2.6)
// --------------------------------------------------------------------------

Status BuildFixedTables(HuffmanTable* literals, HuffmanTable* distances) {
  uint8_t literal_lengths[kMaxSymbols];
  for (unsigned i = 0; i < 144; ++i) literal_lengths[i] = 8;
  for (unsigned i = 144; i < 256; ++i) literal_lengths[i] = 9;
  for (unsigned i = 256; i < 280; ++i) literal_lengths[i] = 7;
  for (unsigned i = 280; i < 288; ++i) literal_lengths[i] = 8;
  ZORCRATE_RETURN_IF_ERROR(literals->Build(literal_lengths, 288));

  // Дистанций в формате 30, а пятибитный код вмещает 32 значения, поэтому
  // набор из 30 кодов неполон. Объявляем все 32: набор становится полным,
  // а неиспользуемые коды 30 и 31 отсекаются при декодировании проверкой
  // допустимости символа дистанции.
  uint8_t distance_lengths[32];
  for (unsigned i = 0; i < 32; ++i) distance_lengths[i] = 5;
  return distances->Build(distance_lengths, 32);
}

// --------------------------------------------------------------------------
// Чтение таблиц блока с динамическими кодами (RFC 1951, 3.2.7)
// --------------------------------------------------------------------------

Status ReadDynamicTables(BitReader* bits, bool deflate64,
                         HuffmanTable* literals,
                         HuffmanTable* distances) {
  Result<uint32_t> literal_count = bits->ReadBits(5);
  if (!literal_count.ok()) return literal_count.status();
  Result<uint32_t> distance_count = bits->ReadBits(5);
  if (!distance_count.ok()) return distance_count.status();
  Result<uint32_t> length_count = bits->ReadBits(4);
  if (!length_count.ok()) return length_count.status();

  const unsigned literals_total = literal_count.value() + 257;
  const unsigned distances_total = distance_count.value() + 1;
  const unsigned lengths_total = length_count.value() + 4;

  if (literals_total > 286 || distances_total > (deflate64 ? 32u : 30u)) {
    return Fail(Error::kDataError,
                "в заголовке блока указано недопустимое число кодов");
  }

  // Сначала таблица, которой закодированы сами длины кодов.
  uint8_t code_lengths[19] = {};
  for (unsigned i = 0; i < lengths_total; ++i) {
    Result<uint32_t> value = bits->ReadBits(3);
    if (!value.ok()) return value.status();
    code_lengths[kCodeLengthOrder[i]] = static_cast<uint8_t>(value.value());
  }

  HuffmanTable length_table;
  ZORCRATE_RETURN_IF_ERROR(length_table.Build(code_lengths, 19));

  // Затем сами длины кодов, с повторами.
  std::vector<uint8_t> lengths(literals_total + distances_total, 0);
  size_t index = 0;

  while (index < lengths.size()) {
    ZORCRATE_RETURN_IF_ERROR(bits->Ensure(kMaxCodeBits + 7));
    const int symbol = length_table.Decode(bits);
    if (symbol < 0) {
      return Fail(Error::kDataError,
                  "код в таблице длин не распознан: данные повреждены");
    }

    if (symbol < 16) {
      lengths[index++] = static_cast<uint8_t>(symbol);
      continue;
    }

    unsigned repeat = 0;
    uint8_t value = 0;

    if (symbol == 16) {
      // Повторить предыдущую длину от 3 до 6 раз.
      if (index == 0) {
        return Fail(Error::kDataError,
                    "повтор длины кода в начале таблицы: нечего повторять");
      }
      value = lengths[index - 1];
      Result<uint32_t> extra = bits->ReadBits(2);
      if (!extra.ok()) return extra.status();
      repeat = 3 + extra.value();
    } else if (symbol == 17) {
      Result<uint32_t> extra = bits->ReadBits(3);
      if (!extra.ok()) return extra.status();
      repeat = 3 + extra.value();      // нули, от 3 до 10
    } else {
      Result<uint32_t> extra = bits->ReadBits(7);
      if (!extra.ok()) return extra.status();
      repeat = 11 + extra.value();     // нули, от 11 до 138
    }

    if (index + repeat > lengths.size()) {
      return Fail(Error::kDataError,
                  "повтор длин кодов выходит за пределы таблицы");
    }
    std::fill_n(lengths.begin() + static_cast<ptrdiff_t>(index), repeat, value);
    index += repeat;
  }

  // Символ конца блока обязан быть закодирован, иначе блок невозможно
  // завершить.
  if (lengths[kEndOfBlock] == 0) {
    return Fail(Error::kDataError, "в блоке не закодирован признак конца");
  }

  ZORCRATE_RETURN_IF_ERROR(literals->Build(lengths.data(), literals_total));
  return distances->Build(lengths.data() + literals_total, distances_total);
}

// --------------------------------------------------------------------------
// Основной цикл
// --------------------------------------------------------------------------

// Распаковщик блоков с возможностью остановиться и продолжить.
//
// Остановка нужна вытягивающему чтению: в архивах 7z поток deflate читают
// по запросу, порциями, и распаковщик обязан прерваться, когда у
// запрашивающего кончилось место, а потом продолжить с того же места.
// Поэтому состояние — тип блока, его таблицы, остаток несжатых данных —
// живёт в полях, а не в локальных переменных цикла.
class BlockDecoder {
 public:
  BlockDecoder(BitReader* bits, OutputWindow* window, bool deflate64)
      : bits_(bits), window_(window), deflate64_(deflate64) {}

  bool finished() const { return finished_; }

  // Распаковывает, пока всего выданных байт не станет until или пока
  // поток не кончится. UINT64_MAX означает «до конца потока».
  Status Run(uint64_t until) {
    while (!finished_ && window_->total() < until) {
      switch (phase_) {
        case Phase::kHeader:
          ZORCRATE_RETURN_IF_ERROR(ReadHeader());
          break;
        case Phase::kStored:
          ZORCRATE_RETURN_IF_ERROR(RunStored(until));
          break;
        case Phase::kSymbols:
          ZORCRATE_RETURN_IF_ERROR(RunSymbols(until));
          break;
      }
    }
    return Status::Ok();
  }

 private:
  enum class Phase { kHeader, kStored, kSymbols };

  void EndBlock() {
    if (final_block_) {
      finished_ = true;
    } else {
      phase_ = Phase::kHeader;
    }
  }

  Status ReadHeader() {
    Result<unsigned> last = bits_->ReadBit();
    if (!last.ok()) return last.status();
    final_block_ = last.value() != 0;

    Result<uint32_t> type = bits_->ReadBits(2);
    if (!type.ok()) return type.status();

    if (type.value() == 0) {
      // Несжатый блок: длина и её дополнение, выровненные по байту.
      bits_->AlignToByte();
      Result<uint32_t> length = bits_->ReadBits(16);
      if (!length.ok()) return length.status();
      Result<uint32_t> complement = bits_->ReadBits(16);
      if (!complement.ok()) return complement.status();

      if ((length.value() ^ 0xFFFF) != complement.value()) {
        return Fail(Error::kDataError,
                    "длина несжатого блока не совпадает с дополнением");
      }
      stored_left_ = length.value();
      phase_ = Phase::kStored;
      return Status::Ok();
    }

    if (type.value() == 3) {
      return Fail(Error::kDataError, "недопустимый тип блока deflate");
    }

    if (type.value() == 1) {
      ZORCRATE_RETURN_IF_ERROR(BuildFixedTables(&literals_, &distances_));
    } else {
      ZORCRATE_RETURN_IF_ERROR(
          ReadDynamicTables(bits_, deflate64_, &literals_, &distances_));
    }
    phase_ = Phase::kSymbols;
    return Status::Ok();
  }

  // Данные несжатого блока переносятся крупными порциями прямо в окно
  // вывода: такими блоками кодируются уже сжатые файлы, и побайтовое
  // чтение делало бы их распаковку на порядок медленнее.
  Status RunStored(uint64_t until) {
    while (stored_left_ > 0) {
      if (window_->total() >= until) return Status::Ok();

      size_t chunk = std::min<size_t>(stored_left_, kWindowSize);
      // За запрошенную границу не выходим: лишнее пришлось бы держать в
      // промежуточном буфере.
      if (until != UINT64_MAX) {
        const uint64_t room = until - window_->total();
        if (chunk > room) chunk = static_cast<size_t>(room);
      }
      if (chunk > window_->remaining_limit()) {
        return Fail(Error::kLimitExceeded,
                    "распакованных данных больше заявленного размера");
      }
      ZORCRATE_RETURN_IF_ERROR(window_->Reserve(static_cast<unsigned>(chunk)));
      ZORCRATE_RETURN_IF_ERROR(
          bits_->ReadAlignedBytes(window_->WriteSpace(), chunk));
      window_->Commit(chunk);
      stored_left_ -= static_cast<uint32_t>(chunk);
    }
    EndBlock();
    return Status::Ok();
  }

  Status RunSymbols(uint64_t until) {
    // Поля разбираются в локальные ссылки: это самый горячий цикл
    // распаковки, и обращение через this в нём лишнее.
    BitReader* bits = bits_;
    OutputWindow* window = window_;
    const HuffmanTable& literals = literals_;
    const HuffmanTable& distances = distances_;

    // Худший шаг: код литерала или длины до 15 битов, 5 дополнительных
    // битов длины, код дистанции до 15 битов и 13 дополнительных. Набираем
    // их одним вызовом, чтобы внутри шага не проверять поток вовсе.
    constexpr unsigned kBitsPerStep = 48;
    // В Deflate64 шаг в один набор не влезает: дополнительных битов длины
    // там до шестнадцати, всего на шаг нужно до шестидесяти, а накопитель
    // держит 56. Поэтому перед кодом расстояния там делается второй
    // набор — в обычном deflate его нет.
    constexpr unsigned kDistanceBits = 29;
    const unsigned max_match = deflate64_ ? kMaxMatch64 : kMaxMatch;

    for (;;) {
      if (window->total() >= until) return Status::Ok();

      ZORCRATE_RETURN_IF_ERROR(bits->Ensure(kBitsPerStep));
      // Одного запаса хватает и на литерал, и на любое совпадение, поэтому
      // внутри шага место в окне больше не проверяется.
      ZORCRATE_RETURN_IF_ERROR(window->Reserve(max_match));

      const int symbol = literals.Decode(bits);
      if (symbol < 0) {
        return bits->buffered() == 0
                   ? Fail(Error::kUnexpectedEnd,
                          "сжатые данные закончились внутри блока")
                   : Fail(Error::kDataError,
                          "код Хаффмана не распознан: данные повреждены");
      }

      if (symbol < 256) {
        if (!window->PutLiteral(static_cast<uint8_t>(symbol))) {
          return Fail(Error::kLimitExceeded,
                      "распакованных данных больше заявленного размера");
        }
        continue;
      }

      if (symbol == static_cast<int>(kEndOfBlock)) {
        EndBlock();
        return Status::Ok();
      }

      const unsigned length_index = static_cast<unsigned>(symbol) - 257;
      if (length_index >= 29) {
        return Fail(Error::kDataError,
                    "недопустимый код длины совпадения: " +
                        std::to_string(symbol));
      }

      unsigned length = kLengthBase[length_index];
      unsigned length_extra = kLengthExtra[length_index];
      if (deflate64_ && length_index == 28) {
        // Последний код длины в Deflate64 означает не 258 байт, а число,
        // записанное следующими шестнадцатью битами.
        length = 3;
        length_extra = 16;
      }
      if (length_extra != 0) {
        if (bits->buffered() < length_extra) {
          return Fail(Error::kUnexpectedEnd,
                      "данные закончились внутри кода длины");
        }
        length += bits->Peek(length_extra);
        bits->Drop(length_extra);
      }

      if (deflate64_) ZORCRATE_RETURN_IF_ERROR(bits->Ensure(kDistanceBits));

      const int distance_symbol = distances.Decode(bits);
      if (distance_symbol < 0) {
        return bits->buffered() == 0
                   ? Fail(Error::kUnexpectedEnd,
                          "сжатые данные закончились внутри блока")
                   : Fail(Error::kDataError,
                          "код дистанции не распознан: данные повреждены");
      }
      if (distance_symbol >= (deflate64_ ? 32 : 30)) {
        return Fail(Error::kDataError,
                    "недопустимый код дистанции: " +
                        std::to_string(distance_symbol));
      }

      unsigned distance = kDistanceBase[distance_symbol];
      const unsigned distance_extra = kDistanceExtra[distance_symbol];
      if (distance_extra != 0) {
        if (bits->buffered() < distance_extra) {
          return Fail(Error::kUnexpectedEnd,
                      "данные закончились внутри кода дистанции");
        }
        distance += bits->Peek(distance_extra);
        bits->Drop(distance_extra);
      }

      if (distance > window->max_distance()) {
        return Fail(Error::kDataError,
                    "дистанция " + std::to_string(distance) +
                        " превышает размер окна");
      }

      if (!window->MatchIsValid(distance)) {
        return Fail(Error::kDataError,
                    "ссылка на " + std::to_string(distance) +
                        " байт назад выходит за начало данных");
      }
      if (!window->CopyMatch(distance, length)) {
        return Fail(Error::kLimitExceeded,
                    "распакованных данных больше заявленного размера");
      }
    }
  }

  BitReader* bits_;
  OutputWindow* window_;
  Phase phase_ = Phase::kHeader;
  bool final_block_ = false;
  bool finished_ = false;
  bool deflate64_ = false;
  uint32_t stored_left_ = 0;

  // Таблицы живут между блоками не ради скорости, а потому что блок может
  // прерваться посередине: его коды нужны и после возврата.
  HuffmanTable literals_;
  HuffmanTable distances_;
};

// --------------------------------------------------------------------------
// Оболочки
// --------------------------------------------------------------------------

Status ReadZlibHeader(BitReader* bits) {
  // Два байта: метод с размером окна и флаги.
  Result<uint32_t> first = bits->ReadBits(8);
  if (!first.ok()) return first.status();
  Result<uint32_t> second = bits->ReadBits(8);
  if (!second.ok()) return second.status();

  const uint32_t method = first.value() & 0x0F;
  if (method != 8) {
    return Fail(Error::kUnsupportedMethod,
                "в заголовке zlib указан метод " + std::to_string(method) +
                    ", поддерживается только deflate");
  }

  // Контрольная проверка заголовка:два байта как число должны делиться на 31.
  if (((first.value() << 8) | second.value()) % 31 != 0) {
    return Fail(Error::kBadFormat, "заголовок zlib не проходит проверку");
  }

  // Наличие предустановленного словаря означает, что данные без него не
  // распаковать, а в архивах он не встречается.
  if ((second.value() & 0x20) != 0) {
    return Fail(Error::kUnsupported,
                "поток zlib требует предустановленный словарь");
  }
  return Status::Ok();
}

Status ReadGzipHeader(BitReader* bits) {
  uint8_t header[10];
  for (size_t i = 0; i < sizeof(header); ++i) {
    Result<uint32_t> byte = bits->ReadBits(8);
    if (!byte.ok()) return byte.status();
    header[i] = static_cast<uint8_t>(byte.value());
  }

  if (header[0] != 0x1F || header[1] != 0x8B) {
    return Fail(Error::kBadFormat, "это не поток gzip");
  }
  if (header[2] != 8) {
    return Fail(Error::kUnsupportedMethod,
                "в gzip указан метод " + std::to_string(header[2]) +
                    ", поддерживается только deflate");
  }

  const uint8_t flags = header[3];
  constexpr uint8_t kHasExtra = 0x04;
  constexpr uint8_t kHasName = 0x08;
  constexpr uint8_t kHasComment = 0x10;
  constexpr uint8_t kHasHeaderCrc = 0x02;

  if ((flags & kHasExtra) != 0) {
    Result<uint32_t> low = bits->ReadBits(8);
    if (!low.ok()) return low.status();
    Result<uint32_t> high = bits->ReadBits(8);
    if (!high.ok()) return high.status();
    const uint32_t extra_length = low.value() | (high.value() << 8);
    for (uint32_t i = 0; i < extra_length; ++i) {
      Result<uint32_t> skip = bits->ReadBits(8);
      if (!skip.ok()) return skip.status();
    }
  }

  // Имя и комментарий — строки, завершённые нулём.
  for (const uint8_t flag : {kHasName, kHasComment}) {
    if ((flags & flag) == 0) continue;
    for (;;) {
      Result<uint32_t> byte = bits->ReadBits(8);
      if (!byte.ok()) return byte.status();
      if (byte.value() == 0) break;
    }
  }

  if ((flags & kHasHeaderCrc) != 0) {
    for (int i = 0; i < 2; ++i) {
      Result<uint32_t> skip = bits->ReadBits(8);
      if (!skip.ok()) return skip.status();
    }
  }
  return Status::Ok();
}

}  // namespace

Result<InflateStats> Inflate(Reader* input, Writer* output,
                             const InflateOptions& options) {
  if (input == nullptr || output == nullptr) {
    return Fail(Error::kInvalidArgument, "поток не задан");
  }

  BitReader bits(input);

  switch (options.wrapper) {
    case DeflateWrapper::kRaw:
      break;
    case DeflateWrapper::kZlib:
      ZORCRATE_RETURN_IF_ERROR(ReadZlibHeader(&bits));
      break;
    case DeflateWrapper::kGzip:
      ZORCRATE_RETURN_IF_ERROR(ReadGzipHeader(&bits));
      break;
  }

  OutputWindow window(output, options.output_limit,
                      options.deflate64 ? kWindowSize64 : kWindowSize,
                      options.deflate64 ? kMaxMatch64 : kMaxMatch);
  if (options.dictionary != nullptr && options.dictionary_size > 0) {
    window.Preset(options.dictionary, options.dictionary_size);
  }
  window.EnableChecksums(options.wrapper == DeflateWrapper::kGzip,
                         options.wrapper == DeflateWrapper::kZlib);

  BlockDecoder decoder(&bits, &window, options.deflate64);
  ZORCRATE_RETURN_IF_ERROR(decoder.Run(UINT64_MAX));
  ZORCRATE_RETURN_IF_ERROR(window.Finish());

  // Проверка контрольной суммы оболочки.
  if (options.verify_checksum && options.wrapper != DeflateWrapper::kRaw) {
    bits.AlignToByte();

    if (options.wrapper == DeflateWrapper::kZlib) {
      // Adler-32 записан старшим байтом вперёд.
      uint32_t stored = 0;
      for (int i = 0; i < 4; ++i) {
        Result<uint32_t> byte = bits.ReadBits(8);
        if (!byte.ok()) return byte.status();
        stored = (stored << 8) | byte.value();
      }
      if (stored != window.adler32()) {
        return Fail(Error::kCrcMismatch,
                    "контрольная сумма Adler-32 не совпадает");
      }
    } else {
      // В gzip сначала CRC-32, затем размер — младшим байтом вперёд.
      uint32_t stored_crc = 0;
      for (int i = 0; i < 4; ++i) {
        Result<uint32_t> byte = bits.ReadBits(8);
        if (!byte.ok()) return byte.status();
        stored_crc |= byte.value() << (8 * i);
      }
      uint32_t stored_size = 0;
      for (int i = 0; i < 4; ++i) {
        Result<uint32_t> byte = bits.ReadBits(8);
        if (!byte.ok()) return byte.status();
        stored_size |= byte.value() << (8 * i);
      }

      if (stored_crc != window.crc32()) {
        return Fail(Error::kCrcMismatch,
                    "контрольная сумма gzip не совпадает");
      }
      // Размер записан по модулю 2^32.
      if (stored_size != static_cast<uint32_t>(window.total())) {
        return Fail(Error::kDataError,
                    "размер в конце gzip не совпадает с распакованным");
      }
    }
  }

  InflateStats stats;
  // Биты набираются с опережением на целый шаг, поэтому прочитанных байт
  // больше, чем занимает поток. Непотреблённое вычитаем, иначе вызывающий
  // код в zip искал бы следующую структуру архива не там.
  const uint64_t unused_bytes = bits.bits_buffered() / 8;
  stats.bytes_in = bits.bytes_consumed() - unused_bytes;
  stats.bytes_out = window.total();
  stats.trailing_bits = bits.bits_buffered() % 8;
  return stats;
}

// --------------------------------------------------------------------------
// Вытягивающее чтение
// --------------------------------------------------------------------------

namespace {

// Приёмник, который пишет прямо в буфер запрашивающего, а то, что не
// поместилось, откладывает до следующего обращения.
//
// Излишек неизбежен: окно отдаёт данные порциями, кратными своему
// внутреннему устройству, и остановиться ровно на запрошенном байте оно не
// может. Излишек невелик — не больше одного совпадения или одной порции
// несжатого блока.
class ChunkSink : public Writer {
 public:
  void Target(uint8_t* out, size_t size) {
    out_ = out;
    size_ = size;
    written_ = 0;
  }

  size_t written() const { return written_; }

  size_t TakeSpare(uint8_t* out, size_t size) {
    const size_t take = std::min(size, spare_.size() - taken_);
    std::memcpy(out, spare_.data() + taken_, take);
    taken_ += take;
    if (taken_ == spare_.size()) {
      spare_.clear();
      taken_ = 0;
    }
    return take;
  }

  Status Write(const void* data, size_t size) override {
    const auto* bytes = static_cast<const uint8_t*>(data);
    const size_t direct = std::min(size, size_ - written_);
    if (direct > 0) {
      std::memcpy(out_ + written_, bytes, direct);
      written_ += direct;
    }
    if (direct < size) {
      spare_.insert(spare_.end(), bytes + direct, bytes + size);
    }
    return Status::Ok();
  }

 private:
  uint8_t* out_ = nullptr;
  size_t size_ = 0;
  size_t written_ = 0;
  std::vector<uint8_t> spare_;
  size_t taken_ = 0;
};

}  // namespace

struct InflateReader::State {
  State(Reader* source, const InflateOptions& options)
      : bits(source),
        window(&sink, options.output_limit,
               options.deflate64 ? kWindowSize64 : kWindowSize,
               options.deflate64 ? kMaxMatch64 : kMaxMatch),
        decoder(&bits, &window, options.deflate64) {}

  ChunkSink sink;
  BitReader bits;
  OutputWindow window;
  BlockDecoder decoder;
};

InflateReader::InflateReader(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

InflateReader::~InflateReader() = default;

Result<std::unique_ptr<InflateReader>> InflateReader::Create(
    Reader* source, const InflateOptions& options) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "нет источника данных");
  }
  if (options.wrapper != DeflateWrapper::kRaw) {
    return Fail(Error::kUnsupported,
                "вытягивающее чтение deflate работает только без оболочки");
  }

  auto state = std::make_unique<State>(source, options);
  if (options.dictionary != nullptr && options.dictionary_size > 0) {
    state->window.Preset(options.dictionary, options.dictionary_size);
  }
  return std::unique_ptr<InflateReader>(new InflateReader(std::move(state)));
}

Result<size_t> InflateReader::Read(void* buffer, size_t size) {
  State* state = state_.get();
  auto* out = static_cast<uint8_t*>(buffer);
  size_t produced = 0;

  while (produced < size) {
    // Сначала — отложенное с прошлого раза.
    produced += state->sink.TakeSpare(out + produced, size - produced);
    if (produced == size || state->decoder.finished()) break;

    state->sink.Target(out + produced, size - produced);
    const uint64_t before = state->window.total();
    Status step = state->decoder.Run(before + (size - produced));
    if (step.ok()) step = state->window.Flush();
    produced += state->sink.written();
    state->sink.Target(nullptr, 0);
    ZORCRATE_RETURN_IF_ERROR(step);

    if (state->window.total() == before && !state->decoder.finished()) {
      // Шаг без выдачи и без конца потока означает, что распаковка стоит
      // на месте: продолжать — значит зациклиться.
      return Fail(Error::kDataError, "распаковка deflate не продвигается");
    }
  }

  return produced;
}

}  // namespace zorcrate
