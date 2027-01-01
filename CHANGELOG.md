# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.1.1] - 2027-01-01

### Changed
- **Вкладка «Ручной рендер» скрыта по умолчанию:** как и «Автоматический режим» и «Публикация», теперь включается через меню `Вид → Показать «Ручной рендер»` (сохраняется в `ui/showManualRenderTab`).
- **Форматирование таймингов глав:** в диалоге «Тайминги глав» и на вкладке «Публикация» значения отображаются и копируются в формате `ЧЧ:ММ:СС` (например, `00:01:30`) вместо секунд.
- **Убран двойной энкодинг аудио и встроена защита праймера (`CodecDelay` / `Edit List`) + новый `FFmpeg n8.1.4`:**
  - В поставку включён монолитный `FFmpeg / FFprobe n8.1.4` (`aac_at`, `nvenc`, `qsv`, `amf`, `vulkan`, `libass` и др. статически, без россыпи MinGW-DLL).
  - В «Ручном рендере» готовый стерео `AAC` из MKV по умолчанию копируется напрямую через `-c:a copy` без повторного сжатия и с полным сохранением праймера в MP4 `Edit List` (`elst`), а `E-AC-3 5.1` / `FLAC` / `PCM` / внешний `WAV` автоматически кодируются в `AAC 2.0 320 kbps` (чекбокс переведён в режим опционального принудительного перекода).
  - В «Автоматическом режиме» для `AAC` убрано двойное кодирование `WAV`: второй проход выполняет мгновенный безпотерьный перенос `MKA → M4A (-c:a copy)` с сохранением смещения `-2112` сэмплов.
  - В «Ручной сборке» (и «Авто-режиме» для MP4-исходников) встроен автоматический безпотерьный перенос MP4 `Edit List` в Matroska `CodecDelay` (`ffprobe` + `ffmpeg -c:a copy` + `mkvpropedit`), устраняющий потерю `+21..44 мс` на `.m4a` и скрытый сдвиг видеодорожки в `mkvmerge` при сборке напрямую из `.mp4` со звуком.
  - Добавлены предупреждения `OK / Отмена` перед сборкой/рендером при подаче голого `.aac` (ADTS) или контейнера с утерянным `CodecDelay = 0`, а также автоматическая пост-проверка синхронизации (`verifyMkvAudioSync` / `verifyMp4AudioSync`) готовых MKV и MP4.
- **Защита от случайной перезаписи файлов (`OK / Отмена`):** добавлены диалоги подтверждения перезаписи существующих выходных файлов в «Ручной сборке», «Ручном рендере», «Ручной разборке», «Автоматическом режиме» и при перезаписи существующего шаблона, а также жёсткий запрет совпадения выходного файла с любым входным (`input == output`).

