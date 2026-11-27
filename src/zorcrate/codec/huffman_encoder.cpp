#include "huffman_encoder.h"

#include <algorithm>
#include <queue>
#include <vector>

namespace zorcrate {
namespace {

// Узел при построении дерева. Частота и ссылки на потомков; для листьев
// хранится символ.
struct Node {
  uint64_t frequency = 0;
  int left = -1;
  int right = -1;
  int symbol = -1;
};

// Порядок в очереди: сначала редкие. При равных частотах предпочитаем
// узел, созданный раньше, — так результат не зависит от порядка вставки
// и сжатие воспроизводимо.
struct Compare {
  const std::vector<Node>* nodes;

  bool operator()(int left, int right) const {
    const Node& a = (*nodes)[static_cast<size_t>(left)];
    const Node& b = (*nodes)[static_cast<size_t>(right)];
    if (a.frequency != b.frequency) return a.frequency > b.frequency;
    return left > right;
  }
};

// Длины кодов обходом дерева. Рекурсия заменена явным стеком: при
// неудачных частотах глубина достигает числа символов.
void ComputeLengths(const std::vector<Node>& nodes, int root,
                    std::array<uint8_t, HuffmanEncoder::kMaxSymbols>* lengths,
                    unsigned* max_length) {
  struct Frame {
    int node;
    unsigned depth;
  };

  std::vector<Frame> stack;
  stack.push_back({root, 0});
  *max_length = 0;

  while (!stack.empty()) {
    const Frame frame = stack.back();
    stack.pop_back();

    const Node& node = nodes[static_cast<size_t>(frame.node)];
    if (node.symbol >= 0) {
      // Дерево из одного листа даёт глубину 0, но код не может быть пустым.
      const unsigned depth = frame.depth == 0 ? 1 : frame.depth;
      (*lengths)[static_cast<size_t>(node.symbol)] =
          static_cast<uint8_t>(depth);
      *max_length = std::max(*max_length, depth);
      continue;
    }

    if (node.left >= 0) stack.push_back({node.left, frame.depth + 1});
    if (node.right >= 0) stack.push_back({node.right, frame.depth + 1});
  }
}

// Укорачивает слишком длинные коды.
//
// Приём тот же, что в проверенных реализациях: самый длинный код
// переносится на уровень выше, а чтобы набор остался полным, один из более
// коротких кодов удлиняется. Повторяется, пока переполнения не останется.
void LimitCodeLengths(std::array<uint16_t, HuffmanEncoder::kMaxCodeLength + 2>*
                          count_per_length,
                      unsigned max_length) {
  auto& count = *count_per_length;

  // Переполнение: сколько кодов оказалось за пределом допустимой длины.
  int overflow = 0;
  for (unsigned length = max_length + 1;
       length <= HuffmanEncoder::kMaxCodeLength + 1; ++length) {
    overflow += count[length];
    count[max_length] = static_cast<uint16_t>(count[max_length] +
                                              count[length]);
    count[length] = 0;
  }

  while (overflow > 0) {
    // Ищем ближайшую длину, с которой можно взять код.
    unsigned length = max_length - 1;
    while (count[length] == 0) --length;

    count[length]--;                 // этот код становится длиннее
    count[length + 1] += 2;          // и расщепляется на два
    count[max_length]--;             // а один длинный уходит
    overflow -= 2;
  }
}

}  // namespace

Status HuffmanEncoder::Build(const uint32_t* frequencies, size_t symbol_count,
                             unsigned max_length) {
  if (symbol_count == 0 || symbol_count > kMaxSymbols) {
    return Fail(Error::kInvalidArgument,
                "недопустимое число символов для кодирования: " +
                    std::to_string(symbol_count));
  }
  if (max_length == 0 || max_length > kMaxCodeLength) {
    return Fail(Error::kInvalidArgument, "недопустимый предел длины кода");
  }

  symbol_count_ = symbol_count;
  codes_.fill(0);
  lengths_.fill(0);

  // Листья для символов, которые встречаются.
  std::vector<Node> nodes;
  nodes.reserve(symbol_count * 2);
  std::vector<int> used_symbols;

  for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
    if (frequencies[symbol] == 0) continue;
    Node leaf;
    leaf.frequency = frequencies[symbol];
    leaf.symbol = static_cast<int>(symbol);
    nodes.push_back(leaf);
    used_symbols.push_back(static_cast<int>(nodes.size()) - 1);
  }

  // Набор кодов обязан быть полным, а из одного кода полного набора не
  // получится. Поэтому при одном или нуле используемых символов добавляем
  // недостающие с нулевой частотой: лишний код занимает один бит в таблице
  // и не влияет на размер данных.
  if (used_symbols.size() < 2) {
    for (size_t symbol = 0;
         symbol < symbol_count && used_symbols.size() < 2; ++symbol) {
      const bool already_used = std::any_of(
          used_symbols.begin(), used_symbols.end(), [&](int index) {
            return nodes[static_cast<size_t>(index)].symbol ==
                   static_cast<int>(symbol);
          });
      if (already_used) continue;

      Node leaf;
      leaf.frequency = 0;
      leaf.symbol = static_cast<int>(symbol);
      nodes.push_back(leaf);
      used_symbols.push_back(static_cast<int>(nodes.size()) - 1);
    }
  }

