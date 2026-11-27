#include "reader.h"

namespace zorcrate {
namespace {

// Приёмник для проверки целостности: данные считаются и выбрасываются,
// наружу передаётся только ход выполнения.
class TestSink : public ExtractSink {
 public:
  explicit TestSink(ExtractSink* progress) : progress_(progress) {}

  Result<Writer*> BeginEntry(size_t index, const Entry& entry) override {
    if (progress_) {
      // Приёмнику сообщаем о начале, но поток берём свой: проверка не должна
      // ничего записывать, даже если внешний приёмник это предлагает.
      Result<Writer*> ignored = progress_->BeginEntry(index, entry);
      if (!ignored.ok()) return ignored.status();
    }
    return static_cast<Writer*>(&null_writer_);
  }

  Status EndEntry(size_t index, const Entry& entry,
                  const Status& result) override {
    if (progress_) return progress_->EndEntry(index, entry, result);
    return Status::Ok();
  }

  bool ReportProgress(uint64_t done, uint64_t total) override {
    return progress_ ? progress_->ReportProgress(done, total) : true;
  }

 private:
  ExtractSink* progress_;
  NullWriter null_writer_;
};

// Приёмник для распаковки одного элемента в заданный поток.
class SingleSink : public ExtractSink {
 public:
  SingleSink(size_t index, Writer* out) : index_(index), out_(out) {}

  Result<Writer*> BeginEntry(size_t index, const Entry&) override {
    // Солид-блок заставит распаковать и предшествующие элементы; их данные
    // нам не нужны, поэтому возвращаем nullptr — формат их пропустит.
    return index == index_ ? out_ : nullptr;
  }

  Status EndEntry(size_t index, const Entry&, const Status& result) override {
    if (index == index_) finished_ = result;
    return Status::Ok();
  }

  const Status& finished() const { return finished_; }

 private:
  size_t index_;
  Writer* out_;
  Status finished_;
};

}  // namespace

Status ArchiveReader::Test(const std::vector<size_t>& indices,
                           ExtractSink* progress_only) {
  TestSink sink(progress_only);
  return Extract(indices, &sink);
}

Status ArchiveReader::ExtractOne(size_t index, Writer* out) {
  if (index >= EntryCount()) {
    return Fail(Error::kInvalidArgument,
                "элемент " + std::to_string(index) + " вне архива из " +
                    std::to_string(EntryCount()) + " элементов");
  }
  if (out == nullptr) return Fail(Error::kInvalidArgument, "поток не задан");

  SingleSink sink(index, out);
  ZORCRATE_RETURN_IF_ERROR(Extract({index}, &sink));
  return sink.finished();
}

uint64_t ArchiveReader::TotalUnpackedSize(
    const std::vector<size_t>& indices) const {
  uint64_t total = 0;
  const size_t count = EntryCount();

  if (indices.empty()) {
    for (size_t i = 0; i < count; ++i) total += EntryAt(i).size;
    return total;
  }

  for (const size_t index : indices) {
    if (index < count) total += EntryAt(index).size;
  }
  return total;
}

Result<std::string> ArchiveReader::ReadLinkTarget(size_t index) {
  if (index >= EntryCount()) {
    return Fail(Error::kInvalidArgument,
                "элемент " + std::to_string(index) + " вне архива");
  }
  // По умолчанию считаем, что цель уже прочитана вместе с метаданными —
  // так устроен tar. Форматы, хранящие её в содержимом, переопределяют.
  return EntryAt(index).link_target;
}

std::vector<size_t> ArchiveReader::AllIndices() const {
  std::vector<size_t> all(EntryCount());
  for (size_t i = 0; i < all.size(); ++i) all[i] = i;
  return all;
}

}  // namespace zorcrate
