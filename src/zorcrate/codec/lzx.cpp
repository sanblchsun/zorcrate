#include "lzx.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace zorcrate {
namespace {

constexpr uint32_t kMinMatch = 2;
constexpr uint32_t kNumChars = 256;
constexpr uint32_t kPreTreeSize = 20;
constexpr uint32_t kLengthTreeSize = 249;
constexpr uint32_t kAlignedTreeSize = 8;
constexpr uint32_t kMaxCodeLength = 16;

constexpr int kBlockVerbatim = 1;
constexpr int kBlockAligned = 2;
constexpr int kBlockUncompressed = 3;

// Число позиционных ячеек зависит от размера окна: чем больше окно, тем
// дальше достают ссылки и тем больше нужно разрядов на расстояние.
uint32_t PositionSlots(uint32_t window_bits) {
  static const uint32_t kSlots[] = {30, 32, 34, 36, 38, 42, 50};
  if (window_bits < 15 || window_bits > 21) return 0;
  return kSlots[window_bits - 15];
}

// --------------------------------------------------------------------------
// Чтение битов
// --------------------------------------------------------------------------

// LZX читает поток как последовательность двухбайтовых слов, младшим
// байтом вперёд, а биты внутри слова — старшим вперёд. Такое сочетание
// больше нигде не встречается, и путаница в нём даёт мусор, похожий на
// правильные данные.
class BitReader {
 public:
  explicit BitReader(Reader* source) : source_(source) {}

  void Attach(Reader* source) { source_ = source; }

  Status Ensure(int count) {
    while (bits_ < count) {
      uint8_t pair[2] = {0, 0};
      ZORCRATE_RETURN_IF_ERROR(TakeBytes(pair, 2, true));
      const uint32_t word =
          static_cast<uint32_t>(pair[0]) | (static_cast<uint32_t>(pair[1]) << 8);
      buffer_ |= word << (16 - bits_);
      bits_ += 16;
    }
    return Status::Ok();
  }

  uint32_t Peek(int count) const {
    if (count == 0) return 0;
    return buffer_ >> (32 - count);
  }

  void Remove(int count) {
    buffer_ <<= count;
    bits_ -= count;
  }

  Result<uint32_t> Read(int count) {
    if (count == 0) return uint32_t{0};
    ZORCRATE_RETURN_IF_ERROR(Ensure(count));
    const uint32_t value = Peek(count);
    Remove(count);
    return value;
  }

  // Возвращает поток на границу слова.
  //
  // Прочитанные вперёд целые слова отдаются обратно: в несжатом блоке и на
  // стыке кадров дальше читают байтами, и потерять эти слова нельзя. А вот
  // неполное слово отбрасывается — это дополнение, которое поставил
  // сжиматель.
  void AlignToWord() {
    // Возврат не может уйти за начало буфера: столько байт там всегда
    // сохраняется при подкачке. Ограничение стоит на случай повреждённых
    // данных, где поток обрывается в неожиданном месте.
    const size_t whole_words = static_cast<size_t>(bits_ / 16) * 2;
    index_ -= std::min(index_, whole_words);
    buffer_ = 0;
    bits_ = 0;
  }

  // Чтение байтами, минуя битовый поток. Требует предварительного
  // выравнивания.
  Status ReadBytes(uint8_t* out, size_t size) {
    return TakeBytes(out, size, false);
  }

 private:
  // Размер подкачки. Побольше, чтобы чтение шло крупными кусками, но с
  // запасом в начале: выравнивание возвращает до четырёх байт назад.
  static constexpr size_t kChunk = 64 * 1024;
  static constexpr size_t kRewind = 4;

