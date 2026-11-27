// Чтение архивов RAR поверх исходников RARLAB.
//
// Условие лицензии unRAR, которое обязано присутствовать в исходниках:
//
//   UnRAR source code may be used in any software to handle RAR archives
//   without limitations free of charge, but cannot be used to develop RAR
//   (WinRAR) compatible archiver and to re-create RAR compression
//   algorithm, which is proprietary. Distribution of modified UnRAR source
//   code in separate form or as a part of other software is permitted,
//   provided that full text of this paragraph, starting from "UnRAR source
//   code" words, is included in license, or in documentation if license is
//   not available, and in source code comments of resulting package.

#include "rar_reader.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#include "zorcrate/archive/limits.h"

// На Windows dll.hpp опирается на типы из windows.h, на Unix объявляет их
// сам — но только если платформа уже определена. Её определяет raros.hpp.
#ifdef _WIN32
#include <windows.h>
#endif
#include "raros.hpp"
#include "dll.hpp"

namespace zorcrate::rar {
namespace {

// Виды ссылок и опознание системы. Эти значения входят в состав сведений
// об элементе, но объявлены во внутренних заголовках распаковщика, которые
// тянут за собой весь его обвес. Повторяем их здесь.
constexpr unsigned kRedirUnixSymlink = 1;
constexpr unsigned kRedirWinSymlink = 2;
constexpr unsigned kRedirJunction = 3;
constexpr unsigned kRedirHardLink = 4;
constexpr unsigned kHostUnix = 3;
constexpr unsigned kHostBeOs = 5;

// Подписи: у RAR 1.5-4 она семибайтовая, у RAR 5 — восьмибайтовая.
constexpr uint8_t kSignatureOld[7] = {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00};
constexpr uint8_t kSignatureNew[8] = {0x52, 0x61, 0x72, 0x21, 0x1A, 0x07,
                                      0x01, 0x00};

// Перевод имён из строки wchar_t. Её ширина зависит от платформы: на
// Windows это UTF-16, на Unix — UTF-32, и распаковщик собирается под обе.
std::string WideToUtf8(const wchar_t* text) {
  std::string out;
  if (text == nullptr) return out;

  for (size_t i = 0; text[i] != 0; ++i) {
    uint32_t code = static_cast<uint32_t>(text[i]);

    if constexpr (sizeof(wchar_t) == 2) {
      // Суррогатная пара: два кода подряд дают один символ.
      if (code >= 0xD800 && code <= 0xDBFF && text[i + 1] != 0) {
        const uint32_t low = static_cast<uint32_t>(text[i + 1]);
        if (low >= 0xDC00 && low <= 0xDFFF) {
          code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
          ++i;
        }
      }
    }
    if (code > 0x10FFFF || (code >= 0xD800 && code <= 0xDFFF)) code = 0xFFFD;

    if (code < 0x80) {
      out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (code >> 6)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (code >> 12)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (code >> 18)));
      out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
  }
  return out;
}

std::vector<wchar_t> Utf8ToWide(const std::string& text) {
  std::vector<wchar_t> out;
  size_t i = 0;
  while (i < text.size()) {
    const auto first = static_cast<uint8_t>(text[i]);
    uint32_t code = first;
    size_t extra = 0;

    if (first >= 0xF0) { code = first & 0x07u; extra = 3; }
    else if (first >= 0xE0) { code = first & 0x0Fu; extra = 2; }
    else if (first >= 0xC0) { code = first & 0x1Fu; extra = 1; }

    if (i + extra >= text.size()) break;
    for (size_t k = 1; k <= extra; ++k) {
      code = (code << 6) | (static_cast<uint8_t>(text[i + k]) & 0x3Fu);
    }
    i += extra + 1;

    if constexpr (sizeof(wchar_t) == 2) {
      if (code >= 0x10000) {
        code -= 0x10000;
        out.push_back(static_cast<wchar_t>(0xD800 + (code >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00 + (code & 0x3FF)));
        continue;
      }
    }
    out.push_back(static_cast<wchar_t>(code));
  }
  out.push_back(0);
  return out;
}

Timestamp FromFileTime(uint32_t low, uint32_t high) {
  constexpr int64_t kTicksPerSecond = 10'000'000;
  constexpr int64_t kSecondsTo1970 = 11'644'473'600;

  const uint64_t ticks =
      (static_cast<uint64_t>(high) << 32) | static_cast<uint64_t>(low);
  Timestamp stamp;
  stamp.unix_seconds =
      static_cast<int64_t>(ticks / kTicksPerSecond) - kSecondsTo1970;
  stamp.nanoseconds = static_cast<uint32_t>((ticks % kTicksPerSecond) * 100);
  stamp.precision = Timestamp::Precision::kNanosecond;
  return stamp;
}

Status FromRarCode(int code, const std::string& what) {
  switch (code) {
    case ERAR_SUCCESS:
      return Status::Ok();
    case ERAR_NO_MEMORY:
      return Fail(Error::kNoMemory, "не хватило памяти: " + what);
    case ERAR_BAD_DATA:
      return Fail(Error::kDataError, "повреждённые данные: " + what);
    case ERAR_BAD_ARCHIVE:
      return Fail(Error::kBadFormat, "повреждённый архив RAR: " + what);
    case ERAR_UNKNOWN_FORMAT:
      return Fail(Error::kNotArchive, "неизвестная разновидность RAR");
    case ERAR_EOPEN:
      return Fail(Error::kIoOpen, "не удалось открыть: " + what);
    case ERAR_EREAD:
      return Fail(Error::kIoRead, "не удалось прочитать: " + what);
    case ERAR_EWRITE:
      return Fail(Error::kIoWrite, "не удалось записать: " + what);
    case ERAR_MISSING_PASSWORD:
      return Fail(Error::kPasswordRequired, "элемент зашифрован, нужен пароль");
    case ERAR_BAD_PASSWORD:
      return Fail(Error::kWrongPassword, "пароль не подошёл");
    case ERAR_EREFERENCE:
      return Fail(Error::kUnsupported,
                  "элемент ссылается на файл из другого тома");
    case ERAR_LARGE_DICT:
      return Fail(Error::kLimitExceeded,
                  "архиву нужен словарь больше допустимого");
    default:
      return Fail(Error::kDataError,
                  what + ": ошибка распаковщика RAR " + std::to_string(code));
  }
}

std::string MethodName(unsigned method, unsigned version) {
  // В RAR 4 метод записан буквой: '0' — без сжатия, дальше по возрастанию.
  if (method == 0x30) return "Store";
  if (version >= 70) return "RAR7";
  if (version >= 50) return "RAR5";
  if (version >= 29) return "RAR3";
  if (version >= 20) return "RAR2";
  return "RAR";
}

// --------------------------------------------------------------------------
// Приём распакованных данных
// --------------------------------------------------------------------------

// Распаковщик RARLAB отдаёт данные обратным вызовом, а не потоком, поэтому
// направление управления здесь обратное обычному: не мы читаем, а нам
// приносят.
struct CallbackState {
  Writer* writer = nullptr;
  ExtractSink* sink = nullptr;
  Status write_status = Status::Ok();

  uint64_t* done = nullptr;
  uint64_t total = 0;
  bool cancelled = false;

  PasswordProvider* password = nullptr;
  std::string password_value;
  bool password_known = false;
  bool password_refused = false;
  std::string current_entry;
};

int CALLBACK ProcessCallback(UINT message, LPARAM user_data, LPARAM p1,
                             LPARAM p2) {
  auto* state = reinterpret_cast<CallbackState*>(user_data);
  if (state == nullptr) return -1;

  switch (message) {
    case UCM_PROCESSDATA: {
      const auto* data = reinterpret_cast<const uint8_t*>(p1);
      const size_t size = static_cast<size_t>(p2);

      if (state->writer != nullptr) {
        state->write_status = state->writer->Write(data, size);
        if (!state->write_status.ok()) return -1;
      }
      if (state->done != nullptr) {
        *state->done += size;
        if (state->sink != nullptr &&
            !state->sink->ReportProgress(*state->done, state->total)) {
          state->cancelled = true;
          return -1;
        }
      }
      return 1;
    }

    case UCM_NEEDPASSWORD:
    case UCM_NEEDPASSWORDW: {
      if (state->password_refused) return -1;

      if (!state->password_known) {
        if (state->password == nullptr) return -1;
        auto got = state->password->RequestPassword(state->current_entry);
        if (!got.ok() || got.value().empty()) {
          state->password_refused = true;
          return -1;
        }
        state->password_value = got.value();
        state->password_known = true;
      }

      if (message == UCM_NEEDPASSWORDW) {
        auto wide = Utf8ToWide(state->password_value);
        auto* out = reinterpret_cast<wchar_t*>(p1);
        const size_t room = static_cast<size_t>(p2);
        if (out == nullptr || room == 0) return -1;
        const size_t length = wide.size() < room ? wide.size() : room - 1;
        std::memcpy(out, wide.data(), length * sizeof(wchar_t));
        out[length == 0 ? 0 : length - 1] = 0;
        if (length > 0) out[length - 1] = 0;
      } else {
        auto* out = reinterpret_cast<char*>(p1);
        const size_t room = static_cast<size_t>(p2);
        if (out == nullptr || room == 0) return -1;
        const size_t length = state->password_value.size() < room - 1
                                  ? state->password_value.size()
                                  : room - 1;
        std::memcpy(out, state->password_value.data(), length);
        out[length] = 0;
      }
      return 1;
    }

    case UCM_CHANGEVOLUME:
    case UCM_CHANGEVOLUMEW:
      // Запрос следующего тома. Пока многотомные архивы не поддержаны:
      // молча подставить не тот том хуже, чем честно остановиться.
      if (p2 == RAR_VOL_ASK) return -1;
      return 1;

    default:
      return 0;
  }
}

// --------------------------------------------------------------------------
// Читатель архива
// --------------------------------------------------------------------------

class RarReader : public ArchiveReader {
 public:
  RarReader(std::string path, const OpenOptions& options)
      : path_(std::move(path)), options_(options) {}

  Status Load();

  const ArchiveInfo& info() const override { return info_; }
  size_t EntryCount() const override { return entries_.size(); }
  const Entry& EntryAt(size_t index) const override { return entries_[index]; }

  Status Extract(const std::vector<size_t>& indices,
                 ExtractSink* sink) override;

  Result<std::string> ReadLinkTarget(size_t index) override {
    if (index >= entries_.size()) {
      return Fail(Error::kInvalidArgument, "номер элемента за пределами архива");
    }
    return entries_[index].link_target;
  }

 private:
  // Открытый архив, закрывающийся сам: выходов из распаковки много.
  class Handle {
   public:
    explicit Handle(HANDLE handle) : handle_(handle) {}
    ~Handle() { if (handle_ != nullptr) RARCloseArchive(handle_); }

    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    HANDLE get() const { return handle_; }

   private:
    HANDLE handle_;
  };

  std::string path_;
  OpenOptions options_;
  ArchiveInfo info_;
  std::vector<Entry> entries_;
};

Status RarReader::Load() {
  auto wide_path = Utf8ToWide(path_);

  CallbackState state;
  state.password = options_.password;

  RAROpenArchiveDataEx open = {};
  open.ArcNameW = wide_path.data();
  open.OpenMode = RAR_OM_LIST;
  open.Callback = ProcessCallback;
  open.UserData = reinterpret_cast<LPARAM>(&state);

  Handle archive(RAROpenArchiveEx(&open));
  if (open.OpenResult != ERAR_SUCCESS || archive.get() == nullptr) {
    return FromRarCode(static_cast<int>(open.OpenResult), "открытие архива");
  }

  info_.format_name = "rar";
  info_.solid = (open.Flags & ROADF_SOLID) != 0;
  info_.multivolume = (open.Flags & ROADF_VOLUME) != 0;
  info_.encrypted_names = (open.Flags & ROADF_ENCHEADERS) != 0;

  if (info_.multivolume) {
    return Fail(Error::kUnsupported,
                "многотомные архивы RAR пока не поддержаны");
  }

  // Буфер для цели ссылки: распаковщик заполняет его, если элемент —
  // ссылка. Без заданного буфера он эти сведения просто не отдаёт.
  std::vector<wchar_t> redirect(4096);

  for (;;) {
    RARHeaderDataEx header = {};
    header.RedirName = redirect.data();
    header.RedirNameSize = static_cast<unsigned int>(redirect.size());

    const int code = RARReadHeaderEx(archive.get(), &header);
    if (code == ERAR_END_ARCHIVE) break;
    if (code != ERAR_SUCCESS) return FromRarCode(code, "чтение оглавления");

    if (entries_.size() >= options_.limits.max_entries) {
      return Fail(Error::kLimitExceeded, "слишком много элементов в архиве");
    }

    Entry entry;
    entry.path = WideToUtf8(header.FileNameW);
    // Разделитель внутри архива — косая черта, RAR хранит обратную.
    std::replace(entry.path.begin(), entry.path.end(), '\\', '/');

    entry.size = (static_cast<uint64_t>(header.UnpSizeHigh) << 32) |
                 header.UnpSize;
    entry.packed_size = (static_cast<uint64_t>(header.PackSizeHigh) << 32) |
                        header.PackSize;
    entry.encrypted = (header.Flags & RHDF_ENCRYPTED) != 0;
    entry.method = MethodName(header.Method, header.UnpVer);

    if (header.HashType == RAR_HASH_CRC32) {
      entry.crc32 = header.FileCRC;
    }

    if ((header.Flags & RHDF_DIRECTORY) != 0) {
      entry.kind = EntryKind::kDirectory;
    }

    switch (header.RedirType) {
      case kRedirUnixSymlink:
      case kRedirWinSymlink:
      case kRedirJunction:
        entry.kind = EntryKind::kSymlink;
        entry.link_target = WideToUtf8(header.RedirName);
        break;
      case kRedirHardLink:
        entry.kind = EntryKind::kHardLink;
        entry.link_target = WideToUtf8(header.RedirName);
        break;
      default:
        break;
    }

    if (header.MtimeLow != 0 || header.MtimeHigh != 0) {
      entry.modified = FromFileTime(header.MtimeLow, header.MtimeHigh);
    }
    if (header.CtimeLow != 0 || header.CtimeHigh != 0) {
      entry.created = FromFileTime(header.CtimeLow, header.CtimeHigh);
    }
    if (header.AtimeLow != 0 || header.AtimeHigh != 0) {
      entry.accessed = FromFileTime(header.AtimeLow, header.AtimeHigh);
    }

    // Что означают биты атрибутов, зависит от системы, где создавался
    // архив: в Unix это права, в Windows — атрибуты файла.
    if (header.HostOS == kHostUnix || header.HostOS == kHostBeOs) {
      entry.unix_mode = header.FileAttr;
    } else {
      entry.windows_attributes = header.FileAttr;
    }

    entries_.push_back(std::move(entry));

    const int skip = RARProcessFile(archive.get(), RAR_SKIP, nullptr, nullptr);
    if (skip != ERAR_SUCCESS) return FromRarCode(skip, "перебор оглавления");
  }

  return Status::Ok();
}

Status RarReader::Extract(const std::vector<size_t>& indices,
                          ExtractSink* sink) {
  if (sink == nullptr) return Fail(Error::kInvalidArgument, "нет приёмника");

  std::vector<size_t> targets = indices.empty() ? AllIndices() : indices;
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());

  uint64_t total = 0;
  for (size_t index : targets) {
    if (index >= entries_.size()) {
      return Fail(Error::kInvalidArgument, "номер элемента за пределами архива");
    }
    total += entries_[index].size;
  }

  LimitTracker tracker(options_.limits);
  ZORCRATE_RETURN_IF_ERROR(tracker.AddUnpacked(total));

  auto wide_path = Utf8ToWide(path_);

  CallbackState state;
  state.sink = sink;
  state.total = total;
  state.password = options_.password;

  RAROpenArchiveDataEx open = {};
  open.ArcNameW = wide_path.data();
  open.OpenMode = RAR_OM_EXTRACT;
  open.Callback = ProcessCallback;
  open.UserData = reinterpret_cast<LPARAM>(&state);

  Handle archive(RAROpenArchiveEx(&open));
  if (open.OpenResult != ERAR_SUCCESS || archive.get() == nullptr) {
    return FromRarCode(static_cast<int>(open.OpenResult), "открытие архива");
  }

  // Архив приходится перебирать подряд: в сплошном архиве данные файла
  // зависят от предыдущих, и распаковщик сам следит за этим при пропуске.
  uint64_t done = 0;
  size_t next = 0;
  std::vector<wchar_t> redirect(4096);

  for (size_t index = 0; index < entries_.size(); ++index) {
    RARHeaderDataEx header = {};
    header.RedirName = redirect.data();
    header.RedirNameSize = static_cast<unsigned int>(redirect.size());

    const int code = RARReadHeaderEx(archive.get(), &header);
    if (code == ERAR_END_ARCHIVE) break;
    if (code != ERAR_SUCCESS) return FromRarCode(code, "чтение оглавления");

    const bool needed = next < targets.size() && targets[next] == index;
    if (!needed) {
      const int skip = RARProcessFile(archive.get(), RAR_SKIP, nullptr, nullptr);
      if (skip != ERAR_SUCCESS) return FromRarCode(skip, "пропуск элемента");
      continue;
    }
    ++next;

    const Entry& entry = entries_[index];
    auto target = sink->BeginEntry(index, entry);
    ZORCRATE_RETURN_IF_ERROR(target.status());

    state.writer = target.value();
    state.write_status = Status::Ok();
    state.done = &done;
    state.current_entry = entry.path;

    // RAR_TEST распаковывает, ничего не создавая на диске: данные приходят
    // обратным вызовом, а запись — наше дело.
    const int processed =
        RARProcessFile(archive.get(), RAR_TEST, nullptr, nullptr);

    Status result = Status::Ok();
    if (state.cancelled) {
      result = Fail(Error::kCancelled, "операцию прервал пользователь");
    } else if (!state.write_status.ok()) {
      result = state.write_status;
    } else if (processed != ERAR_SUCCESS) {
      result = FromRarCode(processed, entry.path);
    }

    state.writer = nullptr;
    ZORCRATE_RETURN_IF_ERROR(sink->EndEntry(index, entry, result));
    ZORCRATE_RETURN_IF_ERROR(result);

    if (next >= targets.size()) break;
  }

  return Status::Ok();
}

}  // namespace

// --------------------------------------------------------------------------

bool LooksLikeRar(const uint8_t* data, size_t size) {
  if (size >= sizeof(kSignatureNew) &&
      std::memcmp(data, kSignatureNew, sizeof(kSignatureNew)) == 0) {
    return true;
  }
  return size >= sizeof(kSignatureOld) &&
         std::memcmp(data, kSignatureOld, sizeof(kSignatureOld)) == 0;
}

Result<ArchiveReaderPtr> Open(const std::string& path,
                              const OpenOptions& options) {
  auto reader = std::make_unique<RarReader>(path, options);
  ZORCRATE_RETURN_IF_ERROR(reader->Load());
  return ArchiveReaderPtr(std::move(reader));
}

}  // namespace zorcrate::rar
