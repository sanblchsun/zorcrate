// main.cpp — консольный интерфейс Zor.
//
//   zor l <архив>                  показать содержимое
//   zor x <архив> [-o каталог]     распаковать
//   zor t <архив>                  проверить целостность
//   zor a <архив> <путь...>        создать архив (zip или 7z по расширению)
//   zor i <архив>                  сведения об архиве
//   zor assoc [on|off] [.zip ...]  связать форматы архивов с Zor
//   zor menu [on|off]              команды Zor в меню Проводника

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <string>
#include <vector>

#include "platform/win/assoc.h"
#include "zor_version.h"
#include "platform/win/console.h"
#include "platform/win/disk_sink.h"
#include "platform/win/fs.h"
#include "shell/registration.h"
#include "zor/archive/dos_time.h"
#include "zor/archive/reader.h"
#include "zor/format/cab/cab_reader.h"
#include "zor/format/iso/iso_reader.h"
#include "zor/format/packed/packed_reader.h"
#ifdef ZOR_HAVE_UNRAR
#include "zor/format/rar/rar_reader.h"
#endif
#include "zor/format/sevenzip/sevenzip_reader.h"
#include "zor/format/sevenzip/sevenzip_writer.h"
#include "zor/format/tar/tar_reader.h"
#include "zor/codec/deflate.h"
#include "zor/format/tar/tar_writer.h"
#include "zor/format/zip/zip_reader.h"
#include "zor/format/zip/zip_writer.h"

namespace {

constexpr const wchar_t* kVersion = zor::kZorVersionWide;

// --------------------------------------------------------------------------
// Разбор командной строки
// --------------------------------------------------------------------------

struct Options {
  std::wstring command;
  std::wstring archive;
  std::vector<std::wstring> inputs;

  std::wstring output_directory;
  int level = 6;
  zor::Charset charset = zor::Charset::kCp437;
  zor::win::OverwritePolicy overwrite = zor::win::OverwritePolicy::kAsk;
  bool flatten = false;
  bool tolerate_errors = false;
  bool quiet = false;

  std::wstring password;
  bool ask_password = false;
  int aes_bits = 256;
};

// --------------------------------------------------------------------------
// Форматирование для вывода
// --------------------------------------------------------------------------

std::wstring FormatSize(uint64_t bytes) {
  // Размеры показываются в единицах, привычных человеку: в списке файлов
  // важнее сопоставимость, чем точное число байт.
  if (bytes < 1024) return std::to_wstring(bytes) + L" Б";

  const wchar_t* const units[] = {L"КБ", L"МБ", L"ГБ", L"ТБ", L"ПБ"};
  double value = static_cast<double>(bytes) / 1024.0;
  size_t unit = 0;
  while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
    value /= 1024.0;
    ++unit;
  }

  // Одна цифра после запятой для малых значений, иначе целое.
  wchar_t buffer[32];
  if (value < 10.0) {
    swprintf(buffer, 32, L"%.1f %ls", value, units[unit]);
  } else {
    swprintf(buffer, 32, L"%.0f %ls", value, units[unit]);
  }
  return buffer;
}

std::wstring FormatTimestamp(const zor::Timestamp& stamp) {
  // Время переводится в разобранный вид тем же способом, что и при чтении
  // архива, чтобы показанное значение совпадало с записанным.
  uint16_t dos_date = 0;
  uint16_t dos_time = 0;
  zor::TimestampToDosTime(stamp, &dos_date, &dos_time);

  const unsigned day = dos_date & 0x1F;
  const unsigned month = (dos_date >> 5) & 0x0F;
  const unsigned year = 1980 + ((dos_date >> 9) & 0x7F);
  const unsigned second = (dos_time & 0x1F) * 2;
  const unsigned minute = (dos_time >> 5) & 0x3F;
  const unsigned hour = (dos_time >> 11) & 0x1F;

  wchar_t buffer[32];
  swprintf(buffer, 32, L"%04u-%02u-%02u %02u:%02u:%02u", year, month, day,
           hour, minute, second);
  return buffer;
}

std::wstring Pad(const std::wstring& text, size_t width, bool right = false) {
  if (text.size() >= width) return text;
  const std::wstring filler(width - text.size(), L' ');
  return right ? filler + text : text + filler;
}

// Источник пароля для чтения зашифрованных архивов.
//
// Пароль спрашивается при первой надобности и запоминается: в архиве из
// тысячи зашифрованных файлов спрашивать на каждый недопустимо.
class CliPasswordProvider : public zor::PasswordProvider {
 public:
  CliPasswordProvider(std::wstring known, bool ask)
      : known_(std::move(known)), ask_(ask) {}

  zor::Result<std::string> RequestPassword(const std::string& entry) override {
    if (!resolved_.empty()) return resolved_;

    if (!known_.empty()) {
      resolved_ = zor::win::WideToUtf8(known_);
      return resolved_;
    }

    if (!ask_) {
      return zor::Fail(zor::Error::kPasswordRequired,
                       "элемент \"" + entry + "\" зашифрован; укажите пароль "
                       "параметром -p");
    }

    std::wstring typed;
    if (!zor::Console::ReadPassword(L"Пароль: ", &typed) || typed.empty()) {
      return zor::Fail(zor::Error::kPasswordRequired, "пароль не введён");
    }
    resolved_ = zor::win::WideToUtf8(typed);
    return resolved_;
  }

 private:
  std::wstring known_;
  bool ask_;
  std::string resolved_;
};

// --------------------------------------------------------------------------
// Открытие архива
// --------------------------------------------------------------------------

