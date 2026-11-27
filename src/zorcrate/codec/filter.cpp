#include "filter.h"

#include <cstring>
#include <vector>

extern "C" {
#include "Bra.h"
#include "Delta.h"
}

namespace zorcrate {
namespace {

// Буфер берётся с запасом на выравнивание: преобразованиям нужен указатель,
// кратный шестнадцати, а обычное размещение такого не обещает.
constexpr size_t kBufferSize = 64 * 1024;
constexpr size_t kAlignment = 16;

using BranchFunction = uint8_t* (*)(uint8_t* data, size_t size, uint32_t pc);

BranchFunction BranchFor(FilterReader::Kind kind) {
  switch (kind) {
    case FilterReader::Kind::kArm:      return z7_BranchConv_ARM_Dec;
    case FilterReader::Kind::kArmThumb: return z7_BranchConv_ARMT_Dec;
    case FilterReader::Kind::kArm64:    return z7_BranchConv_ARM64_Dec;
    case FilterReader::Kind::kPowerPc:  return z7_BranchConv_PPC_Dec;
    case FilterReader::Kind::kSparc:    return z7_BranchConv_SPARC_Dec;
    case FilterReader::Kind::kIa64:     return z7_BranchConv_IA64_Dec;
    case FilterReader::Kind::kRiscV:    return z7_BranchConv_RISCV_Dec;
    default:                            return nullptr;
  }
}

// Перестановка байт внутри групп. Преобразование обратно само себе,
// поэтому отдельного обратного не нужно.
void SwapBytes(uint8_t* data, size_t size, size_t group) {
  for (size_t i = 0; i + group <= size; i += group) {
    for (size_t low = 0, high = group - 1; low < high; ++low, --high) {
      const uint8_t keep = data[i + low];
      data[i + low] = data[i + high];
      data[i + high] = keep;
    }
  }
}

size_t SwapGroup(FilterReader::Kind kind) {
  return kind == FilterReader::Kind::kSwap2 ? 2 : 4;
}

bool IsSwap(FilterReader::Kind kind) {
  return kind == FilterReader::Kind::kSwap2 ||
         kind == FilterReader::Kind::kSwap4;
}

}  // namespace

// --------------------------------------------------------------------------

struct FilterReader::State {
  Reader* source = nullptr;
  Kind kind = Kind::kDelta;

  // Delta
  uint8_t delta_state[DELTA_STATE_SIZE] = {};
  unsigned delta = 1;

  // Преобразование переходов
  BranchFunction branch = nullptr;
  uint32_t x86_state = 0;
  uint32_t position = 0;          // виртуальный счётчик команд

  std::vector<uint8_t> storage;
  uint8_t* buffer = nullptr;      // выровненное начало внутри storage
  size_t begin = 0;               // начало ещё не отданных данных
  size_t end = 0;                 // конец прочитанных данных
  size_t ready = 0;               // сколько байт с begin уже преобразовано
  bool source_ended = false;
};

FilterReader::FilterReader(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

FilterReader::~FilterReader() = default;

Result<std::unique_ptr<FilterReader>> FilterReader::Create(
    Reader* source, Kind kind, const uint8_t* properties,
    size_t properties_size) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "нет источника данных");
  }

  auto state = std::make_unique<State>();
  state->source = source;
  state->kind = kind;

  if (kind == Kind::kDelta) {
    if (properties_size != 1) {
      return Fail(Error::kBadFormat,
                  "у фильтра Delta должен быть ровно один байт свойств");
    }
    state->delta = static_cast<unsigned>(properties[0]) + 1;
    Delta_Init(state->delta_state);
  } else if (IsSwap(kind)) {
    // Свойств у перестановки нет: размер группы задан самим методом.
  } else if (kind != Kind::kX86) {
    state->branch = BranchFor(kind);
    if (state->branch == nullptr) {
      return Fail(Error::kUnsupportedMethod, "неизвестный фильтр переходов");
    }
  }

  state->storage.resize(kBufferSize + kAlignment);
  auto address = reinterpret_cast<uintptr_t>(state->storage.data());
  const size_t shift = (kAlignment - (address % kAlignment)) % kAlignment;
  state->buffer = state->storage.data() + shift;

  return std::unique_ptr<FilterReader>(new FilterReader(std::move(state)));
}

Result<size_t> FilterReader::Read(void* buffer, size_t size) {
  State* state = state_.get();
  auto* out = static_cast<uint8_t*>(buffer);
  size_t produced = 0;

  while (produced < size) {
    if (state->ready == 0) {
      // Необработанный хвост переносим в начало: следующий кусок данных
      // должен лечь сразу за ним, иначе преобразование не сойдётся на стыке.
      const size_t leftover = state->end - state->begin;
      if (leftover > 0 && state->begin > 0) {
        std::memmove(state->buffer, state->buffer + state->begin, leftover);
      }
      state->begin = 0;
      state->end = leftover;

      if (!state->source_ended && state->end < kBufferSize) {
        auto got = state->source->Read(state->buffer + state->end,
                                       kBufferSize - state->end);
        ZORCRATE_RETURN_IF_ERROR(got.status());
        if (got.value() == 0) {
          state->source_ended = true;
        } else {
          state->end += got.value();
        }
      }

      if (state->end == 0) break;   // данные кончились

      size_t processed = 0;
      if (state->kind == Kind::kDelta) {
        Delta_Decode(state->delta_state, state->delta, state->buffer,
                     state->end);
        processed = state->end;
      } else if (IsSwap(state->kind)) {
        const size_t group = SwapGroup(state->kind);
        processed = state->end - state->end % group;
        SwapBytes(state->buffer, processed, group);
      } else if (state->kind == Kind::kX86) {
        processed = static_cast<size_t>(
            z7_BranchConvSt_X86_Dec(state->buffer, state->end,
                                    state->position, &state->x86_state) -
            state->buffer);
      } else {
        processed = static_cast<size_t>(
            state->branch(state->buffer, state->end, state->position) -
            state->buffer);
      }

      if (processed == 0) {
        if (!state->source_ended) continue;   // нужен ещё кусок данных
        // Хвост короче выравнивания преобразовывать нечем: по устройству
        // этих фильтров он остаётся как есть.
        processed = state->end;
      }

      state->position += static_cast<uint32_t>(processed);
      state->ready = processed;
    }

    size_t take = size - produced;
    if (take > state->ready) take = state->ready;
    std::memcpy(out + produced, state->buffer + state->begin, take);
    produced += take;
    state->begin += take;
    state->ready -= take;
  }

  return produced;
}

}  // namespace zorcrate