  if (used_symbols.size() < 2) {
    return Fail(Error::kInternal,
                "в алфавите меньше двух символов, код построить нельзя");
  }

  // Собираем дерево: на каждом шаге соединяем два самых редких узла.
  Compare compare{&nodes};
  std::priority_queue<int, std::vector<int>, Compare> queue(compare);
  for (const int index : used_symbols) queue.push(index);

  while (queue.size() > 1) {
    const int left = queue.top();
    queue.pop();
    const int right = queue.top();
    queue.pop();

    Node parent;
    parent.frequency = nodes[static_cast<size_t>(left)].frequency +
                       nodes[static_cast<size_t>(right)].frequency;
    parent.left = left;
    parent.right = right;
    nodes.push_back(parent);
    queue.push(static_cast<int>(nodes.size()) - 1);
  }

  unsigned actual_max = 0;
  ComputeLengths(nodes, queue.top(), &lengths_, &actual_max);

  // Длины сверх предела перераспределяем.
  if (actual_max > max_length) {
    std::array<uint16_t, kMaxCodeLength + 2> count_per_length{};
    for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
      if (lengths_[symbol] != 0) ++count_per_length[lengths_[symbol]];
    }

    LimitCodeLengths(&count_per_length, max_length);

    // Назначаем новые длины: более частым символам — более короткие коды.
    std::vector<size_t> by_frequency;
    by_frequency.reserve(symbol_count);
    for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
      if (lengths_[symbol] != 0) by_frequency.push_back(symbol);
    }
    std::sort(by_frequency.begin(), by_frequency.end(),
              [frequencies](size_t left, size_t right) {
                if (frequencies[left] != frequencies[right]) {
                  return frequencies[left] > frequencies[right];
                }
                return left < right;
              });

    size_t position = 0;
    for (unsigned length = 1; length <= max_length; ++length) {
      for (uint16_t i = 0; i < count_per_length[length]; ++i) {
        if (position >= by_frequency.size()) break;
        lengths_[by_frequency[position++]] = static_cast<uint8_t>(length);
      }
    }
  }

  // Канонические коды: внутри одной длины — по возрастанию номера символа.
  std::array<uint16_t, kMaxCodeLength + 2> next_code{};
  std::array<uint16_t, kMaxCodeLength + 2> count{};
  for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
    if (lengths_[symbol] != 0) ++count[lengths_[symbol]];
  }

  uint16_t code = 0;
  for (unsigned length = 1; length <= kMaxCodeLength; ++length) {
    code = static_cast<uint16_t>((code + count[length - 1]) << 1);
    next_code[length] = code;
  }

  for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
    if (lengths_[symbol] != 0) {
      codes_[symbol] = next_code[lengths_[symbol]]++;
    }
  }

  return Status::Ok();
}

Status HuffmanEncoder::BuildFromLengths(const uint8_t* lengths,
                                        size_t symbol_count) {
  if (symbol_count == 0 || symbol_count > kMaxSymbols) {
    return Fail(Error::kInvalidArgument,
                "недопустимое число символов: " +
                    std::to_string(symbol_count));
  }

  symbol_count_ = symbol_count;
  codes_.fill(0);
  lengths_.fill(0);

  std::array<uint16_t, kMaxCodeLength + 2> count{};
  for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
    if (lengths[symbol] > kMaxCodeLength) {
      return Fail(Error::kInvalidArgument, "длина кода больше предела");
    }
    lengths_[symbol] = lengths[symbol];
    if (lengths[symbol] != 0) ++count[lengths[symbol]];
  }

  // Канонические коды: те же правила, что при построении по частотам.
  std::array<uint16_t, kMaxCodeLength + 2> next_code{};
  uint16_t code = 0;
  for (unsigned length = 1; length <= kMaxCodeLength; ++length) {
    code = static_cast<uint16_t>((code + count[length - 1]) << 1);
    next_code[length] = code;
  }

  for (size_t symbol = 0; symbol < symbol_count; ++symbol) {
    if (lengths_[symbol] != 0) {
      codes_[symbol] = next_code[lengths_[symbol]]++;
    }
  }
  return Status::Ok();
}

uint64_t HuffmanEncoder::EstimateBits(const uint32_t* frequencies) const {
  uint64_t bits = 0;
  for (size_t symbol = 0; symbol < symbol_count_; ++symbol) {
    bits += static_cast<uint64_t>(frequencies[symbol]) * lengths_[symbol];
  }
  return bits;
}

}  // namespace zorcrate