// Определяет формат по началу данных и открывает архив.
//
// Опознание по расширению ненадёжно: архив могли переименовать, а у
// самораспаковывающегося в начале лежит программа. Поэтому смотрим на
// содержимое, а ZIP пробуем и последним — его признак находится в конце
// файла.
zor::Result<zor::ArchiveReaderPtr> OpenArchive(zor::SeekableReader* source,
                                              const Options& options,
                                              zor::PasswordProvider* password) {
  zor::OpenOptions common;
  common.tolerate_errors = options.tolerate_errors;
  common.password = password;

  zor::zip::ZipOpenOptions zip_options;
  zip_options.common = common;
  zip_options.fallback_charset = options.charset;

  uint8_t probe[1024] = {};
  size_t probe_size = 0;
  {
    auto got = source->Read(probe, sizeof(probe));
    if (got.ok()) probe_size = got.value();
    ZOR_UNUSED_OK(source->Seek(0));
  }

  // gz и bz2 опознаются первыми: их признак однозначен, а внутри может
  // оказаться tar, который читатель покажет сам.
  zor::packed::Method packed_method = zor::packed::Method::kGzip;
  if (zor::packed::LooksLikePacked(probe, probe_size, &packed_method)) {
    zor::packed::PackedOpenOptions packed_options;
    packed_options.common = common;
    packed_options.archive_name =
        zor::win::WideToUtf8(zor::win::FileName(options.archive));
    return zor::packed::Open(source, packed_method, packed_options);
  }
  if (zor::cab::LooksLikeCab(probe, probe_size)) {
    return zor::cab::Open(source, common);
  }
  // Признак образа ISO лежит за 32 КБ от начала, поэтому он проверяется
  // чтением с перемещением, а не по первым байтам.
  if (zor::iso::LooksLikeIso(source)) {
    return zor::iso::Open(source, common);
  }
#ifdef ZOR_HAVE_UNRAR
  if (zor::rar::LooksLikeRar(probe, probe_size)) {
    // RAR открывается по пути, а не по потоку: распаковщик RARLAB работает
    // с файлом сам, и подменить это нашими потоками нельзя.
    return zor::rar::Open(zor::win::WideToUtf8(options.archive), common);
  }
#endif
  if (zor::sevenzip::LooksLikeSevenZip(probe, probe_size)) {
    return zor::sevenzip::Open(source, common);
  }
  if (zor::zip::LooksLikeZip(probe, probe_size)) {
    return zor::zip::Open(source, zip_options);
  }
  if (zor::tar::LooksLikeTar(probe, probe_size)) {
    return zor::tar::Open(source, common);
  }
  return zor::zip::Open(source, zip_options);
}

// --------------------------------------------------------------------------
// Команды
// --------------------------------------------------------------------------

// Сравнение расширения без учёта регистра: «архив.7Z» — тоже 7z.
bool EndsWithIgnoringCase(const std::wstring& text,
                          const std::wstring& suffix) {
  if (text.size() < suffix.size()) return false;
  const size_t offset = text.size() - suffix.size();
  for (size_t i = 0; i < suffix.size(); ++i) {
    wchar_t a = text[offset + i];
    wchar_t b = suffix[i];
    if (a >= L'A' && a <= L'Z') a = static_cast<wchar_t>(a - L'A' + L'a');
    if (b >= L'A' && b <= L'Z') b = static_cast<wchar_t>(b - L'A' + L'a');
    if (a != b) return false;
  }
  return true;
}

void PrintUsage() {
  auto& out = zor::Console::Out();
  out.Line(L"Zor " + std::wstring(kVersion) + L" — архиватор для Windows");
  out.Line();
  out.Line(L"  zor l <архив>                  показать содержимое");
  out.Line(L"  zor x <архив> [-o каталог]     распаковать");
  out.Line(L"  zor t <архив>                  проверить целостность");
  out.Line(L"  zor a <архив> <путь...>        создать: zip, 7z, tar, tar.gz");
  out.Line(L"  zor i <архив>                  сведения об архиве");
  out.Line(L"  zor assoc [on|off] [.zip ...]  связать форматы с Zor");
  out.Line(L"  zor menu [on|off]              команды в меню Проводника");
  out.Line();
  out.Line(L"Параметры:");
  out.Line(L"  -o <каталог>      куда распаковывать (по умолчанию текущий)");
  out.Line(L"  -l <0-9>          уровень сжатия, 0 — без сжатия");
  out.Line(L"  --charset <имя>   кодировка имён в старых архивах:");
  out.Line(L"                    cp437 (по умолчанию), cp866, cp1251,");
  out.Line(L"                    cp850, cp852, utf8");
  out.Line(L"  --overwrite       перезаписывать существующие файлы");
  out.Line(L"  --skip            пропускать существующие файлы");
  out.Line(L"  --rename          распаковывать под новым именем");
  out.Line(L"  --flatten         без подкаталогов");
  out.Line(L"  -p [пароль]       пароль; без значения будет запрошен");
  out.Line(L"                    скрытым вводом — так он не попадёт");
  out.Line(L"                    в список процессов и журнал команд");
  out.Line(L"  --aes 128|192|256 стойкость шифрования при создании");
  out.Line(L"  --tolerate        читать повреждённый архив, насколько можно");
  out.Line(L"  -q                меньше сообщений");
  out.Line();
  out.Line(L"Создаются zip, 7z, tar и tar.gz — формат по расширению имени;");
  out.Line(L"с другим расширением программа откажется, а не создаст zip.");
  out.Line(L"Читаются также rar, iso, cab, gz, bz2 и tar.bz2.");
}

