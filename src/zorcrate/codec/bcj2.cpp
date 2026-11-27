#include "bcj2.h"

#include <algorithm>
#include <cstring>
#include <vector>

extern "C" {
#include "Bcj2.h"
}

namespace zorcrate {
namespace {

// Порция подкачки на каждый поток. Потоки адресов читаются по четыре байта,
// поэтому размер кратен четырём.
constexpr size_t kChunk = 64 * 1024;

// Окно одного входного потока.
//
// Преобразователь читает прямо из буфера и сдвигает указатель сам, а при
// исчерпании потока сообщает, какой именно подкачать. Остаток переносится
// в начало: у потоков адресов отдавать можно только целые четвёрки байт, и
// неполная четвёрка ждёт продолжения.
class StreamWindow {
 public:
  void Attach(Reader* source, bool whole_words) {
    source_ = source;
    whole_words_ = whole_words;
    data_.resize(kChunk);
  }

  const uint8_t* begin() const { return data_.data(); }
  const uint8_t* end() const { return data_.data() + available_; }

  // Запоминает, сколько байт преобразователь успел прочитать.
  void Consumed(const uint8_t* position) {
    consumed_ = static_cast<size_t>(position - data_.data());
  }

  // Подкачивает данные. Возвращает false, если добавить нечего: для
  // преобразователя это значит, что данные кончились раньше срока.
  Result<bool> Refill() {
    // Сколько отданного оставалось непрочитанным: по росту этого числа и
    // видно, появились ли новые данные.
    const size_t before = available_ - consumed_;

    // Непрочитанное — в начало буфера.
    const size_t left = filled_ - consumed_;
    std::memmove(data_.data(), data_.data() + consumed_, left);
    filled_ = left;
    consumed_ = 0;

    while (filled_ < data_.size() && !ended_) {
      auto got = source_->Read(data_.data() + filled_, data_.size() - filled_);
      ZORCRATE_RETURN_IF_ERROR(got.status());
      if (got.value() == 0) {
        ended_ = true;
        break;
      }
      filled_ += got.value();
    }

    available_ = whole_words_ ? (filled_ & ~size_t{3}) : filled_;
    return available_ > before;
  }

 private:
  Reader* source_ = nullptr;
  bool whole_words_ = false;
  std::vector<uint8_t> data_;
  size_t filled_ = 0;     // прочитано из источника
  size_t available_ = 0;  // отдано преобразователю
  size_t consumed_ = 0;   // из отданного прочитано им
  bool ended_ = false;
};

const char* StreamName(unsigned index) {
  switch (index) {
    case BCJ2_STREAM_MAIN: return "основной поток BCJ2";
    case BCJ2_STREAM_CALL: return "поток адресов вызовов BCJ2";
    case BCJ2_STREAM_JUMP: return "поток адресов переходов BCJ2";
    default:               return "поток признаков BCJ2";
  }
}

}  // namespace

// --------------------------------------------------------------------------

struct Bcj2Decoder::State {
  CBcj2Dec dec{};
  StreamWindow windows[BCJ2_NUM_STREAMS];
  uint64_t remaining = 0;
};

Bcj2Decoder::Bcj2Decoder(std::unique_ptr<State> state)
    : state_(std::move(state)) {}

Bcj2Decoder::~Bcj2Decoder() = default;

Result<std::unique_ptr<Bcj2Decoder>> Bcj2Decoder::Create(
    Reader* main, Reader* call, Reader* jump, Reader* control,
    uint64_t unpacked_size) {
  Reader* sources[BCJ2_NUM_STREAMS] = {main, call, jump, control};
  for (Reader* source : sources) {
    if (source == nullptr) {
      return Fail(Error::kInvalidArgument, "не хватает потока для BCJ2");
    }
  }

  auto state = std::make_unique<State>();
  state->remaining = unpacked_size;
  Bcj2Dec_Init(&state->dec);

  for (unsigned i = 0; i < BCJ2_NUM_STREAMS; ++i) {
    state->windows[i].Attach(sources[i], BCJ2_IS_32BIT_STREAM(i) != 0);
    state->dec.bufs[i] = state->windows[i].begin();
    state->dec.lims[i] = state->windows[i].end();
  }

  return std::unique_ptr<Bcj2Decoder>(new Bcj2Decoder(std::move(state)));
}

Result<size_t> Bcj2Decoder::Read(void* buffer, size_t size) {
  State* state = state_.get();
  if (state->remaining == 0) return size_t{0};
  if (size > state->remaining) size = static_cast<size_t>(state->remaining);

  auto* out = static_cast<uint8_t*>(buffer);
  state->dec.dest = out;
  state->dec.destLim = out + size;

  while (state->dec.dest != state->dec.destLim) {
    const SRes result = Bcj2Dec_Decode(&state->dec);
    if (result != SZ_OK) {
      return Fail(Error::kDataError, "повреждённые данные BCJ2");
    }

    // Проверять выход нужно раньше состояния: об исчерпании входного
    // потока преобразователь сообщает и тогда, когда выход уже заполнен,
    // и этому сообщению он даёт приоритет. Принять его за обрыв данных —
    // значит не дочитать последние байты как раз на границе порции.
    if (state->dec.dest == state->dec.destLim) break;

    const unsigned waiting = state->dec.state;
    if (waiting >= BCJ2_NUM_STREAMS) {
      // Преобразователю нужно место под выход: отдаём то, что получилось,
      // остальное — следующим вызовом.
      break;
    }

    // Ждёт данных одного из входных потоков.
    state->windows[waiting].Consumed(state->dec.bufs[waiting]);
    auto refilled = state->windows[waiting].Refill();
    ZORCRATE_RETURN_IF_ERROR(refilled.status());
    if (!refilled.value()) {
      return Fail(Error::kUnexpectedEnd,
                  std::string(StreamName(waiting)) +
                      " кончился раньше распакованных данных");
    }
    state->dec.bufs[waiting] = state->windows[waiting].begin();
    state->dec.lims[waiting] = state->windows[waiting].end();
  }

  const size_t produced = static_cast<size_t>(state->dec.dest - out);
  state->remaining -= produced;
  return produced;
}

}  // namespace zorcrate
