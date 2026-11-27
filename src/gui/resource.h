// resource.h — числовые обозначения элементов интерфейса.

#pragma once

// Значки программы и форматов лежат отдельно: на них ссылается не
// только файл ресурсов, но и запись об ассоциациях в реестре.
#include "platform/win/icon_ids.h"

// Меню
#define IDM_FILE_OPEN        101
#define IDM_FILE_CLOSE       102
#define IDM_FILE_EXIT        103
#define IDM_FILE_CREATE_FOLDER 104
#define IDM_FILE_CREATE_FILES  105
#define IDM_ACTION_EXTRACT   201
#define IDM_ACTION_EXTRACT_TO 202
#define IDM_ACTION_TEST      203
#define IDM_VIEW_UP          301
// Оформление: три взаимоисключающих пункта в меню «Вид».
#define IDM_VIEW_THEME_SYSTEM 302
#define IDM_VIEW_THEME_LIGHT  303
#define IDM_VIEW_THEME_DARK   304
#define IDM_TOOLS_ASSOC      351
#define IDM_HELP_ABOUT       401

// Дочерние окна
#define IDC_FILE_LIST        1001
#define IDC_STATUS_BAR       1002
#define IDC_TOOLBAR          1003
#define IDC_PATH_BAR         1004

// Диалог создания архива
#define IDC_ARCHIVE_PATH     2001
#define IDC_BROWSE           2002
#define IDC_LEVEL            2003
#define IDC_PASSWORD         2004
#define IDC_PASSWORD_AGAIN   2005
#define IDC_SHOW_PASSWORD    2006
#define IDC_SOURCE_INFO      2007
#define IDC_AES_BITS         2008
#define IDC_FORMAT           2009
#define IDC_CRYPTO_GROUP     2010

// Диалог ввода пароля при чтении
#define IDC_ASK_ENTRY        2201
#define IDC_ASK_PASSWORD     2202
#define IDC_ASK_SHOW         2203

// Диалог связи форматов с Zorcrate: отметки идут подряд, по одной на формат
// из zorcrate::win::KnownFormats().
#define IDC_ASSOC_FIRST      2301
#define IDC_SHELL_MENU       2310

// Окно хода выполнения
#define IDC_PROGRESS_BAR     2101
#define IDC_PROGRESS_FILE    2102
#define IDC_PROGRESS_SIZE    2103
#define IDC_PROGRESS_SPEED   2104
#define IDC_PROGRESS_ELAPSED 2105
#define IDC_PROGRESS_LEFT    2106