int CommandList(zor::ArchiveReader* archive, const Options& options) {
  auto& out = zor::Console::Out();

  // Название метода при шифровании длиннее обычного («Deflate + AES-256»),
  // поэтому колонка расширена: иначе имя файла прилипает к методу.
  constexpr size_t kMethodWidth = 18;

  out.Line(Pad(L"РАЗМЕР", 10, true) + L"  " + Pad(L"СЖАТО", 10, true) +
           L"  " + Pad(L"ИЗМЕНЁН", 19) + L"  " + Pad(L"МЕТОД", kMethodWidth) +
           L"ИМЯ");
  out.Line(std::wstring(86, L'-'));

  uint64_t total_size = 0;
  uint64_t total_packed = 0;
  size_t directories = 0;

  for (size_t i = 0; i < archive->EntryCount(); ++i) {
    const zor::Entry& entry = archive->EntryAt(i);
    total_size += entry.size;
    total_packed += entry.packed_size;
    if (entry.is_dir()) ++directories;

    const std::wstring name = zor::win::Utf8ToWide(entry.path);
    const std::wstring size =
        entry.is_dir() ? L"<кат>" : FormatSize(entry.size);
    const std::wstring packed =
        entry.is_dir() ? L"" : FormatSize(entry.packed_size);
    const std::wstring when =
        entry.modified ? FormatTimestamp(*entry.modified) : L"—";
    const std::wstring method = zor::win::Utf8ToWide(entry.method);

    std::wstring line = Pad(size, 10, true) + L"  " + Pad(packed, 10, true) +
                        L"  " + Pad(when, 19) + L"  " +
                        Pad(method, kMethodWidth) + name;
    if (entry.encrypted) line += L"  [зашифрован]";
    if (entry.kind == zor::EntryKind::kSymlink) {
      // Цель ссылки в zip лежит в содержимом элемента, поэтому читается
      // отдельно и только когда её показывают.
      const std::string target = archive->ReadLinkTarget(i).value_or("");
      line += target.empty() ? L"  -> (ссылка)"
                             : L"  -> " + zor::win::Utf8ToWide(target);
    }
    out.Line(line);
  }

  out.Line(std::wstring(86, L'-'));

  const size_t files = archive->EntryCount() - directories;
  std::wstring summary = L"файлов: " + std::to_wstring(files);
  if (directories != 0) {
    summary += L", каталогов: " + std::to_wstring(directories);
  }
  summary += L", размер: " + FormatSize(total_size);
  if (total_packed != 0 && total_packed < total_size) {
    const unsigned percent = static_cast<unsigned>(
        100 - (total_packed * 100 / (total_size != 0 ? total_size : 1)));
    summary += L", сжато до " + FormatSize(total_packed) + L" (" +
               std::to_wstring(percent) + L"%)";
  }
  out.Line(summary);

  if (!options.quiet) {
    for (const std::string& warning : archive->info().warnings) {
      zor::Console::Err().Line(L"предупреждение: " +
                               zor::win::Utf8ToWide(warning));
    }
  }
  return 0;
}

int CommandInfo(zor::ArchiveReader* archive) {
  auto& out = zor::Console::Out();
  const zor::ArchiveInfo& info = archive->info();

  out.Line(L"Формат:     " + zor::win::Utf8ToWide(info.format_name));
  out.Line(L"Элементов:  " + std::to_wstring(archive->EntryCount()));

  uint64_t size = 0;
  uint64_t packed = 0;
  size_t encrypted = 0;
  for (size_t i = 0; i < archive->EntryCount(); ++i) {
    const zor::Entry& entry = archive->EntryAt(i);
    size += entry.size;
    packed += entry.packed_size;
    if (entry.encrypted) ++encrypted;
  }

  out.Line(L"Размер:     " + FormatSize(size));
  out.Line(L"В архиве:   " + FormatSize(packed));
  if (info.solid) out.Line(L"Непрерывный блок: да");
  if (encrypted != 0) {
    out.Line(L"Зашифровано элементов: " + std::to_wstring(encrypted));
  }
  if (!info.comment.empty()) {
    out.Line(L"Комментарий: " + zor::win::Utf8ToWide(info.comment));
  }
  for (const std::string& warning : info.warnings) {
    out.Line(L"Предупреждение: " + zor::win::Utf8ToWide(warning));
  }
  return 0;
}

// Показывает ход выполнения одной строкой, перезаписывая её.
class ProgressPrinter {
 public:
  explicit ProgressPrinter(bool wanted)
      // Перерисовка строки работает только в консоли. При выводе в файл или
      // конвейер возврат каретки ничего не затирает, и вместо одной строки
      // получилась бы вереница промежуточных значений.
      : enabled_(wanted && zor::Console::Out().IsConsole()) {}

  void Update(uint64_t done, uint64_t total) {
    if (!enabled_ || total == 0) return;

    const unsigned percent =
        static_cast<unsigned>(std::min<uint64_t>(done * 100 / total, 100));
    // Перерисовываем только при изменении процента: иначе вывод тормозит
    // саму операцию.
    if (percent == last_percent_) return;
    last_percent_ = percent;

    zor::Console::Out().Write(L"\r" + std::to_wstring(percent) + L"%  " +
                              FormatSize(done) + L" из " + FormatSize(total) +
                              L"    ");
  }

  void Clear() {
    if (enabled_) zor::Console::Out().Write(L"\r" + std::wstring(50, L' ') +
                                            L"\r");
  }

 private:
  bool enabled_;
  unsigned last_percent_ = 101;
};

