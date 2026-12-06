# macload — заметки для Claude

## Релизы

Архив релиза называется vdk-<версия>.zip (раньше macload-<версия>-prealpha.zip — уточнить имя у владельца); релизы создаёт владелец вручную на GitHub. Из облачной сессии Claude Code создать релиз
и запушить тег нельзя: GitHub отвечает 403. Claude готовит архив и текст описания.

Схема именования (по релизу pr0.0.2 на коммите 370cee5):

| Что | Формат | Пример |
|---|---|---|
| Тег | `pr<версия>` для пре-альфы | `pr0.0.2` |
| Заголовок | `Pre-alpha <версия>` | `Pre-alpha 0.0.2` |
| Описание | коротко, на двух языках: строка по-русски, затем по-английски | `Начальная версия программы` / `Initial version of the program` |
| Пометка про .exe | в каждом описании, где приложен `macload.exe`, после основного текста — тоже на двух языках | `Отдельный macload.exe скачивать не нужно: он есть в архиве и нужен для команды macload --update.` / `No need to download macload.exe separately: it is included in the archive and is used by macload --update.` |
| Флаг | Pre-release | |
| Архив | `macload-<версия>-prealpha.zip` | `macload-0.0.2-prealpha.zip` |
| Отдельный файл | `macload.exe` — обязательно прикладывать к релизу: его скачивает `macload --update` | |

Версия хранится в файле `VERSION` (например `0.0.3-prealpha`): её печатает `macload --version`,
а `--update` сравнивает её с числами из тега. `tools/package.sh` без аргументов собирает
`dist/macload-<VERSION>.zip` и `dist/macload.exe`. Номер версии поднимает только владелец.

**Номер версии не менять самостоятельно.** Все изменения идут в текущую версию, пока владелец
не скажет, что её можно закрыть и начать следующую (он может перейти и сразу к бете).
0.0.5 выпущена. Сейчас открыта `0.0.6-prealpha` (ребрендинг в vdk); работа идёт в ветке dev.

Префиксы и заголовки для стадий после пре-альфы (альфа, бета, стабильная) пока не
выбраны: спросить владельца, а не придумывать.

## Ребрендинг (сделан в 0.0.6)

Код переименован: vdk.exe, команды `vdk install/setup/update/channel/info/version/help`; старые
ключи (--brew, --update, --check-update, --channel, --setup, --dump) работают. `--version` печатает
«macload X» (так её читает --update версий до 0.0.6), `vdk version` — «vdk X». В релиз кладём
vdk.exe и macload.exe (копия), архив vdk-<версия>.zip. macload.exe при запуске сам переименовывается
в vdk.exe. Внутри песочницы /usr/bin/vdk — скрипт, вызывающий $VDK_EXE. Остались прежними:
MACLOAD_* переменные, имя папки репозитория, тег dev; репозиторий переименовывает владелец.
Ниже — историческая запись о выборе имени.

## Ребрендинг после 0.0.5 (история)

Владелец решил: после выпуска 0.0.5 проект переименовывается в **Vodka** (в духе Wine):
VODKA — рекурсивное «Vodka Opens Darwin Kernel Apps», репозиторий `vodka`, команда — `vdk`
(vdk.exe). Отброшены: Scotch (уже есть оболочка Wine для Mac с таким именем), Rome (набор
JS-инструментов), vodka-connecting-darwin/vcd (слишком длинно). Вместе с переименованием —
упростить команды (владельцу не нравится иерархия длинных ключей --brew/--check-update/...).
Делать только когда владелец скажет. При переименовании не сломать обновление у старых
версий: их `--update` ищет файл `macload.exe` в релизах этого репозитория.

## План: переход на MacPorts (решение владельца, после 0.0.6-работ над bash/sudo)

Homebrew — временный источник программ; владелец решил перейти на MacPorts, сделать отдельным
этапом, когда скажет «начинаем». Что известно (обсуждено, не проверено на деле):
- пакеты MacPorts собраны под префикс `/opt/local` — подмена путей не нужна (у бутылок Homebrew она
  нужна), список зависимостей лежит в самом архиве (+CONTENTS);
