#!/usr/bin/env bash
# Выполняет команды на тестовой машине Windows через SSH.
#
# Адрес и ключ задаются переменными окружения, чтобы не хранить их в
# репозитории:
#   ZORCRATE_VM_HOST  — например admin@192.168.1.10
#   ZORCRATE_VM_KEY   — путь к закрытому ключу
#
# Использование:
#   vm.sh cmd    <команда cmd.exe>
#   vm.sh ps     <команда PowerShell, вывод в UTF-8>
#   vm.sh script <локальный .ps1>        выполнить скрипт на машине
#   vm.sh insession <локальный .ps1> [аргументы]
#                                        то же, но в сессии за консолью
#   vm.sh put    <локальный> <удалённый>
#   vm.sh get    <удалённый> <локальный>
#   vm.sh shot   <локальный .png>        снимок экрана сессии пользователя
#
# Почему скрипты передаются файлом: символы вне ASCII в командной строке
# искажаются кодовой страницей cmd.exe, а при передаче файлом байты
# доходят в целости.

set -euo pipefail

HOST="${ZORCRATE_VM_HOST:-}"
KEY="${ZORCRATE_VM_KEY:-}"

if [ -z "$HOST" ]; then
  echo "задайте ZORCRATE_VM_HOST, например: export ZORCRATE_VM_HOST=admin@192.168.1.10" >&2
  exit 2
fi

SSH_OPTS=(-o StrictHostKeyChecking=no -o BatchMode=yes -o ConnectTimeout=10)
[ -n "$KEY" ] && SSH_OPTS+=(-i "$KEY")

REMOTE_DIR="C:/zorcratetest"

case "${1:-}" in
  cmd)
    shift
    timeout 900 ssh "${SSH_OPTS[@]}" "$HOST" "$*"
    ;;

  ps)
    shift
    # Кодировка вывода задаётся явно: иначе консоль отдаёт однобайтовую
    # кодовую страницу и текст приходит искажённым.
    timeout 900 ssh "${SSH_OPTS[@]}" "$HOST" \
      "powershell -NoProfile -Command \"\$OutputEncoding=[Console]::OutputEncoding=[Text.Encoding]::UTF8; $*\""
    ;;

  insession)
    # То же, что script, но выполняется в сессии вошедшего за консолью
    # пользователя: иначе нет ни рабочего стола, ни описания экранов.
    shift
    here="$(cd "$(dirname "$0")" && pwd)"
    timeout 900 scp "${SSH_OPTS[@]}" "$1" "$HOST:$REMOTE_DIR/session.ps1" >/dev/null
    shift
    timeout 900 scp "${SSH_OPTS[@]}" "$here/in-session.ps1" \
      "$HOST:$REMOTE_DIR/in-session.ps1" >/dev/null
    timeout 900 ssh "${SSH_OPTS[@]}" "$HOST" \
      "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\zorcratetest\\in-session.ps1 $*"
    ;;

  script)
    shift
    timeout 900 scp "${SSH_OPTS[@]}" "$1" "$HOST:$REMOTE_DIR/run.ps1" >/dev/null
    timeout 900 ssh "${SSH_OPTS[@]}" "$HOST" \
      "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\zorcratetest\\run.ps1"
    ;;

  put)
    shift
    timeout 900 scp "${SSH_OPTS[@]}" "$1" "$HOST:$2"
    ;;

  get)
    shift
    timeout 900 scp "${SSH_OPTS[@]}" "$HOST:$1" "$2"
    ;;

  shot)
    shift
    output="${1:-screen.png}"
    # Снимок делается задачей планировщика в сессии вошедшего пользователя:
    # у подключения по SSH своего рабочего стола нет, и окна там не видны.
    # Ключи /ru и /it обязательны — без них задача уходит не в ту сессию.
    timeout 900 ssh "${SSH_OPTS[@]}" "$HOST" \
      "powershell -NoProfile -ExecutionPolicy Bypass -File C:\\zorcratetest\\capture.ps1"
    timeout 900 scp "${SSH_OPTS[@]}" "$HOST:$REMOTE_DIR/screen.png" "$output"
    echo "снимок сохранён: $output"
    ;;

  *)
    echo "использование: vm.sh {cmd|ps|script|insession|put|get|shot} ..." >&2
    exit 2
    ;;
esac