int CommandTest(zor::ArchiveReader* archive, const Options& options) {
  auto& out = zor::Console::Out();

  // Проверка целостности: данные распаковываются и сверяются с контрольными
  // суммами, но никуда не записываются.
  class TestSink : public zor::ExtractSink {
   public:
    TestSink(bool show_progress, bool quiet)
        : progress_(show_progress), quiet_(quiet) {}

    zor::Result<zor::Writer*> BeginEntry(size_t,
                                         const zor::Entry&) override {
      return nullptr;   // поток подставит проверяющая обёртка
    }

    zor::Status EndEntry(size_t, const zor::Entry& entry,
                         const zor::Status& result) override {
      if (!result.ok()) {
        ++failed_;
        progress_.Clear();
        zor::Console::Err().Line(
            L"ОШИБКА  " + zor::win::Utf8ToWide(entry.path) + L": " +
            zor::win::Utf8ToWide(result.message()));
      } else if (entry.has_content()) {
        ++passed_;
        if (!quiet_) {
          progress_.Clear();
          zor::Console::Out().Line(L"ок      " +
                                   zor::win::Utf8ToWide(entry.path));
        }
      }
      return zor::Status::Ok();
    }

    bool ReportProgress(uint64_t done, uint64_t total) override {
      progress_.Update(done, total);
      return true;
    }

    size_t passed() const { return passed_; }
    size_t failed() const { return failed_; }
    ProgressPrinter& progress() { return progress_; }

   private:
    ProgressPrinter progress_;
    bool quiet_;
    size_t passed_ = 0;
    size_t failed_ = 0;
  };

  TestSink sink(!options.quiet, options.quiet);
  const zor::Status status = archive->Test({}, &sink);
  sink.progress().Clear();

  if (!status.ok() && sink.failed() == 0) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(status.message()));
    return 1;
  }

  if (sink.failed() == 0) {
    out.Line(L"Проверено элементов: " + std::to_wstring(sink.passed()) +
             L". Повреждений не найдено.");
    return 0;
  }

  out.Line(L"Проверено: " + std::to_wstring(sink.passed()) +
           L", повреждено: " + std::to_wstring(sink.failed()) + L".");
  return 1;
}

int CommandExtract(zor::ArchiveReader* archive, const Options& options) {
  auto& out = zor::Console::Out();
  const auto started = std::chrono::steady_clock::now();

  zor::win::ExtractToDiskOptions sink_options;
  sink_options.target_directory =
      options.output_directory.empty() ? L"." : options.output_directory;
  sink_options.overwrite = options.overwrite;
  sink_options.flatten = options.flatten;

  if (!zor::win::CreateDirectories(sink_options.target_directory)) {
    zor::Console::Err().Line(L"ошибка: не удалось создать каталог " +
                             sink_options.target_directory);
    return 1;
  }

  // Без ответа на вопрос о перезаписи молча портить файлы нельзя, поэтому
  // при неуказанном поведении существующие файлы пропускаются.
  if (sink_options.overwrite == zor::win::OverwritePolicy::kAsk) {
    sink_options.overwrite = zor::win::OverwritePolicy::kSkip;
  }

  zor::win::DiskSink sink(sink_options);
  ProgressPrinter progress(!options.quiet);

  // Приёмник сообщает ход выполнения через обработчик, чтобы он не зависел
  // от способа вывода.
  struct Context {
    ProgressPrinter* printer;
  } context{&progress};

  sink.SetProgressReporter(
      [](void* raw, const zor::Entry&, uint64_t done, uint64_t total) {
        static_cast<Context*>(raw)->printer->Update(done, total);
        return true;
      },
      &context);

  const zor::Status status = archive->Extract({}, &sink);
  progress.Clear();

  const zor::win::ExtractReport& report = sink.report();

  // Изменённые имена показываем всегда: это признак либо повреждения,
  // либо умышленно опасного архива.
  for (const std::string& adjusted : report.adjusted_paths) {
    zor::Console::Err().Line(L"имя изменено: " +
                             zor::win::Utf8ToWide(adjusted));
  }
  for (const std::string& error : report.errors) {
    zor::Console::Err().Line(L"ошибка: " + zor::win::Utf8ToWide(error));
  }

  if (!status.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(status.message()));
    return 1;
  }

  std::wstring summary = L"Распаковано файлов: " +
                         std::to_wstring(report.files_written);
  if (report.directories_created != 0) {
    summary += L", каталогов: " +
               std::to_wstring(report.directories_created);
  }
  summary += L", объём: " + FormatSize(report.bytes_written);
  if (report.skipped != 0) {
    summary += L", пропущено: " + std::to_wstring(report.skipped);
  }

  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started)
          .count();
  if (seconds > 0.05 && report.bytes_written > 0) {
    wchar_t timing[64];
    const double megabytes =
        static_cast<double>(report.bytes_written) / (1024.0 * 1024.0);
    swprintf(timing, 64, L", за %.1f с (%.0f МБ/с)", seconds,
             megabytes / seconds);
    summary += timing;
  }
  out.Line(summary);

  // Отдельно поясняем, почему пропущены ссылки: иначе непонятно, чего не
  // хватает в распакованном дереве.
  size_t links = 0;
  for (size_t i = 0; i < archive->EntryCount(); ++i) {
    const zor::EntryKind kind = archive->EntryAt(i).kind;
    if (kind == zor::EntryKind::kSymlink ||
        kind == zor::EntryKind::kHardLink) {
      ++links;
    }
  }
  if (links != 0) {
    out.Line(L"Ссылок не воссоздано: " + std::to_wstring(links) +
             L" (требуются права на создание ссылок в Windows)");
  }

  return report.errors.empty() ? 0 : 1;
}

