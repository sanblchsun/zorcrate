#include "lzma.h"

#include <cstdlib>
#include <cstring>
#include <vector>

extern "C" {
#include "Lzma2Dec.h"
#include "LzmaDec.h"
}

namespace zorcrate {
namespace {

// Распределитель памяти для SDK. Отдельного учёта не ведём: размер словаря
// проверяется заранее, а всё остальное в распаковщике невелико.
void* SdkAlloc(ISzAllocPtr, size_t size) { return std::malloc(size); }
void SdkFree(ISzAllocPtr, void* address) { std::free(address); }
const ISzAlloc kSdkAlloc = {SdkAlloc, SdkFree};

// Сколько сжатых данных читаем за раз. Размер подобран так, чтобы вызовов
// было немного, а память оставалась незаметной на фоне словаря.
constexpr size_t kInputChunk = 64 * 1024;

Status FromSdkResult(int result) {
  switch (result) {
    case SZ_OK:
      return Status::Ok();
    case SZ_ERROR_DATA:
      return Fail(Error::kDataError, "повреждённые данные LZMA");
    case SZ_ERROR_MEM:
      return Fail(Error::kNoMemory, "не хватило памяти для распаковки LZMA");
    case SZ_ERROR_UNSUPPORTED:
      return Fail(Error::kUnsupportedMethod,
                  "неподдерживаемые свойства LZMA");
    case SZ_ERROR_INPUT_EOF:
      return Fail(Error::kUnexpectedEnd, "данные LZMA кончились раньше срока");
    default:
      return Fail(Error::kDataError,
                  "ошибка распаковки LZMA: " + std::to_string(result));
  }
}

}  // namespace

// --------------------------------------------------------------------------

struct LzmaDecoder::State {
  Reader* source = nullptr;
  Variant variant = Variant::kLzma;

  CLzmaDec lzma{};
  CLzma2Dec lzma2{};
  bool allocated = false;

  uint64_t remaining = 0;     // сколько ещё должно получиться
  std::vector<uint8_t> input;
  size_t input_pos = 0;
  size_t input_size = 0;
  bool source_ended = false;

  ~State() {
    if (!allocated) return;
    if (variant == Variant::kLzma) {
      LzmaDec_Free(&lzma, &kSdkAlloc);
    } else {
      Lzma2Dec_Free(&lzma2, &kSdkAlloc);
    }
  }
};

LzmaDecoder::LzmaDecoder(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

LzmaDecoder::~LzmaDecoder() = default;

Result<uint64_t> LzmaDictionarySize(LzmaDecoder::Variant variant,
                                    const uint8_t* properties,
                                    size_t properties_size) {
  if (variant == LzmaDecoder::Variant::kLzma) {
    if (properties_size < 5) {
      return Fail(Error::kBadFormat, "свойства LZMA короче пяти байт");
    }
    // Байты 1-4 — размер словаря, младшим байтом вперёд.
    return static_cast<uint64_t>(properties[1]) |
           (static_cast<uint64_t>(properties[2]) << 8) |
           (static_cast<uint64_t>(properties[3]) << 16) |
           (static_cast<uint64_t>(properties[4]) << 24);
  }

  if (properties_size < 1) {
    return Fail(Error::kBadFormat, "свойства LZMA2 пусты");
  }

  // В LZMA2 размер словаря упакован в один байт: чётные значения дают
  // степень двойки, нечётные — полтора от неё.
  const uint8_t packed = properties[0];
  if (packed > 40) {
    return Fail(Error::kBadFormat, "недопустимый размер словаря LZMA2");
  }
  if (packed == 40) return 0xFFFFFFFFull;
  return (static_cast<uint64_t>(2) | (packed & 1)) << (packed / 2 + 11);
}

Result<std::unique_ptr<LzmaDecoder>> LzmaDecoder::Create(
    Reader* source, Variant variant, const uint8_t* properties,
    size_t properties_size, uint64_t unpacked_size, uint64_t max_dictionary) {
  if (source == nullptr) {
    return Fail(Error::kInvalidArgument, "нет источника данных");
  }

  auto dictionary = LzmaDictionarySize(variant, properties, properties_size);
  ZORCRATE_RETURN_IF_ERROR(dictionary.status());
  if (dictionary.value() > max_dictionary) {
    return Fail(Error::kLimitExceeded,
                "словарь распаковщика " + std::to_string(dictionary.value()) +
                    " байт превышает предел " + std::to_string(max_dictionary));
  }

  auto state = std::make_unique<State>();
  state->source = source;
  state->variant = variant;
  state->remaining = unpacked_size;
  state->input.resize(kInputChunk);

  if (variant == Variant::kLzma) {
    LzmaDec_Construct(&state->lzma);
    const SRes result = LzmaDec_Allocate(
        &state->lzma, properties, static_cast<unsigned>(properties_size),
        &kSdkAlloc);
    if (result != SZ_OK) return FromSdkResult(result);
    state->allocated = true;
    LzmaDec_Init(&state->lzma);
  } else {
    Lzma2Dec_Construct(&state->lzma2);
    const SRes result =
        Lzma2Dec_Allocate(&state->lzma2, properties[0], &kSdkAlloc);
    if (result != SZ_OK) return FromSdkResult(result);
    state->allocated = true;
    Lzma2Dec_Init(&state->lzma2);
  }

  return std::unique_ptr<LzmaDecoder>(new LzmaDecoder(std::move(state)));
}

Result<size_t> LzmaDecoder::Read(void* buffer, size_t size) {
  State* state = state_.get();
  auto* out = static_cast<uint8_t*>(buffer);
  size_t produced = 0;

  while (produced < size && state->remaining > 0) {
    // Подкачиваем сжатые данные, когда разобрали всё прочитанное.
    if (state->input_pos == state->input_size && !state->source_ended) {
      auto got = state->source->Read(state->input.data(), state->input.size());
      ZORCRATE_RETURN_IF_ERROR(got.status());
      state->input_pos = 0;
      state->input_size = got.value();
      if (got.value() == 0) state->source_ended = true;
    }

    size_t want = size - produced;
    if (want > state->remaining) want = static_cast<size_t>(state->remaining);

    SizeT destination_size = want;
    SizeT source_size = state->input_size - state->input_pos;
    ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;

    // Признак конца потока в 7z не используется: размер известен из
    // оглавления, поэтому всегда просим распаковать ровно столько, сколько
    // поместится, и останавливаемся по счётчику.
    SRes result;
    if (state->variant == Variant::kLzma) {
      result = LzmaDec_DecodeToBuf(&state->lzma, out + produced,
                                   &destination_size,
                                   state->input.data() + state->input_pos,
                                   &source_size, LZMA_FINISH_ANY, &status);
    } else {
      result = Lzma2Dec_DecodeToBuf(&state->lzma2, out + produced,
                                    &destination_size,
                                    state->input.data() + state->input_pos,
                                    &source_size, LZMA_FINISH_ANY, &status);
    }
    if (result != SZ_OK) return FromSdkResult(result);

    state->input_pos += source_size;
    produced += destination_size;
    state->remaining -= destination_size;

    if (destination_size == 0 && source_size == 0) {
      if (state->source_ended) {
        return Fail(Error::kUnexpectedEnd,
                    "сжатые данные кончились раньше, чем распакованные");
      }
      if (status == LZMA_STATUS_FINISHED_WITH_MARK) {
        return Fail(Error::kDataError,
                    "поток LZMA кончился раньше заявленного размера");
      }
    }
  }

  return produced;
}

}  // namespace zorcrate