### Fixed
- **CI `clang-tidy`:** добавлен `--extra-arg=-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH` для совместимости MSVC 14.52 STL с LLVM 21.1.8 на `windows-latest`.
- **Жизненный цикл процессов и потоков (`ProcessManager`, `MainWindow`, воркеры):**
  - Устранён гарантированный 5-секундный deadlock и небезопасный `QThread::terminate()` в `MainWindow::closeEvent()` (`Qt::DirectConnection` терминальных сигналов на `thread->quit()`).
  - Устранён cross-thread data race (`findChild<RenderHelper*>()`) — ответ диалога проверки битрейта передаётся через сигнал `bitrateCheckResponded`.
  - Исправлены обработка `QProcess::FailedToStart`, порядок очистки перед `emit processFinished`, остановка процессов в состоянии `Starting`, `kill() + waitForFinished(1000)` при таймаутах, флаг `m_destroying` и побайтовая буферизация UTF-8 (кириллица не бьётся на границе чанков ОС).
  - Надёжная отмена без зависания UI в `ManualExtractionWidget`, `ManualAssembler`, `ManualRenderer` (включая диалог `RerenderDialog`), `AudioProcessor` (отменяемый таймер NUGEN, `m_state = Idle` до `kill`, очистка `temp_audio_for_nugen*.wav`, защита от `out_time_us=N/A`) и `WorkflowManager` (защита бесконечного цикла в RSS XML, регистронезависимый `handleUserFile()`, обработка сетевых ошибок, санитизация `/` и `\`, безопасная замена `.mkv` → `.mp4`).
- **Защита данных и настройки (`AppSettings`, `ReleaseTemplate`, `ChapterHelper`):**
  - `AppSettings::load()` читает `logging/enabledCategories` до любого `save()`, сбрасывает кэш `hasAacAtCodec()` при смене `ffmpeg`, инициализирует поля в конструкторе.
  - `ReleaseTemplate::read()` восстанавливает `signStyles`, согласованы дефолты `useOriginalAudio` и `renderPresetName`, удалён дубль `isCustomTranslation`.
  - `ChapterHelper::applyChaptersToMp4()` использует безопасный backup-swap (без потери финального MP4 при сбое переименования), `-map 0:a?`, таймаут `300000` мс, сортировку глав, очистку `ffmeta`/`strip`, санитизацию `\r`/`\n` и Qt 6.8 `doc.setContent(data)`.
- **Ручная сборка, рендер, TVOЁ, ASS → SRT, FontFinder, MediaProbe:**
  - `ManualRenderer`: защита `MP4Box` от `#` в путях и именах файлов (`workingDirectory` + относительные имена), копирование внешних субтитров с апострофами `'` в `dt_temp_ext_subs.<ext>`, извлечение встроенных шрифтов MKV для internal hardsub (`:fontsdir='dt_temp_fonts'`), главы из входных `.mp4` через `ffprobe`, принудительный `320k` для любого расположения `-b:a`, удаление `x265_2pass.log*` и корректный прогресс на `AudioPass`.
  - `ManualAssembler` / `ManualAssemblyWidget` / `TrackSelectorDialog`: пропуск конвертации при пустом русском аудио, проверка кодека `.mka`, очистка `chapters_*_ma.xml`, различие «Не использовать звук» и закрытия по `Esc`/`X`, исправленный Drag&Drop для TVOЁ и повторных серий.
  - `ManualRenderWidget`: `editingFinished` для `inputMkvPathEdit`, корректное состояние при ошибке `MediaProbe`, `trimmed()`, блокировка drop во время рендера, сохранение `reencodeAudioAac` при закрытии окна.
  - `AssProcessor` / `StyleSelectorDialog`: правильный порядок закрывающих тегов `<b><i>...</i></b>`, хронологическая сортировка SRT, устойчивый парсинг `[V4+ Styles]`, регистронезависимая проверка `НАДПИСЬ`, точные доли секунды, `{}`/`\h`, слияние стилей и проверка записи в `processFromTwoSources()`.
  - `FontFinder` (COM-утечки, автообновление системной коллекции шрифтов, `completeBaseName()`), `MediaProbe` (`container.recognized` и `errors`), `ManualExtractionWidget` (санитизация `att.fileName`, регистронезависимые расширения шрифтов, точные доли секунды, guards в `dropEvent()`).
- **Посты, шаблоны, диалоги и тесты:**
  - `PostGenerator` (реальное HTML-экранирование `&amp;`/`&lt;`/`&gt;`, regex ссылок с `[...]`, сохранение одиночных `_`, разделение `звукорежиссёр эпизода/записи`, защита от перекрытия спанов).
  - `TelegramFormatter` (удалено дублирование тегов, защита от перекрытий и от некорректного `size` в `parseTelegramTagsBinary()`).
  - `TemplateEditor` / `MainWindow` (`disableDraftAutosave()`, игнор dot-файлов, валидация `templateName` и безопасное переименование, защита встроенных шаблонов при открытом каталоге, null-check ячеек таблицы).
  - `SettingsDialog` (запись пресетов только по OK, сохранение несохранённых правок полей), `SetupWizardDialog` (рабочий Skip qBittorrent, сохранение пресета 3-й страницы, отложенное применение до Finish), `MissingFilesDialog` (`Qt::UserRole`), `PublicationWidget` (`m_currentPosts.clear()`), чистка Qt-ворнингов и `.ui`.
  - Расширены unit-тесты (`PostGenerator::generate()`, `ReleaseTemplate`, `TelegramFormatter`, `MediaProbe`, `ManualAssembler`, `AssProcessor::convertToSrt`, `ManualRenderer`, `FontFinder`).
- **Повторный аудит (Волна D) перед релизом `v1.1.1`:**
  - `ManualRenderer`: сохранение `workingDirectory` при `MuxMP4Box` (перенесено после `prepareChapters()`), `workingDirectory` для 2-проходного `x265_2pass.log*` без hardsub, гарантия однократного `finished()` (`m_finishedEmitted`), очистка `m_activeRenderHelper` при отмене, запасное экранирование `'` в `parsePreset()` и пропуск безымянных шрифтовых вложений.
  - `ProcessManager`, `AudioProcessor`, `AppSettings`: подавление ложного `processError` после `killProcess()`, сброс `m_workingDir` до `start()`, очистка прогресса после `killProcess()`, удаление недописанного `*_corrected.wav`, игнор output в `Idle`, потокобезопасность `AppSettings` (`QRecursiveMutex`).
  - `MainWindow` / `WorkflowManager`: устранение TOCTOU UAF на `m_currentWorker` (`QPointer<QThread> m_currentThread`, `QThread(nullptr)`, сохранение настроек после `wait()`), блокировка меню «Настройки»/«Мастер настройки» во время фоновой работы, обновление виджетов после `SetupWizardDialog`, сквозные проверки `m_cancelled`, чтение параметров из `AppSettings::instance()`, санитизация `m_episodeNumberForSearch` и `file_name` вложений, токенная очистка `-vf` и относительные имена в `runMp4MuxWithMp4Box()`, `MissingFilesDialog` вне цикла повторного ввода.
  - `ManualRenderWidget`, `ManualAssemblyWidget`, `ManualExtractionWidget`, `ManualAssembler`, `SettingsDialog`, `TemplateEditor`, `SetupWizardDialog`, `AssProcessor`, `StyleSelectorDialog`, `ChapterHelper`: защита от сброса комбобокса дорожек при `editingFinished`, корректная обработка отмены и мульти-аудио Drag&Drop, сохранение правок пресета при переключении строк и `OK`, валидация имени шаблона перед закрытием, автоподстановка `ffprobe.exe` рядом с `ffmpeg.exe`, сохранение секций `[Aegisub Extradata]`/`[Fonts]`/`[Graphics]` после `Dialogue:` и дедупликация стилей по имени, сортировка глав и `-movflags +faststart`.
  - Усилены тесты (`FakeProcessRunner` фиксирует и сбрасывает `workingDir`, проверки `MP4Box workingDir`, однократного `finished()` при отмене, `AssProcessor::processFromTwoSources()` и точный счётчик перекрытия в `TelegramFormatterTest`).

## [1.1.0] - 2026-12-26

### Added
- **Единый асинхронный `MediaProbe` и унифицированный `TrackSelectorDialog`:** разбор `mkvmerge -J` вынесен в тестируемый модуль без блокировки UI-потока.
- **Единый модуль `AudioProcessor`:** инкапсулирует зондирование `ffprobe`, нормализацию NUGEN AMB и конвертацию WAV/FLAC → AAC / E-AC-3 5.1 / FLAC / PCM.
- **Режим «Сборка для TVOЁ» (MKV) в «Ручной сборке»:** автоматическая конвертация ASS → SRT (с фильтрацией векторных рисунков, пустых реплик и опциональным исключением стилей надписей через `StyleSelectorDialog`), подготовка PCM-аудио (16/24-bit) и именование `[dub x tvoe] ...mkv`.
- **E-AC-3 5.1 (640 kbps) и прямое WAV → AAC 2.0 (320 kbps):** для 6-канального PCM в MKV автоматически выбирается E-AC-3 5.1 640 kbps (без случайного апмикса 2.0 → 5.1); в «Ручном рендере» добавлено поле внешнего WAV/W64/FLAC аудио для прямого кодирования в AAC 2.0 320 kbps без двойного пережатия.
- **UX ручных вкладок:**
  - Drag&Drop файлов в «Ручной разборке», «Ручной сборке» и «Ручном рендере» (поддержка `.mp4` на входе рендера, защита от перезаписи исходника).
  - Кнопка **«Тайминг глав»** в «Ручной разборке».
  - Автоматическое формирование имени выходного MKV с ` - ` перед номером серии, санитизация запрещённых символов Windows, создание отсутствующей папки вывода и кнопка **«Открыть папку»**.
  - Изменяемый разделитель (`middleSplitter`) в блоке шрифтов «Ручной сборки» с отключённым усечением путей (`Qt::ElideNone`).
  - Версионирование стандартных пресетов рендера (`renderPresets/schemaVersion = 2`) и кнопка **«Сбросить стандартные»** в настройках.
  - Информация о версии Windows (`VS_VERSION_INFO`) и отображение версии в заголовке окна.
- **Тесты и инфраструктура:** CMake + Ninja + Qt 6.10 Widgets build, DI через `IProcessRunner`, новые unit-тесты (`MediaProbeTest`, `ManualAssemblerTest`, `AudioProcessorTest`, расширенный `ManualRendererTest` с `FakeProcessRunner`), CI (`clang-format`, `clang-tidy`, `ctest`, OpenCppCoverage).

### Changed
- **Единый стандарт аудио 320 kbps:** все дефолтные пресеты (NVIDIA NVENC, Intel QSV, CPU libx265) и конвертация аудио переведены с `256k` на `320k`.
- **Унифицированная панель логов и диагностика ошибок:** общий `QSplitter` для лога, прогресса и отмены; сообщения уровней `Warning` и `Error` всегда выводятся независимо от фильтра категорий; добавлена буферизация последних строк stderr/stdout в `ManualAssembler`, `ManualRenderer` и `ManualExtractionWidget` и вывод итогового пути при успехе (`LogLevel::Success`).
- **Надёжность `ManualExtractionWidget`:** исправлен запуск `ffmpeg` без `-i` при извлечении видео/субтитров из MP4, добавлена обработка предупреждения `mkvextract` (exit code `1`), асинхронная очередь задач, защита `setExternalBusy` и корректная отмена при закрытии окна.
- **Надёжность `ManualRenderer`:** перенос всех аудио-опций (`-ac`, `-ar`, `-af`, `-profile:a`) в аудио-проход, безопасная токенная очистка `subtitles=%SIGNS%` из составных `-vf` цепочек, создание отсутствующей папки вывода, `completeBaseName()` для временных файлов и очистка временных файлов при отмене/ошибке.
- **Надёжность `ManualAssembler` и `WorkflowManager`:** защита от re-entrant `processFinished` (`Qt::QueuedConnection`), защита от пережатия готового `.eac3`, потокобезопасная передача `WorkflowRunConfig` и сигналов в `MainWindow`.
- **Централизация `QSettings`**, реорганизация кода (`src/core/`, `src/processing/`, `src/ui/`, `src/models/`, `ui/`), перенос `post_template_catalog.json` в CI-артефакт.

### Removed
- `ConcatTbRenderer`, генерация ТБ (титров благодарности) и зависимость `Qt6::Multimedia`.
- Устаревший `DubbingTool.pro` (qmake).

## [1.0.0] - Initial Release

### Added
- Automatic torrent download via qBittorrent Web API
- MKV processing (extract/merge tracks, fonts)
- ASS subtitle processing with credits generation
- Audio conversion (AAC/FLAC)
- MP4 rendering with hardcoded subtitles
- Post generation for Telegram/VK
- Manual assembly and render modes
- Release template system
