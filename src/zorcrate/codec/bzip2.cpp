#include "bzip2.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace zorcrate {
namespace {

// Признаки начала блока и конца потока — по 48 бит каждый. Числа взяты из
// десятичных записей π и sqrt(π): так у автора формата.
constexpr uint64_t kBlockMagic = 0x314159265359ull;
constexpr uint64_t kStreamEndMagic = 0x177245385090ull;

constexpr unsigned kMaxGroups = 6;      // деревьев на блок
constexpr unsigned kGroupSize = 50;     // символов между переключениями
constexpr unsigned kMaxAlphabet = 258;  // 256 байт + две серии + конец блока
constexpr unsigned kMaxCodeLength = 20;

// Больше селекторов, чем символов в самом большом блоке, не бывает.
constexpr unsigned kMaxSelectors = 2 + 900000 / kGroupSize;

constexpr uint32_t kRunA = 0;
constexpr uint32_t kRunB = 1;

// --------------------------------------------------------------------------
// Контрольная сумма
// --------------------------------------------------------------------------

// Тот же полином, что в zip, но без отражения: биты идут от старшего к
// младшему. Значение получается другим, поэтому общий Crc32 здесь не
// годится.
using CrcTable = std::array<uint32_t, 256>;

CrcTable BuildCrcTable() {
  constexpr uint32_t kPolynomial = 0x04C11DB7u;
  CrcTable table{};
  for (uint32_t i = 0; i < 256; ++i) {
    uint32_t value = i << 24;
    for (int bit = 0; bit < 8; ++bit) {
      value = (value & 0x80000000u) ? ((value << 1) ^ kPolynomial)
                                    : (value << 1);
    }
    table[i] = value;
  }
  return table;
}

const CrcTable& Crc() {
  static const CrcTable table = BuildCrcTable();
  return table;
}

inline uint32_t CrcUpdate(uint32_t crc, uint8_t byte) {
  return (crc << 8) ^ Crc()[(crc >> 24) ^ byte];
}

// --------------------------------------------------------------------------
// Чтение битов
// --------------------------------------------------------------------------

// bzip2 читает биты от старшего к младшему в пределах байта — в отличие от
// deflate, где порядок обратный.
class BitReader {
 public:
  explicit BitReader(Reader* source) : source_(source) {}

  // Пробует набрать count битов (не больше 32). false означает, что данные
  // кончились: для bzip2 это конец последнего потока, а не ошибка.
  Result<bool> TryEnsure(unsigned count) {
    while (bits_ < count) {
      if (index_ >= size_) {
        auto got = source_->Read(chunk_, sizeof(chunk_));
        ZORCRATE_RETURN_IF_ERROR(got.status());
        size_ = got.value();
        index_ = 0;
        if (size_ == 0) return false;
      }
      buffer_ = (buffer_ << 8) | chunk_[index_++];
      bits_ += 8;
    }
    return true;
  }

  Status Ensure(unsigned count) {
    auto got = TryEnsure(count);
    ZORCRATE_RETURN_IF_ERROR(got.status());
    if (!got.value()) {
      return Fail(Error::kUnexpectedEnd, "данные bzip2 оборвались");
    }
    return Status::Ok();
  }

  uint32_t Peek(unsigned count) const {
    return static_cast<uint32_t>((buffer_ >> (bits_ - count)) &
                                 ((uint64_t{1} << count) - 1));
  }

  void Remove(unsigned count) { bits_ -= count; }

  Result<uint32_t> Read(unsigned count) {
    ZORCRATE_RETURN_IF_ERROR(Ensure(count));
    const uint32_t value = Peek(count);
    Remove(count);
    return value;
  }

  // Признаки блока и конца потока длиной 48 бит: в накопитель они целиком
  // не влезают, поэтому читаются половинами.
  Result<uint64_t> Read48() {
    auto high = Read(24);
    ZORCRATE_RETURN_IF_ERROR(high.status());
    auto low = Read(24);
    ZORCRATE_RETURN_IF_ERROR(low.status());
    return (static_cast<uint64_t>(high.value()) << 24) | low.value();
  }

  // Отбрасывает остаток текущего байта. Поток bzip2 дополняется до целого
  // числа байт, и следующий склеенный поток начинается с границы байта.
  void AlignToByte() { bits_ -= bits_ % 8; }