  Status TakeBytes(uint8_t* out, size_t size, bool pad_with_zeros) {
    while (size > 0) {
      if (index_ >= bytes_.size()) {
        ZORCRATE_RETURN_IF_ERROR(Refill());
        if (index_ >= bytes_.size()) {
          if (!pad_with_zeros) {
            return Fail(Error::kUnexpectedEnd, "данные LZX оборвались");
          }
          // Поток мог закончиться ровно на границе: дополняем нулями.
          std::memset(out, 0, size);
          return Status::Ok();
        }
      }
      size_t take = bytes_.size() - index_;
      if (take > size) take = size;
      std::memcpy(out, bytes_.data() + index_, take);
      index_ += take;
      out += take;
      size -= take;
    }
    return Status::Ok();
  }

  Status Refill() {
    // Хвост сохраняем в начале: на него может понадобиться вернуться.
    const size_t keep = std::min(index_, kRewind);
    if (bytes_.size() < kChunk + kRewind) bytes_.resize(kChunk + kRewind);
    std::memmove(bytes_.data(), bytes_.data() + index_ - keep, keep);

    size_t got = 0;
    while (got < kChunk) {
      auto read = source_->Read(bytes_.data() + keep + got, kChunk - got);
      ZORCRATE_RETURN_IF_ERROR(read.status());
      if (read.value() == 0) break;
      got += read.value();
    }
    bytes_.resize(keep + got);
    index_ = keep;
    return Status::Ok();
  }

  Reader* source_;
  std::vector<uint8_t> bytes_;
  size_t index_ = 0;
  uint32_t buffer_ = 0;
  int bits_ = 0;
};

// --------------------------------------------------------------------------
// Деревья Хаффмана
// --------------------------------------------------------------------------

// Канонический код: символы с одинаковой длиной идут подряд в порядке
// возрастания номера. Декодирование побитовое — для кодека, которым
// распаковывают обновления системы, скорость здесь не узкое место, а
// понятность кода важнее.
class HuffmanTable {
 public:
  Status Build(const uint8_t* lengths, uint32_t count) {
    counts_.assign(kMaxCodeLength + 1, 0);
    for (uint32_t i = 0; i < count; ++i) {
      if (lengths[i] > kMaxCodeLength) {
        return Fail(Error::kDataError, "слишком длинный код Хаффмана в LZX");
      }
      ++counts_[lengths[i]];
    }
    counts_[0] = 0;

    // Проверка полноты набора: неполный означает повреждённые данные.
    int left = 1;
    for (uint32_t length = 1; length <= kMaxCodeLength; ++length) {
      left <<= 1;
      left -= static_cast<int>(counts_[length]);
      if (left < 0) {
        return Fail(Error::kDataError, "переполненный набор кодов в LZX");
      }
    }

    offsets_.assign(kMaxCodeLength + 2, 0);
    for (uint32_t length = 1; length <= kMaxCodeLength; ++length) {
      offsets_[length + 1] = offsets_[length] + counts_[length];
    }

    symbols_.assign(count, 0);
    std::vector<uint32_t> next = offsets_;
    for (uint32_t i = 0; i < count; ++i) {
      if (lengths[i] != 0) symbols_[next[lengths[i]]++] = static_cast<uint16_t>(i);
    }
    ready_ = true;
    return Status::Ok();
  }

  // Код набирается по биту: на каждой длине проверяется, попал ли он в
  // отрезок кодов этой длины. Так устроен канонический код, и обход в
  // точности повторяет его построение.
  Result<uint32_t> Decode(BitReader* bits) const {
    if (!ready_) return Fail(Error::kDataError, "дерево LZX не построено");
    ZORCRATE_RETURN_IF_ERROR(bits->Ensure(kMaxCodeLength));

    uint32_t code = 0;
    uint32_t first = 0;
    uint32_t index = 0;

    for (uint32_t length = 1; length <= kMaxCodeLength; ++length) {
      code |= bits->Peek(1);
      bits->Remove(1);

      const uint32_t count = counts_[length];
      if (code - first < count) {
        return static_cast<uint32_t>(symbols_[index + (code - first)]);
      }
      index += count;
      first = (first + count) << 1;
      code <<= 1;
    }
    return Fail(Error::kDataError, "недопустимый код Хаффмана в LZX");
  }

