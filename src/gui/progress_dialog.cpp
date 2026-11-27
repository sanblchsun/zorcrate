#include "progress_dialog.h"

#include <commctrl.h>

#include <chrono>
#include <thread>

#include "dialog_builder.h"
#include "theme.h"
#include "resource.h"

namespace zorcrate::gui {
namespace {

constexpr UINT_PTR kTimerId = 1;
// Частота обновления: чаще — незаметно глазу и мешает самой работе,
// реже — создаёт ощущение, что программа замерла.
constexpr UINT kTimerInterval = 100;

std::wstring FormatSize(uint64_t bytes) {
  if (bytes < 1024) return std::to_wstring(bytes) + L" Б";

  const wchar_t* const units[] = {L"КБ", L"МБ", L"ГБ", L"ТБ"};
  double value = static_cast<double>(bytes) / 1024.0;
  size_t unit = 0;
  while (value >= 1024.0 && unit + 1 < sizeof(units) / sizeof(units[0])) {
    value /= 1024.0;
    ++unit;
  }

  wchar_t buffer[32];
  swprintf(buffer, 32, value < 10.0 ? L"%.1f %ls" : L"%.0f %ls", value,
           units[unit]);
  return buffer;
}

std::wstring FormatDuration(double seconds) {
  if (seconds < 0 || seconds > 359999) return L"—";

  const int total = static_cast<int>(seconds);
  wchar_t buffer[32];
  if (total >= 3600) {
    swprintf(buffer, 32, L"%d:%02d:%02d", total / 3600, (total / 60) % 60,
             total % 60);
  } else {
    swprintf(buffer, 32, L"%d:%02d", total / 60, total % 60);
  }
  return buffer;
}

struct DialogState {
  ProgressReport* report = nullptr;
  std::function<Status(ProgressReport*)>* operation = nullptr;
  Status result;
  std::thread worker;
  std::atomic<bool> finished{false};
  std::chrono::steady_clock::time_point started;
  HWND progress_bar = nullptr;
};

INT_PTR CALLBACK DialogProcedure(HWND dialog, UINT message, WPARAM wparam,
                                 LPARAM lparam) {
  auto* state = reinterpret_cast<DialogState*>(
      GetWindowLongPtrW(dialog, GWLP_USERDATA));

  // Цвета тёмного оформления. В светлой теме обработчик ничего не
  // делает, и диалог рисует система.
  INT_PTR colored = 0;
  if (HandleDialogMessage(dialog, message, wparam, lparam, &colored)) {
    return colored;
  }

  switch (message) {
    case WM_INITDIALOG: {
      ApplyDialogTheme(dialog);
      state = reinterpret_cast<DialogState*>(lparam);
      SetWindowLongPtrW(dialog, GWLP_USERDATA, lparam);

      state->progress_bar = GetDlgItem(dialog, IDC_PROGRESS_BAR);
      SendMessageW(state->progress_bar, PBM_SETRANGE32, 0, 1000);
      state->started = std::chrono::steady_clock::now();

      // Работа идёт в отдельном потоке: основной обязан продолжать
      // разбирать сообщения, иначе окно замрёт.
      state->worker = std::thread([state]() {
        state->result = (*state->operation)(state->report);
        state->finished.store(true, std::memory_order_release);
      });

      SetTimer(dialog, kTimerId, kTimerInterval, nullptr);
      return TRUE;
    }

    case WM_TIMER: {
      if (wparam != kTimerId) return FALSE;

      const uint64_t done = state->report->done();
      const uint64_t total = state->report->total();

      if (total != 0) {
        const int permille = static_cast<int>(
            std::min<uint64_t>(done * 1000 / total, 1000));
        SendMessageW(state->progress_bar, PBM_SETPOS,
                     static_cast<WPARAM>(permille), 0);

        const int percent = permille / 10;
        SetWindowTextW(dialog,
                       (std::to_wstring(percent) + L"% — " +
                        std::wstring(L"Zorcrate"))
                           .c_str());
      }

      const double elapsed =
          std::chrono::duration<double>(std::chrono::steady_clock::now() -
                                        state->started)
              .count();

      SetDlgItemTextW(dialog, IDC_PROGRESS_FILE,
                      state->report->CurrentItem().c_str());
      SetDlgItemTextW(
          dialog, IDC_PROGRESS_SIZE,
          (FormatSize(done) + L" из " + FormatSize(total)).c_str());
      SetDlgItemTextW(dialog, IDC_PROGRESS_ELAPSED,
                      FormatDuration(elapsed).c_str());

      // Оставшееся время считается по средней скорости: оценка грубая, но
      // при неравномерных данных любая другая вводила бы в заблуждение.
      std::wstring left = L"—";
      std::wstring speed = L"—";
      if (elapsed > 0.5 && done > 0) {
        const double rate = static_cast<double>(done) / elapsed;
        speed = FormatSize(static_cast<uint64_t>(rate)) + L"/с";
        if (total > done) {
          left = FormatDuration(static_cast<double>(total - done) / rate);
        }
      }
      SetDlgItemTextW(dialog, IDC_PROGRESS_LEFT, left.c_str());
      SetDlgItemTextW(dialog, IDC_PROGRESS_SPEED, speed.c_str());

      if (state->finished.load(std::memory_order_acquire)) {
        KillTimer(dialog, kTimerId);
        if (state->worker.joinable()) state->worker.join();
        EndDialog(dialog, IDOK);
      }
      return TRUE;
    }

    case WM_COMMAND:
      if (LOWORD(wparam) == IDCANCEL) {
        // Признак выставлен; поток завершится на ближайшей границе порции
        // и закроет за собой файлы.
        state->report->Cancel();
        EnableWindow(GetDlgItem(dialog, IDCANCEL), FALSE);
        SetDlgItemTextW(dialog, IDCANCEL, L"Отмена...");
        return TRUE;
      }
      break;

    case WM_CLOSE:
      state->report->Cancel();
      return TRUE;

    default:
      break;
  }
  return FALSE;
}

}  // namespace

// --------------------------------------------------------------------------

ProgressReport::ProgressReport() {
  InitializeCriticalSection(&name_lock_);
  lock_ready_ = true;
}

ProgressReport::~ProgressReport() {
  if (lock_ready_) DeleteCriticalSection(&name_lock_);
}

void ProgressReport::EnsureLock() const {}

void ProgressReport::SetCurrentItem(const std::string& name) {
  // Имя приходит из рабочего потока, а читается из основного, поэтому
  // доступ к строке разграничен.
  const int needed = MultiByteToWideChar(CP_UTF8, 0, name.data(),
                                         static_cast<int>(name.size()),
                                         nullptr, 0);
  std::wstring wide;
  if (needed > 0) {
    wide.resize(static_cast<size_t>(needed));
    MultiByteToWideChar(CP_UTF8, 0, name.data(),
                        static_cast<int>(name.size()), wide.data(), needed);
  }

  EnterCriticalSection(&name_lock_);
  current_item_ = std::move(wide);
  LeaveCriticalSection(&name_lock_);
}

std::wstring ProgressReport::CurrentItem() const {
  EnterCriticalSection(&name_lock_);
  const std::wstring copy = current_item_;
  LeaveCriticalSection(&name_lock_);
  return copy;
}

Status RunWithProgress(HWND parent, HINSTANCE instance,
                       const std::wstring& title,
                       std::function<Status(ProgressReport*)> operation) {
  ProgressReport report;

  DialogState state;
  state.report = &report;
  state.operation = &operation;

  DialogBuilder builder(title, 300, 110);

  builder.AddStatic(L"Файл:", -1, 10, 10, 40, 9);
  builder.AddStatic(L"", IDC_PROGRESS_FILE, 55, 10, 235, 9);

  builder.AddStatic(L"Обработано:", -1, 10, 26, 45, 9);
  builder.AddStatic(L"", IDC_PROGRESS_SIZE, 55, 26, 110, 9);

  builder.AddStatic(L"Скорость:", -1, 175, 26, 40, 9);
  builder.AddStatic(L"", IDC_PROGRESS_SPEED, 220, 26, 70, 9);

  builder.AddStatic(L"Прошло:", -1, 10, 42, 45, 9);
  builder.AddStatic(L"", IDC_PROGRESS_ELAPSED, 55, 42, 110, 9);

  builder.AddStatic(L"Осталось:", -1, 175, 42, 40, 9);
  builder.AddStatic(L"", IDC_PROGRESS_LEFT, 220, 42, 70, 9);

  builder.AddProgressBar(IDC_PROGRESS_BAR, 10, 60, 280, 14);
  builder.AddButton(L"Отмена", IDCANCEL, 235, 84, 55, 16);

  builder.Show(parent, instance, DialogProcedure,
               reinterpret_cast<LPARAM>(&state));

  // Поток мог не завершиться, если окно закрыли иначе.
  if (state.worker.joinable()) {
    report.Cancel();
    state.worker.join();
  }
  return state.result;
}

}  // namespace zorcrate::gui
