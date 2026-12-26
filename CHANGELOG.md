# Changelog

All notable changes to this project will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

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
