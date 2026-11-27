#include "lzma_encoder.h"

#include <cstdlib>

extern "C" {
#include "Lzma2Enc.h"
}

namespace zorcrate {
namespace {

void* SdkAlloc(ISzAllocPtr, size_t size) { return std::malloc(size); }
void SdkFree(ISzAllocPtr, void* address) { std::free(address); }
const ISzAlloc kSdkAlloc = {SdkAlloc, SdkFree};

// Переходники к потокам SDK. Структуры простые, без нетривиальных членов:
// SDK передаёт обратно указатель на первое поле, и мы возвращаемся от него
// к самой структуре приведением типа.
struct InputBridge {
  ISeqInStream vt;
  Reader* source;
  uint64_t total;
  Status* error;
};

struct OutputBridge {
  ISeqOutStream vt;
  Writer* destination;
  uint64_t total;
  Status* error;
};

SRes BridgeRead(ISeqInStreamPtr pp, void* buffer, size_t* size) {
  auto* self =
      const_cast<InputBridge*>(reinterpret_cast<const InputBridge*>(pp));
  auto got = self->source->Read(buffer, *size);
  if (!got.ok()) {
    *self->error = got.status();
    *size = 0;
    return SZ_ERROR_READ;
  }
  *size = got.value();
  self->total += got.value();
  return SZ_OK;
}

size_t BridgeWrite(ISeqOutStreamPtr pp, const void* buffer, size_t size) {
  auto* self =
      const_cast<OutputBridge*>(reinterpret_cast<const OutputBridge*>(pp));
  const Status status = self->destination->Write(buffer, size);
  if (!status.ok()) {
    *self->error = status;
    return 0;   // меньше запрошенного означает для SDK ошибку
  }
  self->total += size;
  return size;
}

Status FromSdkResult(int result) {
  switch (result) {
    case SZ_OK:            return Status::Ok();
    case SZ_ERROR_MEM:     return Fail(Error::kNoMemory,
                                       "не хватило памяти для сжатия LZMA2");
    case SZ_ERROR_PARAM:   return Fail(Error::kInvalidArgument,
                                       "недопустимые настройки сжатия LZMA2");
    case SZ_ERROR_WRITE:   return Fail(Error::kIoWrite,
                                       "не удалось записать сжатые данные");
    case SZ_ERROR_READ:    return Fail(Error::kIoRead,
                                       "не удалось прочитать данные для сжатия");
    default:               return Fail(Error::kInternal,
                                       "ошибка сжатия LZMA2: " +
                                           std::to_string(result));
  }
}

}  // namespace

Result<Lzma2EncodeResult> EncodeLzma2(Reader* source, Writer* destination,
                                      const Lzma2EncodeOptions& options) {
  if (source == nullptr || destination == nullptr) {
    return Fail(Error::kInvalidArgument, "поток не задан");
  }
  if (options.level < 0 || options.level > 9) {
    return Fail(Error::kInvalidArgument,
                "уровень сжатия вне диапазона 0-9: " +
                    std::to_string(options.level));
  }

  CLzma2EncHandle handle = Lzma2Enc_Create(&kSdkAlloc, &kSdkAlloc);
  if (handle == nullptr) {
    return Fail(Error::kNoMemory, "не удалось создать сжиматель LZMA2");
  }

  CLzma2EncProps props;
  Lzma2EncProps_Init(&props);
  props.lzmaProps.level = options.level;
  if (options.dictionary_size != 0) {
    props.lzmaProps.dictSize = static_cast<UInt32>(
        options.dictionary_size > 0xFFFFFFFFull ? 0xFFFFFFFFull
                                                : options.dictionary_size);
  }
  // Один блок на весь поток: разбиение нужно только для сжатия в несколько
  // потоков исполнения, а оно ухудшает сжатие на стыках блоков.
  props.blockSize = LZMA2_ENC_PROPS_BLOCK_SIZE_SOLID;
  props.numBlockThreads_Reduced = 1;
  props.numBlockThreads_Max = 1;
  props.numTotalThreads = 1;

  SRes result = Lzma2Enc_SetProps(handle, &props);
  if (result != SZ_OK) {
    Lzma2Enc_Destroy(handle);
    return FromSdkResult(result);
  }
  if (options.expected_size != 0) {
    Lzma2Enc_SetDataSize(handle, options.expected_size);
  }

  Lzma2EncodeResult outcome;
  outcome.properties = Lzma2Enc_WriteProperties(handle);

  Status error = Status::Ok();
  InputBridge input{{BridgeRead}, source, 0, &error};
  OutputBridge output{{BridgeWrite}, destination, 0, &error};

  result = Lzma2Enc_Encode2(handle, &output.vt, nullptr, nullptr, &input.vt,
                            nullptr, 0, nullptr);
  Lzma2Enc_Destroy(handle);

  // Ошибка ввода-вывода точнее кода SDK: она знает, что именно случилось.
  if (!error.ok()) return error;
  if (result != SZ_OK) return FromSdkResult(result);

  outcome.packed = output.total;
  outcome.unpacked = input.total;
  return outcome;
}

}  // namespace zorcrate
