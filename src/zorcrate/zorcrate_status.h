// zorcrate_status.h — коды ошибок и результат операции.
//
// Ядро не бросает исключений и не печатает ничего само: оно возвращает Status.
// Причина в том, что одна и та же библиотека обслуживает консоль, графический
// интерфейс и расширение Проводника, и каждый из них сообщает об ошибках
// по-своему.

#pragma once

#include <string>
#include <utility>

namespace zorcrate {

enum class Error {
  kOk = 0,

  // Ввод-вывод
  kIoRead,            // не удалось прочитать
  kIoWrite,           // не удалось записать
  kIoSeek,            // не удалось переместиться по потоку
  kIoOpen,            // не удалось открыть файл
  kUnexpectedEnd,     // данные кончились раньше, чем предполагает формат

  // Распознавание и разбор
  kNotArchive,        // формат не определён
  kBadFormat,         // структура нарушена
  kUnsupported,       // формат понятен, но возможность не реализована
  kUnsupportedMethod, // неизвестный метод сжатия

  // Целостность
  kCrcMismatch,       // контрольная сумма не совпала
  kDataError,         // ошибка в сжатых данных

  // Шифрование
  kPasswordRequired,  // нужен пароль, а его не дали
  kWrongPassword,     // пароль не подошёл

  // Прочее
  kCancelled,         // операцию прервал пользователь
  kNoMemory,
  kInvalidArgument,
  kLimitExceeded,     // сработал предохранитель (см. Limits)
  kInternal,
};

// Результат операции. Сообщение — всегда UTF-8 и всегда уточняет контекст
// ("смещение 1234", "элемент 7"), потому что иначе ошибка в архиве на сотню
// тысяч файлов необнаружима.
class Status {
 public:
  Status() = default;

  static Status Ok() { return Status(); }

  static Status Make(Error code, std::string message) {
    Status s;
    s.code_ = code;
    s.message_ = std::move(message);
    return s;
  }

  bool ok() const { return code_ == Error::kOk; }
  Error code() const { return code_; }
  const std::string& message() const { return message_; }

  // Добавляет внешний контекст, сохраняя исходное сообщение.
  Status& WithContext(const std::string& context) {
    if (!ok()) {
      message_ = message_.empty() ? context : context + ": " + message_;
    }
    return *this;
  }

  explicit operator bool() const { return ok(); }

 private:
  Error code_ = Error::kOk;
  std::string message_;
};

// Значение или ошибка. Нужен там, где функция возвращает данные: число
// прочитанных байт, разобранный заголовок.
template <class T>
class Result {
 public:
  Result(T value) : value_(std::move(value)) {}          // NOLINT: по значению
  Result(Status status) : status_(std::move(status)) {}   // NOLINT: по ошибке

  bool ok() const { return status_.ok(); }
  const Status& status() const { return status_; }

  // Вызывать только при ok().
  const T& value() const { return value_; }
  T& value() { return value_; }
  T value_or(T fallback) const { return ok() ? value_ : fallback; }

  explicit operator bool() const { return ok(); }

 private:
  T value_{};
  Status status_;
};

// Короткая запись для частого случая.
inline Status Fail(Error code, std::string message) {
  return Status::Make(code, std::move(message));
}

// Человекочитаемое описание кода — основа сообщений в интерфейсе.
const char* ErrorName(Error code);

// Явная отметка намеренно непроверяемого результата. Нужна, чтобы отличать
// осознанный пропуск от забытой проверки.
#define ZORCRATE_UNUSED_OK(expr) ((void)(expr))

// Проброс ошибки наружу без лишнего ветвления.
#define ZORCRATE_RETURN_IF_ERROR(expr)              \
  do {                                         \
    ::zorcrate::Status zorcrate_status__ = (expr);        \
    if (!zorcrate_status__.ok()) return zorcrate_status__;\
  } while (false)

}  // namespace zorcrate
