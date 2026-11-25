# DubbingTool

Инструмент автоматизации и ручной подготовки релизов дубляжа (fandub), построенный на **Qt 6 (Widgets)** и **C++17**. Десктопное приложение для Windows, предназначенное для ускорения, стандартизации и надежной сборки видео-релизов, субтитров, аудио и постов для социальных сетей.

---

## 🚀 Основные возможности

### 1. Ручные инструменты (Core Tabs)
- **Ручная разборка (Manual Extraction):**
  - Асинхронный анализ контейнеров MKV/MP4 (`MediaProbe`) без зависания интерфейса.
  - Извлечение видео, аудио, субтитров и вложенных шрифтов.
  - Быстрое извлечение таймингов глав для передачи таймерам и оформления релизов.
- **Ручная сборка (Manual Assembly):**
  - Прямая сборка в MKV из исходных контейнеров MP4/MKV без демукса дорожек.
  - Интерактивный селектор аудиодорожек (`TrackSelectorDialog`) при выборе звука из контейнера.
  - Поддержка внешних и встроенных глав Matroska XML (`ChapterHelper`).
  - Автоматический поиск и прикрепление используемых шрифтов (`FontFinder`).
  - Интегрированная нормализация аудио через NUGEN AMB и конвертация в AAC 320 kbps / FLAC (`AudioProcessor`).
- **Ручной рендер (Manual Render):**
  - Поддержка пресетов HandBrake / FFmpeg с аппаратным ускорением (NVIDIA NVENC, Intel QSV, AMD AMF, CPU x264).
  - Единый стандарт качества аудио: **320 kbps** (AAC `aac_at` / `aac` или FLAC).
  - Вшивание субтитров (hardsub) как из встроенных дорожек контейнера, так и из внешних `.ass`/`.srt`.
  - Удобный Drag-and-Drop входных файлов и субтитров.

### 2. Автоматический режим и публикация
- **Автоматический конвейер (Workflow Orchestrator):**
  - Потокобезопасная архитектура с фоновым `QThread`, параметризованная через `WorkflowRunConfig`.
  - Автоскачивание через Web API qBittorrent по RSS-фидам.
  - Генерация постов для Telegram и VK по настраиваемым шаблонам (`PostGenerator`, `TelegramFormatter`).
  - Вкладки «Автоматический режим» и «Публикация» включаются при необходимости через меню **«Вид»**.

---

## 🛠️ Системные требования и зависимости

1. **Windows 10/11 x64**
2. **Внешние утилиты** (помещаются в папку `tools/` рядом с `DubbingTool.exe` или прописываются в `PATH` / настройках программы):
   - **FFmpeg & FFprobe** (стабильная сборка full build)
   - **MKVToolNix** (`mkvmerge.exe`, `mkvextract.exe`)
   - **MP4Box** (`mp4box.exe`, опционально для MP4-сборок)
   - **qBittorrent** (с включенным Web UI, для авторежима)
   - **NUGEN Audio AMB** (опционально, для коммерческой нормализации звука)

---

## 💻 Сборка из исходников

### Окружение
- **Компилятор:** MSVC 2022 / Build Tools 2026 (MSVC 14.50+) x64
- **Qt:** Qt 6.10.2+ MSVC 64-bit
- **Система сборки:** CMake 3.20+ и Ninja

### Сборка через cmd / PowerShell
Рекомендуется запускать через `cmd.exe` или скрипт `build.bat`:
```cmd
cmd /c "\"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Auxiliary\Build\vcvars64.bat\" && cd /d \"c:\Users\icehole\git\DubbingTool\" && cmake -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.10.2/msvc2022_64 && cmake --build build --config Release"
```

### Запуск юнит-тестов (CTest)
```cmd
cmd /c "build-tests.bat"
```
Или напрямую через ctest:
```cmd
cmd /c "set PATH=C:\Qt\6.10.2\msvc2022_64\bin;%PATH% && ctest --test-dir build --output-on-failure"
```

---

## 🧪 Архитектура и качество кода

- **Dependency Injection (IProcessRunner):** Все операции вызова внешних процессов абстрагированы через интерфейс `IProcessRunner`, что позволяет полностью тестировать сборку, рендер и медиа-зонд с моками (`FakeProcessRunner`) без запуска тяжелых бинарников.
- **Единый AudioProcessor:** Централизованная логика подготовки NUGEN AMB, переименования временных файлов и ffmpeg-прогресса аудио-конвертации.
- **Медиа-зонд (MediaProbe):** Надежный парсинг `mkvmerge -J` JSON-манифеста с типизированными треками и метаданными.
- **Форматирование и статический анализ:**
  - `clang-format 21` с автоматической проверкой в CI.
  - `clang-tidy` (категории `bugprone-*`, `clang-analyzer-*`).
  - OpenCppCoverage для генерации отчетов покрытия кода.

---

## 📝 Лицензия

Распространяется под лицензией MIT. Подробности см. в файле [LICENSE](file:///c:/Users/icehole/git/DubbingTool/LICENSE).