- архивы `.tbz2` — нужен свой bzip2-распаковщик в C; сборки привязаны к версии macOS (darwin_NN),
  под Intel нужно выбрать, на какую версию ориентироваться (спросить владельца);
- `packages.macports.org` из облачной сессии отвечал 501 — проверить доступность зеркал первым делом,
  без них загрузку из облака не проверить (тогда — локальный реестр-заглушка, как для brew);
- (проверено 2026-12-05) у Homebrew python@3.11/3.12/3.13 — бутылки только arm64 и Linux, под Intel
  macOS их нет: это причина перехода. Зеркало `https://mirror.fcix.net/macports/packages/<порт>/`
  из облака открывается (200; packages.macports.org — 501); файлы вида
  `python312-3.12.16_0+lto+optimizations.darwin_23.x86_64.tbz2` (+ .rmd160, .sig), есть darwin_14..23
  x86_64 (+ darwin_24/25 x86_64 для bash, coreutils, curl, python312; darwin_26 для Intel нет, darwin_27 — только arm64);
  РЕШЕНИЕ ВЛАДЕЛЬЦА: база — macOS Tahoe 26, ядро Darwin 25 (брать darwin_25.x86_64); загрузчик
  представляется как Darwin 25.0.0 / macOS 26.0 (uname, sysctl kern.osrelease/osproductversion);
- (проверено на bash-5.3.20_0.darwin_25.x86_64.tbz2) внутри архива: `./+CONTENTS` (строки `@pkgdep
  <порт>-<версия>_<ревизия>`, список файлов с `@comment MD5:`), `+PORTFILE`, `+DESC`, `+STATE`,
  файлы под `opt/local/...`; tar с расширенными заголовками SCHILY.fflags (игнорировать). Имя архива:
  `<порт>-<версия>_<рев>[+варианты].darwin_25.x86_64.tbz2`; pkgdep варианты не называет — выбирать
  по листингу каталога. bash от MacPorts грузится так же, как от Homebrew: libSystem закрыта,
  остальное — dylib из /opt/local/lib (ncurses, intl, iconv), которые поставятся как зависимости.
  СДЕЛАНО (0.0.6): src/bzip2.c (свой bunzip2, проверен на реальных архивах), режим tar для MacPorts
  (g_tar_mode, пути от корня, абсолютные ссылки /opt/local/... — внутри корня), в brew.c раздел
  «MacPorts»: mp_find (листинг каталога порта на зеркале, darwin 25 -> 24 -> 23, самая новая версия),
  зависимости по @pkgdep из +CONTENTS ставятся ДО распаковки пакета, метка установки
  /opt/local/var/vdk/<порт>.contents. `vdk install` = pkg_install: сначала MacPorts, если порта нет
  (404) — Homebrew; `MACLOAD_USE_BREW=1` — только Homebrew; `--brew` — всегда Homebrew;
  зеркало — `MACLOAD_MACPORTS_MIRROR`. PATH теперь начинается с /opt/local/bin:/opt/local/sbin.
  `vdk setup` пока ставит bash/coreutils из Homebrew (проверенный путь), перевод — после проверки
  владельцем. Контрольные суммы (.rmd160/.sig) пока не проверяются. Тест — tests/run.sh (поддельное
  зеркало на python http.server).