 private:
  Reader* source_;
  uint8_t chunk_[64 * 1024] = {};
  size_t size_ = 0;
  size_t index_ = 0;

  // Непрочитанные биты — младшие bits_ разрядов накопителя.
  uint64_t buffer_ = 0;
  unsigned bits_ = 0;
};

// --------------------------------------------------------------------------
// Деревья Хаффмана
// --------------------------------------------------------------------------

// Канонический код: символы одной длины идут подряд по возрастанию номера.
// Декодирование побитовое, как в самом bzip2.
class HuffmanTable {
 public:
  Status Build(const uint8_t* lengths, unsigned count) {
    counts_.fill(0);
    for (unsigned i = 0; i < count; ++i) ++counts_[lengths[i]];
    counts_[0] = 0;

    // Кодов больше, чем вмещает длина, — повреждение. Недобор не проверяем:
    // формат его не запрещает, а лишний код отсечётся при декодировании.
    int left = 1;
    for (unsigned length = 1; length <= kMaxCodeLength; ++length) {
      left <<= 1;
      left -= static_cast<int>(counts_[length]);
      if (left < 0) {
        return Fail(Error::kDataError, "переполненный набор кодов bzip2");
      }
    }

    unsigned offset = 0;
    symbols_.resize(count);
    std::array<unsigned, kMaxCodeLength + 2> next{};
    for (unsigned length = 1; length <= kMaxCodeLength; ++length) {
      next[length] = offset;
      offset += counts_[length];
    }
    for (unsigned i = 0; i < count; ++i) {
      if (lengths[i] != 0) symbols_[next[lengths[i]]++] = static_cast<uint16_t>(i);
    }
    return Status::Ok();
  }

  Result<uint32_t> Decode(BitReader* bits) const {
    ZORCRATE_RETURN_IF_ERROR(bits->Ensure(kMaxCodeLength));

    uint32_t code = 0;
    uint32_t first = 0;
    uint32_t index = 0;
    for (unsigned length = 1; length <= kMaxCodeLength; ++length) {
      code |= bits->Peek(1);
      bits->Remove(1);

      const unsigned count = counts_[length];
      if (code - first < count) {
        return static_cast<uint32_t>(symbols_[index + (code - first)]);
      }
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    return Fail(Error::kDataError, "недопустимый код Хаффмана в bzip2");
  }

 private:
  std::array<unsigned, kMaxCodeLength + 1> counts_{};
  std::vector<uint16_t> symbols_;
};

}  // namespace

// --------------------------------------------------------------------------
// Состояние распаковщика
// --------------------------------------------------------------------------

struct Bzip2Decoder::State {
  explicit State(Reader* source) : bits(source) {}

  BitReader bits;

  bool finished = false;
  bool stream_open = false;   // заголовок потока прочитан, идут блоки
  uint32_t streams_done = 0;  // сколько потоков дочитано до конца
  uint32_t block_limit = 0;   // наибольший размер блока этого потока
  uint32_t stream_crc = 0;    // сумма сумм блоков

  // Рабочие таблицы блока. Живут между блоками, чтобы не выделять память
  // заново: в потоке их могут быть тысячи.
  HuffmanTable tables[kMaxGroups];
  std::vector<uint8_t> selectors;

  // Последний столбец преобразования и обратная перестановка к нему.
  std::vector<uint8_t> bwt;
  std::vector<uint32_t> next;

  bool block_ready = false;
  uint32_t nblock = 0;
  uint32_t position = 0;  // куда смотрит обход обратной перестановки
  uint32_t taken = 0;     // сколько байт блока уже прошло через обход
  uint32_t stored_crc = 0;
  uint32_t crc = 0;

  // Распаковка серий: четыре одинаковых байта и счётчик остальных.
  int last_byte = -1;
  uint32_t run_length = 0;
  uint32_t pending = 0;

  Status NextBlock();
  Status ReadBlock();
  Status FinishBlock();
  size_t Emit(uint8_t* out, size_t size);

