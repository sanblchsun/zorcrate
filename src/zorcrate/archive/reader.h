// reader.h — интерфейс чтения архива, одинаковый для всех форматов.
//
// Главное решение этого интерфейса — извлечение пакетом, а не поэлементно.
// В форматах с солид-блоками (7z, rar) файлы сжаты одним непрерывным потоком:
// чтобы достать десятый файл, нужно распаковать девять предыдущих. Если бы
// интерфейс позволял только "извлеки элемент N", распаковка архива из тысячи
// файлов заняла бы время, пропорциональное квадрату их числа. Поэтому
// распаковщик получает список элементов и приёмник, который выдаёт поток под
// каждый готовый файл.

#pragma once

#include <memory>
#include <string>
#include <vector>

#include "../io/stream.h"
#include "../zorcrate_status.h"
#include "entry.h"
#include "limits.h"

namespace zorcrate {

// --------------------------------------------------------------------------
// Обратные вызовы
// --------------------------------------------------------------------------

// Источник пароля. Запрашивается только когда пароль действительно нужен:
// спрашивать заранее — значит требовать его для незашифрованных архивов.
class PasswordProvider {
 public:
  virtual ~PasswordProvider() = default;

  // entry_path подсказывает пользователю, к чему относится запрос.
  // Пустой результат означает отказ от ввода.
  virtual Result<std::string> RequestPassword(const std::string& entry_path) = 0;
};

// Пароль, известный заранее.
class FixedPassword : public PasswordProvider {
 public:
  explicit FixedPassword(std::string password)
      : password_(std::move(password)) {}

  Result<std::string> RequestPassword(const std::string&) override {
    return password_;
  }

 private:
  std::string password_;
};

// Приёмник распакованных данных.
class ExtractSink {
 public:
  virtual ~ExtractSink() = default;

  // Запрашивает поток для записи элемента. Вернуть nullptr, чтобы пропустить
  // элемент: для солид-блока это всё равно дешевле, чем отдельный проход.
  virtual Result<Writer*> BeginEntry(size_t index, const Entry& entry) = 0;

  // Сообщает итог по элементу. result может быть ошибкой — тогда приёмник
  // решает, удалять ли частично записанный файл.
  virtual Status EndEntry(size_t index, const Entry& entry,
                          const Status& result) = 0;

  // Ход выполнения. Возврат false прерывает операцию (ошибкой kCancelled).
  // Вызывается часто, поэтому должен быть дешёвым.
  virtual bool ReportProgress(uint64_t done, uint64_t total) {
    (void)done;
    (void)total;
    return true;
  }
};

// --------------------------------------------------------------------------
// Параметры открытия
// --------------------------------------------------------------------------

struct OpenOptions {
  Limits limits;

  // Источник пароля. Без него зашифрованный архив даст kPasswordRequired.
  PasswordProvider* password = nullptr;

  // Продолжать разбор повреждённого архива, насколько это возможно, вместо
  // отказа при первой ошибке. Для спасения данных это главный режим.
  bool tolerate_errors = false;

  // Текущая глубина вложенности: увеличивается при открытии архива внутри
  // архива, сверяется с предельной.
  uint32_t nesting_depth = 0;
};

// --------------------------------------------------------------------------
// Сведения об архиве в целом
// --------------------------------------------------------------------------

struct ArchiveInfo {
  std::string format_name;     // "zip", "7z", "tar"
  bool solid = false;          // файлы сжаты непрерывным потоком
  bool encrypted_names = false;// зашифровано само оглавление
  bool multivolume = false;
  std::string comment;

  // Ошибки, найденные при разборе, когда включён tolerate_errors.
  std::vector<std::string> warnings;
};

// --------------------------------------------------------------------------
// Читатель архива
// --------------------------------------------------------------------------

class ArchiveReader {
 public:
  virtual ~ArchiveReader() = default;

  virtual const ArchiveInfo& info() const = 0;

  virtual size_t EntryCount() const = 0;
  virtual const Entry& EntryAt(size_t index) const = 0;

  // Основной способ распаковки. Пустой indices означает «все элементы».
  // Порядок распаковки определяет формат, а не вызывающий: для солид-блоков
  // он обязан идти по возрастанию смещения.
  virtual Status Extract(const std::vector<size_t>& indices,
                         ExtractSink* sink) = 0;

  // Проверка целостности без записи данных.
  Status Test(const std::vector<size_t>& indices, ExtractSink* progress_only);

  // Распаковка одного элемента в поток. Удобно для предпросмотра; для
  // массовой распаковки из солид-архива непригодно.
  Status ExtractOne(size_t index, Writer* out);

  // Суммарный распакованный размер набора — для показа прогресса.
  uint64_t TotalUnpackedSize(const std::vector<size_t>& indices) const;

  // Цель ссылки.
  //
  // В разных форматах она хранится по-разному: в tar это поле заголовка,
  // а в zip — содержимое элемента, которое приходится распаковывать.
  // Поэтому чтение отложено: при открытии архива с тысячами ссылок оно
  // стоило бы дороже самого открытия.
  virtual Result<std::string> ReadLinkTarget(size_t index);

 protected:
  // Все индексы по возрастанию: общая реализация для «извлечь всё».
  std::vector<size_t> AllIndices() const;
};

using ArchiveReaderPtr = std::unique_ptr<ArchiveReader>;

}  // namespace zorcrate