int CommandAdd(const Options& options) {
  auto& out = zor::Console::Out();
  const auto started = std::chrono::steady_clock::now();

  // Формат выбирается по расширению: так же это делает 7-Zip, и так
  // привычнее всего.
  const bool make_seven = EndsWithIgnoringCase(options.archive, L".7z");
  const bool make_tgz = EndsWithIgnoringCase(options.archive, L".tar.gz") ||
                        EndsWithIgnoringCase(options.archive, L".tgz");
  const bool make_tar =
      make_tgz || EndsWithIgnoringCase(options.archive, L".tar");
  const bool make_zip = EndsWithIgnoringCase(options.archive, L".zip");

  // Незнакомое расширение — отказ, а не zip с чужим именем.
  //
  // Прежде «zor a архив.gz файлы» молча писал zip и называл его .gz.
  // Распаковать такое смог бы только тот, кто читает содержимое, а не
  // имя, — то есть мы сами; для всех остальных это был испорченный
  // файл. Сжимать в gz нам пока нечем, и сказать об этом честнее, чем
  // сделать вид, что просьба понята.
  if (!make_zip && !make_seven && !make_tar) {
    zor::Console::Err().Line(L"ошибка: по имени «" + options.archive +
                             L"» не видно, какой формат создавать");
    zor::Console::Err().Line(
        L"формат задаётся расширением: .zip, .7z, .tar, .tar.gz (.tgz)");
    return 2;
  }

  // Шифрование есть только в zip. Проверяем до создания файла: иначе на
  // диске останется пустой архив от неудачной попытки. А создать
  // незашифрованный архив в ответ на пароль было бы худшим из возможных
  // поведений — человек считал бы данные защищёнными.
  if ((make_seven || make_tar) &&
      (options.ask_password || !options.password.empty())) {
    zor::Console::Err().Line(
        make_tar ? L"ошибка: в формате tar шифрования нет вовсе. "
                   L"Для защищённого архива укажите имя с расширением .zip"
                 : L"ошибка: шифрование при создании архивов 7z пока не "
                   L"поддержано. Для защищённого архива укажите имя с "
                   L"расширением .zip");
    return 2;
  }

  auto output = zor::win::CreateSeekableFileWriter(options.archive);
  if (!output.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(output.status().message()));
    return 1;
  }

  zor::zip::WriteOptions write_options;
  write_options.level = options.level;

  zor::sevenzip::WriteOptions seven_options;
  seven_options.level = options.level;

  // Пароль для нового архива: при -p без значения спрашиваем скрытым
  // вводом и просим повторить — опечатка в пароле при создании архива
  // означает безвозвратно недоступные данные.
  if (options.ask_password && options.password.empty()) {
    std::wstring first;
    std::wstring again;
    if (!zor::Console::ReadPassword(L"Пароль: ", &first) || first.empty()) {
      zor::Console::Err().Line(L"ошибка: пароль не введён");
      return 2;
    }
    if (!zor::Console::ReadPassword(L"Повторите: ", &again) || first != again) {
      zor::Console::Err().Line(L"ошибка: пароли не совпадают");
      return 2;
    }
    write_options.password = zor::win::WideToUtf8(first);
  } else if (!options.password.empty()) {
    write_options.password = zor::win::WideToUtf8(options.password);
  }

  write_options.aes_strength =
      options.aes_bits == 128  ? zor::zip::AesStrength::kAes128
      : options.aes_bits == 192 ? zor::zip::AesStrength::kAes192
                                : zor::zip::AesStrength::kAes256;

  // tar пишется строго вперёд, поэтому для tar.gz между ним и файлом
  // ставится сжимающий поток — без временного файла.
  std::unique_ptr<zor::DeflatingWriter> gzip;
  zor::Writer* sink = output.value().get();
  if (make_tgz) {
    zor::DeflateOptions gzip_options;
    gzip_options.level = options.level;
    gzip_options.wrapper = zor::DeflateWrapper::kGzip;
    gzip = std::make_unique<zor::DeflatingWriter>(sink, gzip_options);
    sink = gzip.get();
  }

  zor::ArchiveWriterPtr writer;
  if (make_tar) {
    auto created = zor::tar::Create(sink, zor::tar::WriteOptions());
    if (!created.ok()) {
      zor::Console::Err().Line(
          L"ошибка: " + zor::win::Utf8ToWide(created.status().message()));
      return 1;
    }
    writer = std::move(created.value());
  } else if (make_seven) {
    auto created = zor::sevenzip::SevenZipWriter::Create(output.value().get(),
                                                         seven_options);
    if (!created.ok()) {
      zor::Console::Err().Line(
          L"ошибка: " + zor::win::Utf8ToWide(created.status().message()));
      return 1;
    }
    writer = std::move(created.value());
  } else {
    // Остаётся zip: расширение уже проверено выше, и «иначе zip» здесь
    // не догадка, а единственный оставшийся случай.
    auto created = zor::zip::ZipWriter::Create(output.value().get(),
                                               write_options);
    if (!created.ok()) {
      zor::Console::Err().Line(
          L"ошибка: " + zor::win::Utf8ToWide(created.status().message()));
      return 1;
    }
    writer = std::move(created.value());
  }

  // Собираем список: для каждого пути либо сам файл, либо всё дерево.
  struct Item {
    std::wstring disk_path;
    std::string archive_path;
    bool is_directory = false;
  };
  std::vector<Item> items;

  for (const std::wstring& input : options.inputs) {
    auto info = zor::win::QueryFileInfo(input);
    if (!info.ok()) {
      zor::Console::Err().Line(L"пропущен: " + input);
      continue;
    }

    // Имя внутри архива — последний элемент пути, чтобы при распаковке
    // получилось то же дерево.
    const std::wstring base = zor::win::FileName(input);
    const std::wstring prefix = zor::win::ParentDirectory(
        zor::win::ToAbsolutePath(input));

    const auto relative_of = [&prefix](const std::wstring& full) {
      std::wstring relative = full;
      if (relative.size() > prefix.size() &&
          relative.compare(0, prefix.size(), prefix) == 0) {
        relative = relative.substr(prefix.size());
      }
      while (!relative.empty() &&
             (relative.front() == L'\\' || relative.front() == L'/')) {
        relative.erase(0, 1);
      }
      std::replace(relative.begin(), relative.end(), L'\\', L'/');
      return zor::win::WideToUtf8(relative);
    };

    if (!info.value().is_directory) {
      items.push_back({input, zor::win::WideToUtf8(base), false});
      continue;
    }

    items.push_back({input, zor::win::WideToUtf8(base), true});

    auto tree = zor::win::ListDirectoryRecursive(input);
    if (!tree.ok()) {
      zor::Console::Err().Line(L"ошибка обхода " + input + L": " +
                               zor::win::Utf8ToWide(tree.status().message()));
      continue;
    }
    for (const zor::win::FileInfo& entry : tree.value()) {
      items.push_back({entry.full_path,
                       relative_of(zor::win::ToAbsolutePath(entry.full_path)),
                       entry.is_directory});
    }
  }

  size_t added = 0;
  uint64_t total_bytes = 0;

  for (const Item& item : items) {
    zor::EntryRequest request;
    request.path = item.archive_path;

    auto info = zor::win::QueryFileInfo(item.disk_path);
    if (info.ok()) {
      if (info.value().has_modified) request.modified = info.value().modified;
      request.windows_attributes = info.value().attributes;
      // tar пишет размер в заголовок перед данными: узнать его потом
      // уже нельзя.
      if (!info.value().is_directory) request.size = info.value().size;
    }

    zor::Status status = zor::Status::Ok();

    if (item.is_directory) {
      request.kind = zor::EntryKind::kDirectory;
      status = writer->AddDirectory(request);
    } else {
      auto content = zor::win::OpenFileReader(item.disk_path);
      if (!content.ok()) {
        zor::Console::Err().Line(
            L"не открыт: " + item.disk_path + L" (" +
            zor::win::Utf8ToWide(content.status().message()) + L")");
        continue;
      }
      total_bytes += info.ok() ? info.value().size : 0;
      status = writer->AddFile(request, content.value().get());
    }

    if (!status.ok()) {
      zor::Console::Err().Line(L"ошибка: " +
                               zor::win::Utf8ToWide(status.message()));
      return 1;
    }

    ++added;
    if (!options.quiet && !item.is_directory) {
      out.Line(L"добавлен  " + zor::win::Utf8ToWide(item.archive_path));
    }
  }

  const zor::Status status = writer->Finish();
  if (!status.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(status.message()));
    return 1;
  }

  // Сжимающий поток закрывается после архива: в его концовке лежат
  // контрольная сумма и размер распакованных данных.
  if (gzip != nullptr) {
    const zor::Status closed = gzip->Finish();
    if (!closed.ok()) {
      zor::Console::Err().Line(L"ошибка: " +
                               zor::win::Utf8ToWide(closed.message()));
      return 1;
    }
  }
  // Файл закрывается до того, как у него спросят размер: часть данных
  // может ещё лежать в буфере.
  output.value().reset();

  // Размер готового архива: по нему видно, что дало сжатие.
  auto archive_info = zor::win::QueryFileInfo(options.archive);
  std::wstring summary = L"Создан архив: элементов " + std::to_wstring(added);
  if (archive_info.ok()) {
    const uint64_t archive_size = archive_info.value().size;
    summary += L", размер " + FormatSize(archive_size);

    // Доля от исходного размера показывается только когда она осмысленна.
    // У горстки мелких файлов служебные структуры формата весят больше
    // содержимого, и «960% от исходных 68 Б» сбивает с толку, хотя никакой
    // ошибки нет.
    if (total_bytes != 0 && archive_size < total_bytes) {
      const unsigned percent =
          static_cast<unsigned>(archive_size * 100 / total_bytes);
      summary += L" (" + std::to_wstring(percent) + L"% от исходных " +
                 FormatSize(total_bytes) + L")";
    } else if (total_bytes != 0) {
      summary += L", исходные данные " + FormatSize(total_bytes);
    }
  }
  if (!write_options.password.empty()) {
    summary += L", зашифрован AES-" + std::to_wstring(options.aes_bits);
  }

  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - started)
          .count();
  if (seconds > 0.05) {
    wchar_t timing[64];
    swprintf(timing, 64, L", за %.1f с", seconds);
    summary += timing;
    if (total_bytes > 0) {
      const double megabytes =
          static_cast<double>(total_bytes) / (1024.0 * 1024.0);
      swprintf(timing, 64, L" (%.0f МБ/с)", megabytes / seconds);
      summary += timing;
    }
  }
  out.Line(summary);
  return 0;
}