- Недостающие функции libSystem ищем по импортам реальных пакетов: поставить набор портов в тестовую
  песочницу (`MACLOAD_ROOT=Z:\tmp\...  wine vdk.exe install <порт>`) и запустить
  `python3 tools/scan_imports.py <корень>` (llvm-nm -m, сравнение с build/libSystem.tbd; суффиксы
  $DARWIN_EXTSN/$NOCANCEL/$UNIX2003 загрузчик сводит к базовой функции, их считать не надо). Новое
  реализуется в src/more.c (+ variadic-функции в libsystem.c с thunk в thunks.S). НЕ сделано сознательно:
  исключения C++ (`__Unwind_*` — заглушки, throw даст terminate; нужен разбор DWARF/compact unwind),
  kqueue/kevent (cmake через libuv не заработает), pty, SysV shm/sem, CCCryptor, CoreFoundation/
  Security/IOKit/AppKit (фреймворки — отдельная работа), launchd, ACL, xattr-ные вызовы.
- команда останется `vdk install <пакет>`; Homebrew-режим не удалять, пока MacPorts не заработает.

## Ветки и сборки для разработки

Работа идёт в ветке `dev`; `main` — для релизов (владелец сливает dev в main, когда выпускает
релиз). При push в `dev` GitHub Actions (`.github/workflows/dev.yml`) собирает macload с
`BUILD_NUMBER` = номер запуска и публикует пре-релиз с тегом `dev` (перезаписывается). Канал
обновлений: `macload --channel dev|stable` (файл macload.channel рядом с .exe), update.c.

## Проверка изменений

`make check` прогоняет тесты в Wine: нативная Linux-сборка служит эталоном вывода.
Перед каждым архивом все тесты должны проходить.

## Состояние и следующий шаг (на момент коммита после 7f111ec)

Сделано: загрузчик Mach-O, HLE-libSystem, pthread/TLS, песочница путей, `.dylib` (свой dyld),
`--update`; в 0.0.5 добавлены fork/exec/wait/pipe/posix_spawn (fork в стиле Cygwin: арена по
фиксированному адресу в `vmem.c`, глобальные переменные в секциях `.mldata/.mlbss`), сигналы,
termios/консоль, select/poll, локаль UTF-8 и wchar, regex/fnmatch, iconv, заглушки CoreFoundation,
`--brew <пакет>` (сборки Homebrew для Intel из ghcr.io в песочницу).
Для bash 5.3.15 из Homebrew не реализован только `swprintf` (libintl). Запуск bash на Windows
владелец ещё не проверял — это следующий шаг: ждать от него логи.

Правила:
- Наш код выделяет память только через `ml_malloc` (макросы в loader.h): память msvcrt не
  копируется в потомка fork. Переменные, которые у каждого процесса свои, — `NOFORK`.
- Не использовать `__thread` в нашем коде (emutls не переносится через fork) — поля `tstate`.
- Вызов SysV-функции программы из нашего кода — через `sysv_call2/3` (thunks.S): gcc 13 падает
  с internal compiler error на прямых вызовах в некоторых местах.

Владелец: Homebrew — временно; потом перейти на MacPorts (см. раздел «План: переход на MacPorts»; архивы .tbz2 — нужен bzip2;
packages.macports.org из облачной сессии отвечал 501). Сам brew требует Apple Silicon, мы его не
запускаем — только берём старые бутылки. sudo не поддерживается; программы работают как uid 501,
не root (владельцу это важно). Дальше по плану: сеть (Winsock) для curl/git.

Как достать тестовые программы: сборки Homebrew для Intel — с ghcr.io через анонимный токен
(`https://ghcr.io/token?scope=repository:homebrew/core/<пакет>:pull`, платформа `amd64`/`darwin`).
Запускать скачанные чужие программы в облачной сессии запрещено — только `--dump`; запускает
владелец у себя. `--brew` проверяется локальным реестром (python-сервер с сохранёнными ответами,
`MACLOAD_BREW_REGISTRY=http://127.0.0.1:8765`).