 private:
  std::vector<uint32_t> counts_;
  std::vector<uint32_t> offsets_;
  std::vector<uint16_t> symbols_;
  bool ready_ = false;
};

// --------------------------------------------------------------------------
// Таблицы расстояний
// --------------------------------------------------------------------------

struct PositionTables {
  uint8_t extra_bits[51] = {};
  uint32_t base[51] = {};

  PositionTables() {
    // Разрядность растёт на единицу через каждые две ячейки и упирается в
    // семнадцать: дальше расстояние уже покрывает всё окно.
    uint32_t bits = 0;
    for (uint32_t i = 0; i < 51; i += 2) {
      extra_bits[i] = static_cast<uint8_t>(bits);
      // Ячейки назначаются парами, но последняя пара неполная: ячеек 51,
      // и запись в 52-ю была бы выходом за массив.
      if (i + 1 < 51) extra_bits[i + 1] = static_cast<uint8_t>(bits);
      if (i != 0 && bits < 17) ++bits;
    }
    uint32_t position = 0;
    for (uint32_t i = 0; i < 51; ++i) {
      base[i] = position;
      position += 1u << extra_bits[i];
    }
  }
};

const PositionTables& Tables() {
  static const PositionTables tables;
  return tables;
}

}  // namespace

// --------------------------------------------------------------------------
// Состояние распаковщика
// --------------------------------------------------------------------------

struct LzxDecoder::State {
  uint32_t window_bits = 0;
  uint32_t window_size = 0;
  uint32_t position_slots = 0;
  uint32_t main_symbols = 0;

  std::vector<uint8_t> window;
  uint32_t window_position = 0;

  // Три последних расстояния: повторная ссылка на то же место кодируется
  // одним символом вместо полного расстояния.
  uint32_t r0 = 1, r1 = 1, r2 = 1;

  int block_type = 0;
  uint32_t block_length = 0;      // объявленная длина блока целиком
  uint32_t block_remaining = 0;   // сколько из неё ещё не выдано
  bool header_read = false;

  // Преобразование вызовов x86 включается заголовком потока и действует
  // только на первые столько байт.
  uint32_t intel_filesize = 0;
  bool intel_started = false;

  uint64_t output_position = 0;   // сколько байт уже выдано наружу

  std::vector<uint8_t> main_lengths;
  std::vector<uint8_t> length_lengths;
  uint8_t aligned_lengths[kAlignedTreeSize] = {};

  HuffmanTable main_tree;
  HuffmanTable length_tree;
  HuffmanTable aligned_tree;

  BitReader bits{nullptr};
};