// --------------------------------------------------------------------------
// Связь расширений с Zor
// --------------------------------------------------------------------------
//
// «zor assoc on» связывает форматы по-настоящему: расширение
// назначается нашему типу файла, и Проводник начинает рисовать архивы
// значками Zor и открывать их им. «zor assoc off» возвращает прежнее
// назначение, см. platform/win/assoc.h.

// Показывает состояние каждого формата. false — не удалось опросить.
bool PrintAssocState(
    const std::vector<const zor::win::FormatAssociation*>& formats) {
  auto& out = zor::Console::Out();
  for (const zor::win::FormatAssociation* format : formats) {
    auto state = zor::win::QueryFormat(*format);
    if (!state.ok()) {
      zor::Console::Err().Line(
          L"ошибка: " + zor::win::Utf8ToWide(state.status().message()));
      return false;
    }

    // Неполным состояние бывает после правки реестра руками или
    // оборванной отмены: одна половина записей есть, другой нет.
    const wchar_t* mark = L"нет";
    if (state.value().offered && state.value().registered) {
      mark = L"предложен";
    } else if (state.value().offered || state.value().registered) {
      mark = L"неполно";
    }

    std::wstring opens;
    if (state.value().is_default) {
      opens = L"открывает Zor, значок наш";
    } else if (state.value().opens_now.empty()) {
      opens = L"не открывается ничем";
    } else {
      opens = L"открывает " + state.value().opens_now;
    }
    // Выбор, сделанный в «Параметрах», объясняет, почему связывание
    // ничего не изменило: без этой пометки остаётся гадать.
    if (state.value().user_choice && !state.value().is_default) {
      opens += L" (выбрано в «Параметрах»)";
    }

    // Ширина столбца названия — по самому длинному из них плюс пробел:
    // «Сжатый файл BZ2» в четырнадцать знаков не влезал, и следующий
    // столбец прирастал к нему без пробела.
    out.Line(L"  " + Pad(format->extension, 8) + Pad(format->title, 17) +
             Pad(mark, 12) + opens);
  }
  return true;
}

