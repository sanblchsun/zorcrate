#include "file_stream.h"

#include <algorithm>
#include <cerrno>
#include <cstring>

#if defined(_WIN32)
#include <io.h>
#define ZORCRATE_FSEEK _fseeki64
#define ZORCRATE_FTELL _ftelli64
#else
#define ZORCRATE_FSEEK fseeko
#define ZORCRATE_FTELL ftello
#endif

namespace zorcrate {
namespace {

std::string ErrnoText() { return std::strerror(errno); }

class StdioReader : public SeekableReader {
 public:
  StdioReader(std::FILE* file, uint64_t size) : file_(file), size_(size) {}

  ~StdioReader() override {
    if (file_ != nullptr) std::fclose(file_);
  }

  Result<size_t> Read(void* buffer, size_t size) override {
    if (size == 0) return size_t{0};
    const size_t got = std::fread(buffer, 1, size, file_);
    if (got == 0 && std::ferror(file_) != 0) {
      return Fail(Error::kIoRead, "чтение файла: " + ErrnoText());
    }
    position_ += got;
    return got;
  }

  Status Seek(uint64_t position) override {
    if (ZORCRATE_FSEEK(file_, static_cast<int64_t>(position), SEEK_SET) != 0) {
      return Fail(Error::kIoSeek, "перемещение по файлу: " + ErrnoText());
    }
    position_ = position;
    return Status::Ok();
  }

  uint64_t Position() const override { return position_; }
  uint64_t Size() const override { return size_; }

 private:
  std::FILE* file_;
  uint64_t size_;
  uint64_t position_ = 0;
};

class StdioWriter : public SeekableWriter {
 public:
  explicit StdioWriter(std::FILE* file) : file_(file) {}

  ~StdioWriter() override {
    if (file_ != nullptr) std::fclose(file_);
  }

  Status Write(const void* buffer, size_t size) override {
    if (size == 0) return Status::Ok();
    const size_t written = std::fwrite(buffer, 1, size, file_);
    if (written != size) {
      return Fail(Error::kIoWrite, "запись файла: " + ErrnoText());
    }
    position_ += size;
    return Status::Ok();
  }

  Status Seek(uint64_t position) override {
    if (ZORCRATE_FSEEK(file_, static_cast<int64_t>(position), SEEK_SET) != 0) {
      return Fail(Error::kIoSeek, "перемещение по файлу: " + ErrnoText());
    }
    position_ = position;
    return Status::Ok();
  }

  uint64_t Position() const override { return position_; }

  Status Flush() override {
    if (std::fflush(file_) != 0) {
      return Fail(Error::kIoWrite, "сброс буфера: " + ErrnoText());
    }
    return Status::Ok();
  }

 private:
  std::FILE* file_;
  uint64_t position_ = 0;
};

}  // namespace

Result<SeekableReaderPtr> OpenStdioFileReader(const std::string& path) {
  std::FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) {
    return Fail(Error::kIoOpen, path + ": " + ErrnoText());
  }

  if (ZORCRATE_FSEEK(file, 0, SEEK_END) != 0) {
    std::fclose(file);
    return Fail(Error::kIoSeek, path + ": не удалось определить размер");
  }
  const int64_t size = ZORCRATE_FTELL(file);
  if (size < 0) {
    std::fclose(file);
    return Fail(Error::kIoSeek, path + ": не удалось определить размер");
  }
  std::rewind(file);

  return SeekableReaderPtr(
      new StdioReader(file, static_cast<uint64_t>(size)));
}

Result<WriterPtr> CreateStdioFileWriter(const std::string& path) {
  std::FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) {
    return Fail(Error::kIoOpen, path + ": " + ErrnoText());
  }
  return WriterPtr(new StdioWriter(file));
}

Result<SeekableWriterPtr> CreateStdioSeekableWriter(const std::string& path) {
  // Режим с чтением нужен, чтобы перезапись заголовка не обрезала файл.
  std::FILE* file = std::fopen(path.c_str(), "w+b");
  if (file == nullptr) {
    return Fail(Error::kIoOpen, path + ": " + ErrnoText());
  }
  return SeekableWriterPtr(new StdioWriter(file));
}

}  // namespace zorcrate
