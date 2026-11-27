#include "ppmd.h"

#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {
#include "Ppmd7.h"
}

namespace zorcrate {
namespace {

void* SdkAlloc(ISzAllocPtr, size_t size) { return std::malloc(size); }
void SdkFree(ISzAllocPtr, void* address) { std::free(address); }
const ISzAlloc kSdkAlloc = {SdkAlloc, SdkFree};

constexpr size_t kInputChunk = 64 * 1024;

// Источник байт для модели. Простая структура без нетривиальных членов:
// SDK передаёт обратно указатель на первое поле, и мы возвращаемся от него
// к самой структуре приведением типа — так устроены все его интерфейсы.
struct ByteSource {
  IByteIn vt;
  Reader* source;
  uint8_t* chunk;
  size_t size;
  size_t index;
  bool ended;
  bool failed;
};

Byte SourceReadByte(IByteInPtr pp) {
  auto* self = const_cast<ByteSource*>(reinterpret_cast<const ByteSource*>(pp));
  if (self->index >= self->size) {
    if (self->ended || self->failed) return 0;
    auto got = self->source->Read(self->chunk, kInputChunk);
    if (!got.ok()) {
      self->failed = true;
      return 0;
    }
    self->size = got.value();
    self->index = 0;
    if (self->size == 0) {
      self->ended = true;
      return 0;
    }
  }
  return self->chunk[self->index++];
}

}  // namespace

// --------------------------------------------------------------------------

struct PpmdDecoder::State {
  CPpmd7 ppmd{};
  bool allocated = false;

  ByteSource input{};
  std::vector<uint8_t> buffer;

  uint64_t remaining = 0;
  bool done = false;

  ~State() {
    if (allocated) Ppmd7_Free(&ppmd, &kSdkAlloc);
  }
};

PpmdDecoder::PpmdDecoder(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

PpmdDecoder::~PpmdDecoder() = default;

Result<uint64_t> PpmdMemorySize(const uint8_t* properties,
                                size_t properties_size) {
  if (properties_size < 5) {
    return Fail(Error::kBadFormat, "свойства PPMd короче пяти байт");
  }
  return static_cast<uint64_t>(ReadLe32(properties + 1));
}

Result<std::unique_ptr<PpmdDecoder>> PpmdDecoder::Create(
    Reader* source, const uint8_t* properties, size_t properties_size,
    uint64_t unpacked_size, uint64_t max_memory) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "нет источника данных");
  }

  auto memory = PpmdMemorySize(properties, properties_size);
  ZORCRATE_RETURN_IF_ERROR(memory.status());
  if (memory.value() > max_memory) {
    return Fail(Error::kLimitExceeded,
                "модель PPMd на " + std::to_string(memory.value()) +
                    " байт превышает предел " + std::to_string(max_memory));
  }
  if (memory.value() < PPMD7_MIN_MEM_SIZE ||
      memory.value() > PPMD7_MAX_MEM_SIZE) {
    return Fail(Error::kBadFormat, "недопустимый размер памяти PPMd");
  }

  const unsigned order = properties[0];
  if (order < PPMD7_MIN_ORDER || order > PPMD7_MAX_ORDER) {
    return Fail(Error::kBadFormat,
                "недопустимый порядок модели PPMd: " + std::to_string(order));
  }

  auto state = std::make_unique<State>();
  state->remaining = unpacked_size;
  state->buffer.resize(kInputChunk);
  state->input.vt.Read = SourceReadByte;
  state->input.source = source;
  state->input.chunk = state->buffer.data();

  Ppmd7_Construct(&state->ppmd);
  if (!Ppmd7_Alloc(&state->ppmd, static_cast<UInt32>(memory.value()),
                   &kSdkAlloc)) {
    return Fail(Error::kNoMemory,
                "не хватило памяти для модели PPMd (" +
                    std::to_string(memory.value()) + " байт)");
  }
  state->allocated = true;

  state->ppmd.rc.dec.Stream = &state->input.vt;
  if (!Ppmd7z_RangeDec_Init(&state->ppmd.rc.dec)) {
    return Fail(Error::kDataError, "не читается начало потока PPMd");
  }
  Ppmd7_Init(&state->ppmd, order);

  return std::unique_ptr<PpmdDecoder>(new PpmdDecoder(std::move(state)));
}

Result<size_t> PpmdDecoder::Read(void* buffer, size_t size) {
  State* state = state_.get();
  auto* out = static_cast<uint8_t*>(buffer);
  size_t produced = 0;

  while (produced < size && state->remaining > 0 && !state->done) {
    const int symbol = Ppmd7z_DecodeSymbol(&state->ppmd);

    if (state->input.failed) {
      return Fail(Error::kIoRead, "не удалось прочитать данные PPMd");
    }
    if (symbol == PPMD7_SYM_ERROR) {
      return Fail(Error::kDataError, "повреждённые данные PPMd");
    }
    if (symbol == PPMD7_SYM_END) {
      // Признак конца в 7z не используется: размер известен заранее, и
      // встретить его раньше срока значит, что данные не те.
      state->done = true;
      break;
    }
    if (state->input.ended) {
      return Fail(Error::kUnexpectedEnd,
                  "сжатые данные PPMd кончились раньше распакованных");
    }

    out[produced++] = static_cast<uint8_t>(symbol);
    --state->remaining;
  }

  if (produced < size && state->remaining > 0) {
    return Fail(Error::kDataError,
                "поток PPMd кончился раньше заявленного размера");
  }
  return produced;
}

}  // namespace zorcrate