int CommandAssoc(const std::vector<std::wstring>& words) {
  auto& out = zor::Console::Out();

  // Действие необязательно: «zor assoc .zip» — тоже осмысленная команда,
  // показать состояние одного расширения.
  std::wstring action;
  size_t first = 0;
  if (!words.empty() &&
      (words[0] == L"on" || words[0] == L"off" || words[0] == L"show")) {
    action = words[0];
    first = 1;
  }

  std::vector<const zor::win::FormatAssociation*> chosen;
  for (size_t i = first; i < words.size(); ++i) {
    const zor::win::FormatAssociation* format = zor::win::FindFormat(words[i]);
    if (format == nullptr) {
      zor::Console::Err().Line(L"ошибка: Zor не открывает " + words[i]);
      return 2;
    }
    chosen.push_back(format);
  }
  if (chosen.empty()) {
    for (const zor::win::FormatAssociation& format : zor::win::KnownFormats()) {
      chosen.push_back(&format);
    }
  }

  if (action.empty() || action == L"show") {
    if (!PrintAssocState(chosen)) return 1;
    out.Line();
    out.Line(L"«предложен» — Zor есть в списке «Открыть с помощью».");
    out.Line(L"«zor assoc on» назначает расширения Zor: значки и открытие");
    out.Line(L"двойным щелчком. «zor assoc off» возвращает как было.");
    out.Line(L"Выбор, сделанный в «Параметрах» Windows, старше: его");
    out.Line(L"меняют только там же.");
    return 0;
  }

  const bool enable = action == L"on";
  zor::win::RegisterReport registered;
  const zor::Status status =
      enable ? zor::win::RegisterFormats(chosen, &registered)
             : zor::win::UnregisterFormats(chosen);
  if (!status.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(status.message()));
    return 1;
  }

  if (!registered.kept_by_user.empty()) {
    std::wstring listed;
    for (const std::wstring& extension : registered.kept_by_user) {
      if (!listed.empty()) listed += L" ";
      listed += extension;
    }
    out.Line(L"Оставлено как есть: " + listed);
    out.Line(L"Для этих расширений программа выбрана в «Параметрах»");
    out.Line(L"Windows. Этот выбор старше любой записи в реестре, и");
    out.Line(L"подделывать его Zor не станет: измените там же.");
    out.Line();
  }

  std::wstring listed;
  for (const zor::win::FormatAssociation* format : chosen) {
    if (!listed.empty()) listed += L" ";
    listed += format->extension;
  }
  out.Line(enable ? L"Связано: " + listed : L"Связь отменена: " + listed);
  out.Line();
  if (!PrintAssocState(chosen)) return 1;
  return 0;
}

// --------------------------------------------------------------------------
// Команды Zor в меню Проводника
// --------------------------------------------------------------------------

int CommandMenu(const std::vector<std::wstring>& words) {
  auto& out = zor::Console::Out();
  const std::wstring action = words.empty() ? std::wstring() : words[0];

  if (action.empty() || action == L"show") {
    out.Line(zor::shell::MenuRegistered()
                 ? L"Команды Zor в меню Проводника: стоят"
                 : L"Команды Zor в меню Проводника: не стоят");
    auto library = zor::shell::LibraryPath();
    if (!library.ok()) {
      out.Line(L"Внимание: " +
               zor::win::Utf8ToWide(library.status().message()));
    }
    return 0;
  }

  const bool enable = action == L"on";
  if (!enable && action != L"off") {
    zor::Console::Err().Line(L"ошибка: у menu бывает on, off или ничего");
    return 2;
  }

  const zor::Status status =
      enable ? zor::shell::RegisterMenu() : zor::shell::UnregisterMenu();
  if (!status.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(status.message()));
    return 1;
  }

  if (enable) {
    out.Line(L"Команды Zor добавлены в меню Проводника.");
  } else {
    // Проводник держит библиотеку загруженной, пока работает: снятые
    // записи он перестанет читать сразу, но сам файл останется занят.
    out.Line(L"Команды Zor убраны из меню Проводника.");
    out.Line(L"Сама библиотека останется в памяти Проводника до его "
             L"перезапуска.");
  }
  return 0;
}