Ошибка git clone (путь `C:/x/C:/x/...`) исправлена по решению владельца: при запуске снаружи
песочницы программа стартует в `/Users/<имя>` (posixfs_enter_sandbox; `MACLOAD_KEEP_CWD=1` —
остаться). Владелец выбрал строгую песочницу: `/Volumes/C` и другие пути к реальным дискам НЕ
делать. Сеть сделана (sock.c). curl/git-remote-https по --dump грузятся целиком; проверку TLS делает
openssl по файлу сертификатов (переменные GIT_SSL_CAINFO и др. ставит posixfs_init), а не
Apple SecTrust (заглушки). **Следующее: ждать от владельца результат `git clone https://`.**
По просьбе владельца: `macload` без аргументов открывает bash (при первом запуске предлагает
`--setup`: bash + coreutils, /bin/bash и /bin/sh); программы ищутся по имени в папках
песочницы (find_program в main.c). Для coreutils реализованы *at-функции и fd каталогов
(atfuncs.c) — по импортам всё закрыто.

Защита (решение владельца): вне песочницы — только чтение (fs_may_modify в posixfs.c: проверка и
по настоящему пути через GetFinalPathNameByHandle, ссылки наружу не помогают); `..` выше `/` не
выходит; /bin, /sbin, /System, /usr (кроме /usr/local) — только чтение, как на Mac; корень не может
накрывать диск или папки Windows (posixfs_root_safe). При первом запуске и в README — текст, что за
данные в песочнице отвечает пользователь. Любая новая функция, меняющая файлы, должна звать
fs_may_modify.

sudo (по просьбе владельца): tools/sudo.c — программа macOS, встроена в macload.exe (bin2c),
ставится в /usr/bin/sudo при каждом верхнем запуске, если отличается. Пароль alpine, метка на 5 мин
в /tmp/.macload-sudo-<ppid>; под sudo MACLOAD_UID=0 — getuid() = 0. Остальное — uid 501.

Диагностика у владельца: `MACLOAD_TRACE=1` (trace.c) — журнал вызовов импортов в
`/tmp/macload-trace-<pid>.log` песочницы; просить у владельца хвост журнала.

Тесты: `make check` (Wine; нужен каталог `/run/user/0`, иначе Wine 9 из Ubuntu падает).

## Встроенные команды macOS и планы (после MacPorts)

Встроены в vdk.exe и ставятся в песочницу при верхнем запуске: sudo, sysctl, sw_vers и «sysutils»
(tools/sysutils.c — одна программа, ведёт себя по имени: xcode-select, arch, caffeinate, open,
system_profiler, plutil). plutil умеет только XML-plist (bplist — нет): -lint, -p, -type, -extract
xml1, -convert xml1, -replace/-insert/-remove. xcode-select -p отвечает «не установлено» (код 2),
пока в песочнице нет clang; --install честно объясняет, что Apple-инструменты поставить нельзя.
Не сделано: hdiutil (образы дисков), defaults, ioreg, pbcopy/pbpaste (нужен буфер обмена Windows).
surrealra1n (прошивка iPhone) упирается в настоящий компилятор (gcc/make), port/brew в PATH, USB в
режиме DFU, hdiutil — полностью не заработает, пока всего этого нет. Идея владельца на потом, если
surrealra1n заработает: «псевдографика» Metal — установка приложений перетаскиванием и запуск
графических приложений (потребует окна/Cocoa/Metal поверх Windows: огромный отдельный этап).

## Диагностика памяти (потолок, тормоз, профиль)

Потолок арены процесса — 12 ГБ (`MACLOAD_MAX_MEM_MB`): при превышении malloc получает NULL, печатается
сообщение. Аварийный тормоз (main.c, `mem_watchdog`): если свободно меньше 6 ГБ системного лимита
(`MACLOAD_MIN_FREE_MB`), процесс завершается с кодом 137, сообщение — в stderr, в консоль и в
`root/tmp/vdk-memstop.log`. Профиль выделений: `MACLOAD_MEMPROF=1` (memprof.c) копит стеки malloc по
цепочке rbp и печатает 6 самых тяжёлых при тормозе/потолке (и в `root/tmp/vdk-memprof.txt`). Нужен был для
зависания `gcc ibootpatch.c` (clang, быстрый рост памяти до 100+ ГБ у владельца, причина не найдена).
