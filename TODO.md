# TODO — План развития и статус задач

## Выполнено в Итерациях 1–3 (Техдолг и архитектурный рефакторинг)

### Архитектура и качество кода
- [x] Полный переход на Dependency Injection через `IProcessRunner` (`ProcessManager`, `FakeProcessRunner`).
- [x] Единый модуль анализа медиафайлов `MediaProbe` (асинхронное зондирование, парсинг JSON-манифеста `mkvmerge -J`).
- [x] Единый диалог селектора дорожек `TrackSelectorDialog` (фильтрация каналов, отказ от дорожки, автовыбор).
- [x] Единый модуль обработки аудио `AudioProcessor` (NUGEN AMB нормализация, конвертация WAV $\to$ AAC 320k / FLAC с отслеживанием прогресса).
- [x] Потокобезопасность `WorkflowManager`: конфигурация через `WorkflowRunConfig`, исключение GUI-вызовов из фонового `QThread`, реактивные сигналы `mkvPathUpdated`, `audioPathUpdated` и др.
- [x] Централизация `QSettings`: глобальная регистрация имени организации/приложения в `main.cpp` и `AppSettings`, отказ от сырого хардкода по всему коду.
- [x] Очистка `MainWindow::setUiEnabled`: прямое управление состоянием дочерних виджетов (`setAssembling`, `setRendering`, `setExternalBusy`) без хрупких `findChild`.

### Функционал и UX
- [x] Единый стандарт битрейта аудио **320 kbps** (константа в `AppSettings`, миграция стандартных пресетов рендера, сброс к дефолтным).
- [x] Починка парсера пресетов `ManualRenderer::parsePreset` (перенос аудио-флагов в аудио-проход, безопасная вырезка `subtitles=%SIGNS%`).
- [x] Прямая сборка MKV из готовых контейнеров MP4/MKV без демукса на отдельные треки.
- [x] Кнопка «Тайминг глав» в «Разборке» и селектор глав в «Сборке» с поддержкой внешних XML.
- [x] Асинхронный драг-н-дроп в «Сборке» (диалог выбора аудио не блокирует `explorer.exe`).
- [x] Сохранение положения разделителей (`mainSplitter`, каталога шаблонов), геометрии и состояния окон.

### Тестирование и CI
- [x] Настроен Qt Test + CTest в CMake с 9 наборами тестов:
  - `FontFinderTest`
  - `ChapterHelperTest`
  - `TelegramFormatterTest`
  - `PostGeneratorTest`
  - `ManualRendererTest`
  - `MediaProbeTest`
  - `ManualAssemblerTest`
  - `AudioProcessorTest`
  - `FfmpegSmokeTest`
- [x] Поддержка покрытия кода через `OpenCppCoverage` (`scripts/CoverageOpenCpp.ps1`).
- [x] Настроен `clang-format` и `clang-tidy` в CI pipeline.

---

## Приоритет: Высокий (Следующие этапы)

### Пресеты HandBrake и внешний энкодер
- [ ] Интеграция пресетов HandBrake CLI для `ManualRenderer`.
- [ ] Оптимизация многопоточного кодирования с очередью рендера.

---

## Приоритет: Средний

### CI/CD
- [ ] Добавить автоматическое создание релизов и загрузку артефактов при создании Git-тегов.
- [ ] Настроить кэширование CMake и Qt-зависимостей на Windows runners в GitHub Actions.

### UX улучшения
- [ ] Тёмная тема интерфейса (QSS / Qt Quick controls).
- [ ] Локализация интерфейса (Qt Linguist: ru/en).
- [ ] Drag-and-drop нескольких серий пачкой (пакетная очередь в ручных вкладках).

---

## Приоритет: Низкий
- [ ] Поддержка дополнительных торрент-клиентов через Web API.
- [ ] Прямая загрузка готовых релизов на видеохостинги по API.
