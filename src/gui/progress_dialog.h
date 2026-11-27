// progress_dialog.h — окно хода выполнения долгой операции.
//
// Операция выполняется в отдельном потоке, а окно живёт в основном. Иначе
// система считала бы программу зависшей: пока основной поток занят
// упаковкой, он не разбирает сообщения, окно перестаёт перерисовываться и
// получает пометку «не отвечает».
//
// Отмена устроена так же, как в проверенных архиваторах: окно лишь
// выставляет признак, а рабочий поток сам проверяет его между порциями
// данных и завершается сам. Прерывать поток извне нельзя — остались бы
// недописанный архив и незакрытые файлы.

#pragma once

#include <windows.h>

#include <atomic>
#include <functional>
#include <string>

#include "zorcrate/zorcrate_status.h"

namespace zorcrate::gui {

// Через этот объект рабочий поток сообщает о ходе дела и узнаёт об отмене.
class ProgressReport {
 public:
  // Общий объём работы в байтах. Можно уточнять по ходу.
  void SetTotal(uint64_t total) {
    total_.store(total, std::memory_order_relaxed);
  }

  void SetDone(uint64_t done) {
    done_.store(done, std::memory_order_relaxed);
  }

  // Имя обрабатываемого сейчас элемента.
  void SetCurrentItem(const std::string& name);

  // Проверяется между порциями данных: отмена срабатывает не мгновенно,
  // а на ближайшей границе, зато без потери целостности.
  bool IsCancelled() const {
    return cancelled_.load(std::memory_order_relaxed);
  }

  void Cancel() { cancelled_.store(true, std::memory_order_relaxed); }

  uint64_t total() const { return total_.load(std::memory_order_relaxed); }
  uint64_t done() const { return done_.load(std::memory_order_relaxed); }
  std::wstring CurrentItem() const;

 private:
  std::atomic<uint64_t> total_{0};
  std::atomic<uint64_t> done_{0};
  std::atomic<bool> cancelled_{false};

  mutable CRITICAL_SECTION name_lock_{};
  std::wstring current_item_;
  bool lock_ready_ = false;

  void EnsureLock() const;

 public:
  ProgressReport();
  ~ProgressReport();
};

// Показывает окно и выполняет операцию. Возвращает её результат.
//
// title — что происходит: «Создание архива», «Распаковка».
Status RunWithProgress(HWND parent, HINSTANCE instance,
                       const std::wstring& title,
                       std::function<Status(ProgressReport*)> operation);

}  // namespace zorcrate::gui