LzxDecoder::LzxDecoder(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

LzxDecoder::~LzxDecoder() = default;

Result<std::unique_ptr<LzxDecoder>> LzxDecoder::Create(uint32_t window_bits) {
  const uint32_t slots = PositionSlots(window_bits);
  if (slots == 0) {
    return Fail(Error::kUnsupported,
                "размер окна LZX вне допустимого: " +
                    std::to_string(window_bits));
  }

  auto state = std::make_unique<State>();
  state->window_bits = window_bits;
  state->window_size = 1u << window_bits;
  state->position_slots = slots;
  state->main_symbols = kNumChars + slots * 8;

  state->window.assign(state->window_size, 0);
  // Длины кодов переносятся из блока в блок разностями, поэтому в начале
  // они обязаны быть нулевыми.
  state->main_lengths.assign(state->main_symbols, 0);
  state->length_lengths.assign(kLengthTreeSize, 0);

  return std::unique_ptr<LzxDecoder>(new LzxDecoder(std::move(state)));
}

namespace {

// Длины кодов передаются разностями от предыдущего блока и сжаты
// собственным деревом: так повторная передача почти не стоит места.
Status ReadLengths(BitReader* bits, uint8_t* lengths, uint32_t first,
                   uint32_t last) {
  uint8_t pre_lengths[kPreTreeSize];
  for (uint32_t i = 0; i < kPreTreeSize; ++i) {
    auto value = bits->Read(4);
    ZORCRATE_RETURN_IF_ERROR(value.status());
    pre_lengths[i] = static_cast<uint8_t>(value.value());
  }

  HuffmanTable pre_tree;
  ZORCRATE_RETURN_IF_ERROR(pre_tree.Build(pre_lengths, kPreTreeSize));

  uint32_t index = first;
  while (index < last) {
    auto symbol = pre_tree.Decode(bits);
    ZORCRATE_RETURN_IF_ERROR(symbol.status());

    if (symbol.value() == 17) {
      // Подряд идущие нули, короткая форма.
      auto count = bits->Read(4);
      ZORCRATE_RETURN_IF_ERROR(count.status());
      uint32_t repeat = count.value() + 4;
      while (repeat-- > 0 && index < last) lengths[index++] = 0;
    } else if (symbol.value() == 18) {
      // Подряд идущие нули, длинная форма.
      auto count = bits->Read(5);
      ZORCRATE_RETURN_IF_ERROR(count.status());
      uint32_t repeat = count.value() + 20;
      while (repeat-- > 0 && index < last) lengths[index++] = 0;
    } else if (symbol.value() == 19) {
      // Повтор одной и той же длины.
      auto count = bits->Read(1);
      ZORCRATE_RETURN_IF_ERROR(count.status());
      uint32_t repeat = count.value() + 4;

      auto next = pre_tree.Decode(bits);
      ZORCRATE_RETURN_IF_ERROR(next.status());
      int value = static_cast<int>(lengths[index]) -
                  static_cast<int>(next.value());
      if (value < 0) value += 17;
      while (repeat-- > 0 && index < last) {
        lengths[index++] = static_cast<uint8_t>(value);
      }
    } else {
      int value = static_cast<int>(lengths[index]) -
                  static_cast<int>(symbol.value());
      if (value < 0) value += 17;
      lengths[index++] = static_cast<uint8_t>(value);
    }
  }
  return Status::Ok();
}

}  // namespace

// --------------------------------------------------------------------------
// Распаковка кадра
// --------------------------------------------------------------------------

Status LzxDecoder::DecodeFrame(Reader* source, uint8_t* out, size_t size) {
  State* state = state_.get();
  if (size > kFrameSize) {
    return Fail(Error::kInvalidArgument, "кадр LZX длиннее допустимого");
  }
  state->bits.Attach(source);
  BitReader& bits = state->bits;
  const PositionTables& tables = Tables();

  // Заголовок потока читается один раз: он говорит, применялось ли
  // преобразование вызовов x86 и к какому объёму данных.
  if (!state->header_read) {
    auto flag = bits.Read(1);
    ZORCRATE_RETURN_IF_ERROR(flag.status());
    if (flag.value() != 0) {
      auto high = bits.Read(16);
      ZORCRATE_RETURN_IF_ERROR(high.status());
      auto low = bits.Read(16);
      ZORCRATE_RETURN_IF_ERROR(low.status());
      state->intel_filesize = (high.value() << 16) | low.value();
    }
    state->header_read = true;
  }

  const uint32_t frame_start = state->window_position;
  uint32_t produced = 0;

  while (produced < size) {
    if (state->block_remaining == 0) {
      // Новый блок: тип и длина.
      auto type = bits.Read(3);
      ZORCRATE_RETURN_IF_ERROR(type.status());
      auto high = bits.Read(16);
      ZORCRATE_RETURN_IF_ERROR(high.status());
      auto low = bits.Read(8);
      ZORCRATE_RETURN_IF_ERROR(low.status());

      state->block_type = static_cast<int>(type.value());
      state->block_length = (high.value() << 8) | low.value();
      state->block_remaining = state->block_length;

      switch (state->block_type) {
        case kBlockAligned: {
          for (uint32_t i = 0; i < kAlignedTreeSize; ++i) {
            auto value = bits.Read(3);
            ZORCRATE_RETURN_IF_ERROR(value.status());
            state->aligned_lengths[i] = static_cast<uint8_t>(value.value());
          }
          ZORCRATE_RETURN_IF_ERROR(state->aligned_tree.Build(
              state->aligned_lengths, kAlignedTreeSize));
        }
          [[fallthrough]];   // дальше всё как в обычном блоке

        case kBlockVerbatim: {
          // Литералы и ячейки расстояний передаются двумя частями: так
          // разностное кодирование длин работает лучше.
          ZORCRATE_RETURN_IF_ERROR(
              ReadLengths(&bits, state->main_lengths.data(), 0, kNumChars));
          ZORCRATE_RETURN_IF_ERROR(ReadLengths(&bits, state->main_lengths.data(),
                                          kNumChars, state->main_symbols));
          ZORCRATE_RETURN_IF_ERROR(state->main_tree.Build(
              state->main_lengths.data(), state->main_symbols));

          ZORCRATE_RETURN_IF_ERROR(ReadLengths(&bits, state->length_lengths.data(),
                                          0, kLengthTreeSize));
          ZORCRATE_RETURN_IF_ERROR(state->length_tree.Build(
              state->length_lengths.data(), kLengthTreeSize));
          state->intel_started = true;
          break;
        }

        case kBlockUncompressed: {
          state->intel_started = true;
          // Данные лежат байтами, минуя битовый поток: выравниваемся на
          // границу слова и читаем три расстояния по четыре байта.
          bits.AlignToWord();

          uint8_t raw[12];
          ZORCRATE_RETURN_IF_ERROR(bits.ReadBytes(raw, sizeof(raw)));
          state->r0 = ReadLe32(raw);
          state->r1 = ReadLe32(raw + 4);
          state->r2 = ReadLe32(raw + 8);
          break;
        }

        default:
          return Fail(Error::kDataError,
                      "неизвестный тип блока LZX: " +
                          std::to_string(state->block_type));
      }
    }

    // Порция, которую можно взять за один заход: меньшее из остатка
    // кадра и остатка блока.
    uint32_t run = static_cast<uint32_t>(size) - produced;
    if (run > state->block_remaining) run = state->block_remaining;
    state->block_remaining -= run;
    produced += run;

    if (state->block_type == kBlockUncompressed) {
      // Несжатый блок копируется как есть.
      uint32_t left = run;
      while (left > 0) {
        const uint32_t room = state->window_size - state->window_position;
        const uint32_t take = std::min(left, room);
        ZORCRATE_RETURN_IF_ERROR(bits.ReadBytes(
            state->window.data() + state->window_position, take));
        state->window_position = (state->window_position + take) %
                                 state->window_size;
        left -= take;
      }

      if (state->block_remaining == 0 && (state->block_length & 1) != 0) {
        // Блок дополнен до чётной длины.
        uint8_t padding = 0;
        ZORCRATE_RETURN_IF_ERROR(bits.ReadBytes(&padding, 1));
      }
      continue;
    }

    // Сжатый блок: литералы и совпадения.
    //
    // Счётчик знаковый, потому что последнее совпадение вправе перейти
    // через конец порции: блок может кончиться в середине совпадения, и
    // это законно — данные для него уже лежат в окне.
    int64_t left = run;
    while (left > 0) {
      auto symbol = state->main_tree.Decode(&bits);
      ZORCRATE_RETURN_IF_ERROR(symbol.status());

      if (symbol.value() < kNumChars) {
        state->window[state->window_position] =
            static_cast<uint8_t>(symbol.value());
        state->window_position =
            (state->window_position + 1) % state->window_size;
        --left;
        continue;
      }

      const uint32_t element = symbol.value() - kNumChars;
      uint32_t match_length = element & 7;
      if (match_length == 7) {
        auto extra = state->length_tree.Decode(&bits);
        ZORCRATE_RETURN_IF_ERROR(extra.status());
        match_length += extra.value();
      }
      match_length += kMinMatch;

      const uint32_t slot = element >> 3;
      uint32_t offset = 0;

      if (slot == 0) {
        offset = state->r0;
      } else if (slot == 1) {
        offset = state->r1;
        state->r1 = state->r0;
        state->r0 = offset;
      } else if (slot == 2) {
        offset = state->r2;
        state->r2 = state->r0;
        state->r0 = offset;
      } else {
        if (slot >= 51) {
          return Fail(Error::kDataError, "ячейка расстояния LZX вне таблицы");
        }
        const uint32_t extra = tables.extra_bits[slot];

        if (state->block_type == kBlockAligned && extra >= 3) {
          // Младшие три бита расстояния закодированы отдельным деревом.
          auto high = bits.Read(static_cast<int>(extra - 3));
          ZORCRATE_RETURN_IF_ERROR(high.status());
          auto aligned = state->aligned_tree.Decode(&bits);
          ZORCRATE_RETURN_IF_ERROR(aligned.status());
          offset = tables.base[slot] - 2 + (high.value() << 3) +
                   aligned.value();
        } else {
          auto value = bits.Read(static_cast<int>(extra));
          ZORCRATE_RETURN_IF_ERROR(value.status());
          offset = tables.base[slot] - 2 + value.value();
        }

        state->r2 = state->r1;
        state->r1 = state->r0;
        state->r0 = offset;
      }

      if (offset == 0 || offset > state->window_size) {
        return Fail(Error::kDataError, "недопустимое расстояние в LZX");
      }

      uint32_t source_position =
          (state->window_position + state->window_size - offset) %
          state->window_size;
      for (uint32_t i = 0; i < match_length; ++i) {
        state->window[state->window_position] = state->window[source_position];
        state->window_position =
            (state->window_position + 1) % state->window_size;
        source_position = (source_position + 1) % state->window_size;
      }
      left -= match_length;
    }

    if (left < 0) {
      // Перебор относится к следующей порции: он уже записан в окно.
      const uint32_t excess = static_cast<uint32_t>(-left);
      if (excess > state->block_remaining) {
        return Fail(Error::kDataError,
                    "совпадение LZX выходит за пределы блока");
      }
      if (produced + excess > size) {
        return Fail(Error::kDataError, "совпадение LZX выходит за кадр");
      }
      state->block_remaining -= excess;
      produced += excess;
    }
  }

  // Сжатые данные кадра дополнены до целого числа слов: следующий кадр
  // начинается с нового блока архива, а значит с границы слова.
  bits.AlignToWord();

  // Кадр готов — переносим его из окна наружу.
  for (size_t i = 0; i < size; ++i) {
    out[i] = state->window[(frame_start + i) % state->window_size];
  }

  // Обратное преобразование вызовов x86. Прямое делалось сжимателем, и
  // без обратного машинный код распакуется с испорченными адресами.
  if (state->intel_started && state->intel_filesize != 0 &&
      state->output_position < 0x40000000ull && size > 10) {
    const int64_t position = static_cast<int64_t>(state->output_position);
    const int64_t file_size = static_cast<int64_t>(state->intel_filesize);

    for (size_t i = 0; i + 10 < size; ) {
      if (out[i] != 0xE8) {
        ++i;
        continue;
      }
      const int64_t absolute = static_cast<int32_t>(ReadLe32(out + i + 1));
      const int64_t current = position + static_cast<int64_t>(i);

      if (absolute >= -current && absolute < file_size) {
        const int64_t relative =
            absolute >= 0 ? absolute - current : absolute + file_size;
        WriteLe32(out + i + 1, static_cast<uint32_t>(relative));
      }
      i += 5;
    }
  }

  state->output_position += size;
  return Status::Ok();
}

}  // namespace zorcrate
