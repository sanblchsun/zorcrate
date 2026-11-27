// commands.h — команды Zorcrate в контекстном меню Проводника.
//
// Меню собрано как одна команда «Zorcrate» с вложенными: иначе шесть пунктов
// легли бы в корень меню, а это ровно то, за что ругают архиваторы.
//
// Библиотека намеренно не зависит от ядра Zorcrate: она загружается внутрь
// Проводника и живёт в его памяти, пока он работает. Поэтому здесь нет
// ни чтения архивов, ни распаковки — только разбор выделения и запуск
// zorcrate-gui.exe с нужными доводами.

#pragma once

#include <windows.h>

#include <shobjidl.h>

namespace zorcrate::shell {

// Создаёт корневую команду «Zorcrate». Возвращает nullptr при нехватке памяти.
IExplorerCommand* CreateRootCommand();

// Счётчик живых объектов: по нему система решает, можно ли выгрузить
// библиотеку.
long LiveObjectCount();
void AddLiveObject();
void ReleaseLiveObject();

// Модуль библиотеки, нужен, чтобы найти zorcrate-gui.exe рядом с ней.
void SetModule(HMODULE module);

}  // namespace zorcrate::shell