bool ParseCharset(const std::wstring& name, zor::Charset* out) {
  if (name == L"utf8")   { *out = zor::Charset::kUtf8;   return true; }
  if (name == L"cp437")  { *out = zor::Charset::kCp437;  return true; }
  if (name == L"cp866")  { *out = zor::Charset::kCp866;  return true; }
  if (name == L"cp1251") { *out = zor::Charset::kCp1251; return true; }
  if (name == L"cp850")  { *out = zor::Charset::kCp850;  return true; }
  if (name == L"cp852")  { *out = zor::Charset::kCp852;  return true; }
  if (name == L"latin1") { *out = zor::Charset::kLatin1; return true; }
  return false;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
  std::vector<std::wstring> args(argv + 1, argv + argc);
  Options options;

  for (size_t i = 0; i < args.size(); ++i) {
    const std::wstring& argument = args[i];

    if (argument == L"-o" || argument == L"--output") {
      if (i + 1 >= args.size()) {
        zor::Console::Err().Line(L"ошибка: -o требует каталог");
        return 2;
      }
      options.output_directory = args[++i];
    } else if (argument == L"-l" || argument == L"--level") {
      if (i + 1 >= args.size()) {
        zor::Console::Err().Line(L"ошибка: -l требует число от 0 до 9");
        return 2;
      }
      options.level = _wtoi(args[++i].c_str());
      if (options.level < 0 || options.level > 9) {
        zor::Console::Err().Line(L"ошибка: уровень сжатия вне диапазона 0-9");
        return 2;
      }
    } else if (argument == L"--charset") {
      if (i + 1 >= args.size() || !ParseCharset(args[i + 1],
                                                &options.charset)) {
        zor::Console::Err().Line(
            L"ошибка: --charset требует cp437, cp866, cp1251, cp850, "
            L"cp852 или utf8");
        return 2;
      }
      ++i;
    } else if (argument == L"--overwrite") {
      options.overwrite = zor::win::OverwritePolicy::kOverwrite;
    } else if (argument == L"--skip") {
      options.overwrite = zor::win::OverwritePolicy::kSkip;
    } else if (argument == L"--rename") {
      options.overwrite = zor::win::OverwritePolicy::kRename;
    } else if (argument == L"-p" || argument == L"--password") {
      // Значение необязательно: без него пароль спрашивается скрытым вводом.
      if (i + 1 < args.size() && !args[i + 1].empty() &&
          args[i + 1][0] != L'-') {
        options.password = args[++i];
      } else {
        options.ask_password = true;
      }
    } else if (argument == L"--aes") {
      if (i + 1 >= args.size()) {
        zor::Console::Err().Line(L"ошибка: --aes требует 128, 192 или 256");
        return 2;
      }
      options.aes_bits = _wtoi(args[++i].c_str());
      if (options.aes_bits != 128 && options.aes_bits != 192 &&
          options.aes_bits != 256) {
        zor::Console::Err().Line(L"ошибка: допустимы 128, 192 или 256");
        return 2;
      }
    } else if (argument == L"--flatten") {
      options.flatten = true;
    } else if (argument == L"--tolerate") {
      options.tolerate_errors = true;
    } else if (argument == L"-q" || argument == L"--quiet") {
      options.quiet = true;
    } else if (!argument.empty() && argument[0] == L'-' &&
               argument != L"-") {
      zor::Console::Err().Line(L"ошибка: неизвестный параметр " + argument);
      return 2;
    } else if (options.command.empty()) {
      options.command = argument;
    } else if (options.archive.empty()) {
      options.archive = argument;
    } else {
      options.inputs.push_back(argument);
    }
  }

  if (options.command.empty() || options.command == L"help" ||
      options.command == L"-h" || options.command == L"--help") {
    PrintUsage();
    return 0;
  }

  if (options.command == L"version" || options.command == L"--version") {
    zor::Console::Out().Line(L"Zor " + std::wstring(kVersion));
    return 0;
  }

  // Команды, которые работают не с архивом, а с системой.
  if (options.command == L"assoc" || options.command == L"menu") {
    std::vector<std::wstring> words;
    if (!options.archive.empty()) words.push_back(options.archive);
    words.insert(words.end(), options.inputs.begin(), options.inputs.end());
    return options.command == L"assoc" ? CommandAssoc(words)
                                       : CommandMenu(words);
  }

  if (options.archive.empty()) {
    zor::Console::Err().Line(L"ошибка: не указан архив");
    zor::Console::Err().Line(L"Подсказка: zor help");
    return 2;
  }

  // Создание архива не требует его открытия.
  if (options.command == L"a" || options.command == L"add") {
    if (options.inputs.empty()) {
      zor::Console::Err().Line(L"ошибка: не указано, что добавлять в архив");
      return 2;
    }
    return CommandAdd(options);
  }

  auto source = zor::win::OpenFileReader(options.archive);
  if (!source.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(source.status().message()));
    return 1;
  }

  CliPasswordProvider password_source(options.password, options.ask_password);
  auto archive = OpenArchive(source.value().get(), options, &password_source);
  if (!archive.ok()) {
    zor::Console::Err().Line(L"ошибка: " +
                             zor::win::Utf8ToWide(archive.status().message()));
    return 1;
  }

  zor::ArchiveReader* reader = archive.value().get();

  if (options.command == L"l" || options.command == L"list") {
    return CommandList(reader, options);
  }
  if (options.command == L"i" || options.command == L"info") {
    return CommandInfo(reader);
  }
  if (options.command == L"t" || options.command == L"test") {
    return CommandTest(reader, options);
  }
  if (options.command == L"x" || options.command == L"extract") {
    return CommandExtract(reader, options);
  }

  zor::Console::Err().Line(L"ошибка: неизвестная команда " + options.command);
  zor::Console::Err().Line(L"Подсказка: zor help");
  return 2;
}