  bool NextBwtByte(uint8_t* out) {
    if (taken >= nblock) return false;
    *out = bwt[position];
    position = next[position];
    ++taken;
    return true;
  }
};

// Доходит до начала очередного блока, попутно разбирая заголовки потоков.
Status Bzip2Decoder::State::NextBlock() {
  while (true) {
    if (!stream_open) {
      // Заголовок потока — четыре байта: 'B', 'Z', 'h' и цифра размера
      // блока. Смотрим их, не потребляя: за последним потоком может не
      // оказаться ничего или оказаться не заголовок.
      auto present = bits.TryEnsure(32);
      ZORCRATE_RETURN_IF_ERROR(present.status());

      uint32_t header = 0;
      bool is_header = false;
      if (present.value()) {
        header = bits.Peek(32);
        const uint32_t level = header & 0xFF;
        is_header = (header >> 8) == 0x425A68 && level >= '1' && level <= '9';
      }

      if (!is_header) {
        if (streams_done == 0) {
          return Fail(Error::kDataError, "нет признака потока bzip2");
        }
        // Посторонние байты за последним потоком пропускаем: ими
        // дополняют данные до своей границы шифрование и контейнеры
        // вроде 7z, а эталонный bzip2 их тоже не считает ошибкой.
        // Повреждение следующего потока это не скрывает: заголовок на
        // месте — значит поток есть, и он будет разобран полностью.
        finished = true;
        return Status::Ok();
      }
      bits.Remove(32);

      block_limit = ((header & 0xFF) - '0') * 100000u;
      bwt.resize(block_limit);
      next.resize(block_limit);
      stream_crc = 0;
      stream_open = true;
      continue;
    }

    auto magic = bits.Read48();
    ZORCRATE_RETURN_IF_ERROR(magic.status());

    if (magic.value() == kBlockMagic) return ReadBlock();

    if (magic.value() == kStreamEndMagic) {
      auto combined = bits.Read(32);
      ZORCRATE_RETURN_IF_ERROR(combined.status());
      if (combined.value() != stream_crc) {
        return Fail(Error::kCrcMismatch,
                    "не совпала общая контрольная сумма потока bzip2");
      }
      // Следующий склеенный поток начинается с целого байта.
      bits.AlignToByte();
      stream_open = false;
      ++streams_done;
      continue;
    }

    return Fail(Error::kDataError, "неизвестный признак блока bzip2");
  }
}

Status Bzip2Decoder::State::ReadBlock() {
  auto stored = bits.Read(32);
  ZORCRATE_RETURN_IF_ERROR(stored.status());
  stored_crc = stored.value();

  auto randomized = bits.Read(1);
  ZORCRATE_RETURN_IF_ERROR(randomized.status());
  if (randomized.value() != 0) {
    // Перемешивание убрали из формата в 1998 году, и ни один сжиматель с
    // тех пор его не ставит. Проверить такую ветку нечем, а непроверенный
    // код хуже отсутствующего.
    return Fail(Error::kUnsupported,
                "блок bzip2 со случайным перемешиванием (версия 0.9.0) "
                "не поддержан");
  }

  auto origin = bits.Read(24);
  ZORCRATE_RETURN_IF_ERROR(origin.status());

  // --- Набор встречающихся байт ---
  //
  // Передаётся двумя уровнями: сначала какие из шестнадцати групп по
  // шестнадцать байт вообще используются, потом содержимое каждой группы.
  auto groups_used = bits.Read(16);
  ZORCRATE_RETURN_IF_ERROR(groups_used.status());

  uint8_t alphabet[256];
  unsigned alphabet_size = 0;
  for (unsigned group = 0; group < 16; ++group) {
    if ((groups_used.value() & (0x8000u >> group)) == 0) continue;
    auto members = bits.Read(16);
    ZORCRATE_RETURN_IF_ERROR(members.status());
    for (unsigned i = 0; i < 16; ++i) {
      if (members.value() & (0x8000u >> i)) {
        alphabet[alphabet_size++] = static_cast<uint8_t>(group * 16 + i);
      }
    }
  }
  if (alphabet_size == 0) {
    return Fail(Error::kDataError, "пустой набор байт в блоке bzip2");
  }
  const unsigned symbol_count = alphabet_size + 2;
  const uint32_t end_symbol = symbol_count - 1;

  // --- Деревья и порядок их применения ---
  auto group_count = bits.Read(3);
  ZORCRATE_RETURN_IF_ERROR(group_count.status());
  if (group_count.value() < 2 || group_count.value() > kMaxGroups) {
    return Fail(Error::kDataError, "недопустимое число деревьев bzip2");
  }
  auto selector_count = bits.Read(15);
  ZORCRATE_RETURN_IF_ERROR(selector_count.status());
  if (selector_count.value() < 1) {
    return Fail(Error::kDataError, "в блоке bzip2 нет селекторов");
  }

  uint8_t order[kMaxGroups];
  for (unsigned i = 0; i < group_count.value(); ++i) {
    order[i] = static_cast<uint8_t>(i);
  }

  // Селекторы тоже закодированы перемещением к началу, а сами значения —
  // числом единиц перед нулём.
  selectors.clear();
  for (uint32_t i = 0; i < selector_count.value(); ++i) {
    uint32_t index = 0;
    while (true) {
      auto bit = bits.Read(1);
      ZORCRATE_RETURN_IF_ERROR(bit.status());
      if (bit.value() == 0) break;
      if (++index >= group_count.value()) {
        return Fail(Error::kDataError, "недопустимый селектор bzip2");
      }
    }
    const uint8_t chosen = order[index];
    std::memmove(order + 1, order, index);
    order[0] = chosen;

    // Селекторы сверх возможного числа групп символов ни на что не влияют.
    // Некоторые сжиматели округляют их число вверх, и отвергать такие
    // архивы не за что.
    if (selectors.size() < kMaxSelectors) selectors.push_back(chosen);
  }

  // --- Длины кодов: разностями от предыдущей ---
  for (unsigned group = 0; group < group_count.value(); ++group) {
    auto current = bits.Read(5);
    ZORCRATE_RETURN_IF_ERROR(current.status());
    int length = static_cast<int>(current.value());

    uint8_t lengths[kMaxAlphabet];
    for (unsigned symbol = 0; symbol < symbol_count; ++symbol) {
      while (true) {
        if (length < 1 || length > static_cast<int>(kMaxCodeLength)) {
          return Fail(Error::kDataError, "недопустимая длина кода bzip2");
        }
        auto more = bits.Read(1);
        ZORCRATE_RETURN_IF_ERROR(more.status());
        if (more.value() == 0) break;
        auto down = bits.Read(1);
        ZORCRATE_RETURN_IF_ERROR(down.status());
        length += down.value() ? -1 : 1;
      }
      lengths[symbol] = static_cast<uint8_t>(length);
    }
    ZORCRATE_RETURN_IF_ERROR(tables[group].Build(lengths, symbol_count));
  }

  // --- Символы блока: перемещение к началу и серии нулей ---
  uint8_t mtf[256];
  for (unsigned i = 0; i < alphabet_size; ++i) mtf[i] = static_cast<uint8_t>(i);

  nblock = 0;
  size_t selector = 0;
  unsigned left_in_group = 0;
  const HuffmanTable* table = nullptr;

  // Символ берётся из дерева, назначенного текущей группе из 50 символов.
  auto next_symbol = [&]() -> Result<uint32_t> {
    if (left_in_group == 0) {
      if (selector >= selectors.size()) {
        return Fail(Error::kDataError, "в блоке bzip2 кончились селекторы");
      }
      table = &tables[selectors[selector++]];
      left_in_group = kGroupSize;
    }
    --left_in_group;
    return table->Decode(&bits);
  };

  auto symbol = next_symbol();
  ZORCRATE_RETURN_IF_ERROR(symbol.status());

  while (symbol.value() != end_symbol) {
    if (symbol.value() <= kRunB) {
      // Длина серии записана двумя символами как число в особой системе,
      // где у каждого разряда вес 2^i, а цифры — 1 и 2.
      uint64_t run = 0;
      uint64_t weight = 1;
      do {
        run += (symbol.value() == kRunA ? 1 : 2) * weight;
        weight <<= 1;
        if (run > block_limit) {
          return Fail(Error::kDataError, "серия bzip2 длиннее блока");
        }
        symbol = next_symbol();
        ZORCRATE_RETURN_IF_ERROR(symbol.status());
      } while (symbol.value() <= kRunB);

      if (nblock + run > block_limit) {
        return Fail(Error::kDataError, "блок bzip2 больше заявленного");
      }
      std::memset(bwt.data() + nblock, alphabet[mtf[0]],
                  static_cast<size_t>(run));
      nblock += static_cast<uint32_t>(run);
      continue;
    }

    // Обычный символ: его номер — позиция байта в списке перемещения.
    const uint32_t index = symbol.value() - 1;
    if (index >= alphabet_size) {
      return Fail(Error::kDataError, "символ bzip2 вне набора байт");
    }
    const uint8_t value = mtf[index];
    std::memmove(mtf + 1, mtf, index);
    mtf[0] = value;

    if (nblock >= block_limit) {
      return Fail(Error::kDataError, "блок bzip2 больше заявленного");
    }
    bwt[nblock++] = alphabet[value];

    symbol = next_symbol();
    ZORCRATE_RETURN_IF_ERROR(symbol.status());
  }

  if (nblock == 0) {
    return Fail(Error::kDataError, "пустой блок bzip2");
  }
  if (origin.value() >= nblock) {
    return Fail(Error::kDataError, "недопустимая точка отсчёта в блоке bzip2");
  }

  // --- Обратное преобразование Бэрроуза — Уилера ---
  //
  // Первый столбец отсортированной таблицы — это тот же блок, выстроенный
  // по возрастанию, то есть он задаётся счётчиками байт. Сопоставление
  // одинаковых байт по порядку их появления и даёт обратную перестановку.
  uint32_t counts[256] = {};
  for (uint32_t i = 0; i < nblock; ++i) ++counts[bwt[i]];
  uint32_t start[256];
  uint32_t total = 0;
  for (unsigned byte = 0; byte < 256; ++byte) {
    start[byte] = total;
    total += counts[byte];
  }
  for (uint32_t i = 0; i < nblock; ++i) next[start[bwt[i]]++] = i;

  position = next[origin.value()];
  taken = 0;
  crc = 0xFFFFFFFFu;
  last_byte = -1;
  run_length = 0;
  pending = 0;
  block_ready = true;
  return Status::Ok();
}

Status Bzip2Decoder::State::FinishBlock() {
  block_ready = false;
  const uint32_t computed = ~crc;
  if (computed != stored_crc) {
    return Fail(Error::kCrcMismatch,
                "не совпала контрольная сумма блока bzip2");
  }
  // Суммы блоков складываются с поворотом: так устроена общая сумма потока.
  stream_crc = (stream_crc << 1) | (stream_crc >> 31);
  stream_crc ^= computed;
  return Status::Ok();
}

// Распаковка серий: четыре одинаковых байта подряд означают, что следующий
// байт — число дополнительных повторов.
size_t Bzip2Decoder::State::Emit(uint8_t* out, size_t size) {
  size_t produced = 0;
  while (produced < size) {
    if (pending > 0) {
      out[produced++] = static_cast<uint8_t>(last_byte);
      crc = CrcUpdate(crc, static_cast<uint8_t>(last_byte));
      --pending;
      continue;
    }

    uint8_t byte = 0;
    if (!NextBwtByte(&byte)) break;

    if (run_length == 4) {
      pending = byte;
      run_length = 0;
      continue;
    }

    if (static_cast<int>(byte) == last_byte) {
      ++run_length;
    } else {
      last_byte = byte;
      run_length = 1;
    }
    out[produced++] = byte;
    crc = CrcUpdate(crc, byte);
  }
  return produced;
}

// --------------------------------------------------------------------------

Bzip2Decoder::Bzip2Decoder(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

Bzip2Decoder::~Bzip2Decoder() = default;

Result<std::unique_ptr<Bzip2Decoder>> Bzip2Decoder::Create(Reader* source) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "нет источника данных");
  }
  return std::unique_ptr<Bzip2Decoder>(
      new Bzip2Decoder(std::make_unique<State>(source)));
}

Result<size_t> Bzip2Decoder::Read(void* buffer, size_t size) {
  auto* out = static_cast<uint8_t*>(buffer);
  size_t produced = 0;

  while (produced < size && !state_->finished) {
    if (!state_->block_ready) {
      ZORCRATE_RETURN_IF_ERROR(state_->NextBlock());
      if (state_->finished) break;
    }

    produced += state_->Emit(out + produced, size - produced);

    if (state_->taken >= state_->nblock && state_->pending == 0) {
      ZORCRATE_RETURN_IF_ERROR(state_->FinishBlock());
    }
  }

  return produced;
}

}  // namespace zorcrate
