#include "zorcrate_status.h"

namespace zorcrate {

const char* ErrorName(Error code) {
  switch (code) {
    case Error::kOk:                return "успешно";
    case Error::kIoRead:            return "ошибка чтения";
    case Error::kIoWrite:           return "ошибка записи";
    case Error::kIoSeek:            return "ошибка перемещения по файлу";
    case Error::kIoOpen:            return "не удалось открыть файл";
    case Error::kUnexpectedEnd:     return "неожиданный конец данных";
    case Error::kNotArchive:        return "не является архивом";
    case Error::kBadFormat:         return "повреждённая структура архива";
    case Error::kUnsupported:       return "возможность не поддерживается";
    case Error::kUnsupportedMethod: return "неизвестный метод сжатия";
    case Error::kCrcMismatch:       return "контрольная сумма не совпадает";
    case Error::kDataError:         return "ошибка в сжатых данных";
    case Error::kPasswordRequired:  return "требуется пароль";
    case Error::kWrongPassword:     return "неверный пароль";
    case Error::kCancelled:         return "операция прервана";
    case Error::kNoMemory:          return "недостаточно памяти";
    case Error::kInvalidArgument:   return "неверный аргумент";
    case Error::kLimitExceeded:     return "превышено ограничение";
    case Error::kInternal:          return "внутренняя ошибка";
  }
  return "неизвестная ошибка";
}

}  // namespace zorcrate
