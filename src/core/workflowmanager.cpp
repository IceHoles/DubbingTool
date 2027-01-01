#include "workflowmanager.h"

#include "appsettings.h"
#include "assprocessor.h"
#include "audioprocessor.h"
#include "chapterhelper.h"
#include "fontfinder.h"
#include "mainwindow.h"
#include "manualrenderer.h"
#include "processmanager.h"
#include "trackselectordialog.h"

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFontInfo>
#include <QHash>
#include <QHttpMultiPart>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTextStream>
#include <QUrlQuery>
#include <QXmlStreamReader>
#include <cmath>

#include <windows.h> // Для API шрифтов

namespace
{
/// mkvmerge -J may expose duration as JSON number or string (nanoseconds).
[[nodiscard]] qint64 parseJsonNanosecondsDuration(const QJsonValue& value)
{
    if (value.isDouble())
    {
        return static_cast<qint64>(value.toDouble());
    }
    if (value.isString())
    {
        bool ok = false;
        const qint64 parsed = value.toString().trimmed().toLongLong(&ok);
        return ok ? parsed : 0;
    }
    return 0;
}

/// FFmpeg status lines include `time=HH:MM:SS.xx` on stderr; map to percent of known source duration.
[[nodiscard]] int parseFfmpegTimeProgressPercent(const QString& output, qint64 sourceDurationS)
{
    if (sourceDurationS <= 0)
    {
        return -1;
    }
    static const QRegularExpression re(QStringLiteral(R"(time=(\d+):(\d+):(\d+)(?:\.(\d+))?)"));
    QRegularExpressionMatch match;
    for (auto it = re.globalMatch(output); it.hasNext();)
    {
        match = it.next();
    }
    if (!match.hasMatch())
    {
        return -1;
    }
    const int hours = match.captured(1).toInt();
    const int minutes = match.captured(2).toInt();
    const int secInt = match.captured(3).toInt();
    const QString frac = match.captured(4);
    double subSec = 0.0;
    if (!frac.isEmpty())
    {
        const qsizetype len = frac.length();
        const double div = (len >= 3) ? 1000.0 : 100.0;
        subSec = frac.toDouble() / div;
    }
    const double currentTimeS = static_cast<double>(hours) * 3600.0 + static_cast<double>(minutes) * 60.0 +
                                static_cast<double>(secInt) + subSec;
    const int percentage = static_cast<int>((currentTimeS / static_cast<double>(sourceDurationS)) * 100.0);
    if (percentage < 0)
    {
        return 0;
    }
    if (percentage > 100)
    {
        return 100;
    }
    return percentage;
}
} // namespace

WorkflowManager::WorkflowManager(ReleaseTemplate t, const QString& episodeNumberForPost,
                                 const QString& episodeNumberForSearch, const QSettings& settings,
                                 const WorkflowRunConfig& config)
    : QObject(nullptr), m_config(config), m_template(t), m_episodeNumberForPost(episodeNumberForPost),
      m_episodeNumberForSearch(episodeNumberForSearch), m_wasUserInputRequested(false)
{
    const AppSettings& appSettings = AppSettings::instance();
    Q_UNUSED(settings);
    m_webUiHost = appSettings.qbittorrentHost();
    m_webUiPort = appSettings.qbittorrentPort();
    m_webUiUser = appSettings.qbittorrentUser();
    m_webUiPassword = appSettings.qbittorrentPassword();
    m_mkvmergePath = appSettings.mkvmergePath();
    m_mkvextractPath = appSettings.mkvextractPath();
    m_ffmpegPath = appSettings.ffmpegPath();
    m_renderPreset = appSettings.findRenderPreset(m_template.renderPresetName);
    m_customRenderArgs = settings.value("render/custom_args", "").toString();
    m_mainRuAudioPath = m_config.audioPath;
    m_overrideSubsPath = m_config.overrideSubsPath;
    m_overrideSignsPath = m_config.overrideSignsPath;
    m_userChaptersXmlPath = m_config.chaptersXmlPath;
    m_isNormalizationEnabled = m_config.normalizationEnabled;
    m_isSrtMasterDecoupled = m_config.srtMasterDecoupled;

    m_netManager = new QNetworkAccessManager(this);
    m_hashFindTimer = new QTimer(this);
    m_progressTimer = new QTimer(this);
    m_processManager = new ProcessManager(this);
    m_assProcessor = new AssProcessor(this);
    m_fontFinder = new FontFinder(this);

    connect(m_fontFinder, &FontFinder::logMessage, this, &WorkflowManager::logMessage);
    connect(m_fontFinder, &FontFinder::finished, this, &WorkflowManager::onFontFinderFinished);
    connect(m_assProcessor, &AssProcessor::logMessage, this, &WorkflowManager::logMessage);
    connect(m_progressTimer, &QTimer::timeout, this, &WorkflowManager::onPollingTimerTimeout);
    connect(m_processManager, &ProcessManager::processOutput, this, &WorkflowManager::onProcessStdOut);
    connect(m_processManager, &ProcessManager::processStdErr, this, &WorkflowManager::onProcessStdErr);
    connect(m_processManager, &ProcessManager::processFinished, this, &WorkflowManager::onProcessFinished);
}

WorkflowManager::~WorkflowManager()
{
    delete m_paths;
}

void WorkflowManager::start()
{
    m_cancelled = false;
    m_skipChaptersForWorkflow = false;
    m_chapterContinueKind = ChapterContinueKind::None;
    m_pendingMkvInfoRoot = QJsonObject();

    QString baseDir = AppSettings::instance().effectiveProjectDirectory();
    QString sanitizedTitle = PathManager::sanitizeForPath(m_template.seriesTitle);
    const QString safeEpisode = PathManager::sanitizeForPath(m_episodeNumberForSearch);
    QString baseDownloadPath = QString("%1/%2/Episode %3").arg(baseDir, sanitizedTitle, safeEpisode);

    delete m_paths;
    m_paths = new PathManager(baseDownloadPath);
    m_savePath = m_paths->sourcesPath;
    emit logMessage("Структура папок создана в: " + m_savePath, LogCategory::APP);
    emit logMessage("Шаг 1.0: Аутентификация в qBittorrent...", LogCategory::QBITTORRENT);
    login();
}

void WorkflowManager::downloadRss()
{
    emit logMessage("Шаг 1.2: Скачивание RSS-фида...", LogCategory::APP);
    QNetworkRequest request(m_template.rssUrl);
    QNetworkReply* reply = m_netManager->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onRssDownloaded(reply); });
}

void WorkflowManager::startWithManualFile(const QString& filePath)
{
    m_cancelled = false;
    m_skipChaptersForWorkflow = false;
    m_chapterContinueKind = ChapterContinueKind::None;
    m_pendingMkvInfoRoot = QJsonObject();

    delete m_paths;

    UserFileAction fileAction = AppSettings::instance().userFileAction();
    bool useOriginal = (fileAction == UserFileAction::UseOriginalPath);
    QString baseDownloadPath;

    if (useOriginal)
    {
        QFileInfo fileInfo(filePath);
        baseDownloadPath = fileInfo.absolutePath();
    }
    else
    {
        QString baseDir = AppSettings::instance().effectiveProjectDirectory();
        QString sanitizedTitle = PathManager::sanitizeForPath(m_template.seriesTitle);
        const QString safeEpisode = PathManager::sanitizeForPath(m_episodeNumberForSearch);
        baseDownloadPath = QString("%1/%2/Episode %3").arg(baseDir, sanitizedTitle, safeEpisode);
    }

    m_paths = new PathManager(baseDownloadPath, useOriginal);
    emit logMessage("Структура папок создана в: " + m_paths->basePath, LogCategory::APP);

    QString newPath = handleUserFile(filePath, m_paths->sourcesPath);
    if (newPath.isEmpty())
    {
        emit logMessage("Критическая ошибка: не удалось переместить указанный видеофайл.", LogCategory::APP,
                        LogLevel::Error);
        emit workflowAborted();
        return;
    }

    m_mkvFilePath = newPath;
    m_sourceFormat = detectSourceFormat(m_mkvFilePath);
    emit mkvPathUpdated(m_mkvFilePath);

    if (m_sourceFormat == SourceFormat::MP4)
    {
        emit logMessage("Работа с MP4 файлом, указанным вручную: " + m_mkvFilePath, LogCategory::APP);
        getMp4Info();
    }
    else
    {
        emit logMessage("Работа с MKV файлом, указанным вручную: " + m_mkvFilePath, LogCategory::APP);
        getMkvInfo();
    }
}

void WorkflowManager::onRssDownloaded(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    if (reply->error() != QNetworkReply::NoError)
    {
        emit logMessage("Ошибка сети (RSS): " + reply->errorString(), LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        reply->deleteLater();
        return;
    }
    emit logMessage("RSS-фид успешно скачан.", LogCategory::APP);
    parseRssAndDownload(reply->readAll());
    reply->deleteLater();
}

void WorkflowManager::parseRssAndDownload(const QByteArray& rssData)
{
    emit logMessage("Шаг 1.3: Поиск подходящих торрентов в RSS...", LogCategory::APP);
    QXmlStreamReader xml(rssData);
    QList<TorrentInfo> candidates;

    while (!xml.atEnd() && !xml.hasError())
    {
        xml.readNext();
        if (xml.isStartElement() && xml.name().toString() == "item")
        {
            QString currentTitle, currentLink;
            while (!xml.atEnd() && !xml.hasError() && !(xml.isEndElement() && xml.name().toString() == "item"))
            {
                xml.readNext();
                if (xml.isStartElement())
                {
                    if (xml.name().toString() == "title")
                        currentTitle = xml.readElementText();
                    else if (xml.name().toString() == "link")
                        currentLink = xml.readElementText();
                }
            }

            bool is1080p = currentTitle.contains("1080p", Qt::CaseInsensitive);
            bool isNotHevc = !currentTitle.contains("HEVC", Qt::CaseInsensitive);
            bool hasCorrectEpisode = currentTitle.contains(QString(" - %1 ").arg(m_episodeNumberForSearch));

            // Проверка по тегам из шаблона
            bool hasTags = m_template.releaseTags.isEmpty(); // Если тегов нет, считаем, что проверка пройдена
            if (!hasTags)
            {
                for (const QString& tag : m_template.releaseTags)
                {
                    if (currentTitle.contains(tag, Qt::CaseInsensitive))
                    {
                        hasTags = true;
                        break;
                    }
                }
            }

            if (is1080p && isNotHevc && hasCorrectEpisode && hasTags)
            {
                candidates.append({currentTitle, currentLink});
            }
        }
    }

    if (candidates.isEmpty())
    {
        emit logMessage("Не удалось найти подходящий торрент для серии " + m_episodeNumberForPost, LogCategory::APP);
        emit workflowAborted();
    }
    else if (candidates.size() == 1)
    {
        emit logMessage("Найден один подходящий торрент. Начинаем скачивание...", LogCategory::APP);
        m_magnetLink = candidates.first().magnetLink;
        m_torrentHash = getInfohashFromMagnet(m_magnetLink);
        checkExistingTorrents();
    }
    else
    {
        emit logMessage(
            QString("Найдено %1 подходящих торрентов. Требуется выбор пользователя...").arg(candidates.size()),
            LogCategory::APP);
        emit multipleTorrentsFound(candidates);
    }
}

void WorkflowManager::resumeWithSelectedTorrent(const TorrentInfo& selected)
{
    if (m_cancelled)
    {
        return;
    }
    if (selected.magnetLink.isEmpty())
    {
        emit logMessage("Выбор торрента был отменен пользователем. Процесс прерван.", LogCategory::APP);
        emit workflowAborted();
        return;
    }

    emit logMessage("Пользователь выбрал: " + selected.title, LogCategory::APP);
    m_magnetLink = selected.magnetLink;
    m_torrentHash = getInfohashFromMagnet(m_magnetLink);
    checkExistingTorrents();
}

QString WorkflowManager::getInfohashFromMagnet(const QString& magnetLink) const
{
    // Regex для поиска infohash v1 (40 hex-символов) или v2 (64 hex-символа)
    QRegularExpression re("xt=urn:(?:btih|btmh):([a-fA-F0-9]{40,64})");
    QRegularExpressionMatch match = re.match(magnetLink);
    if (match.hasMatch())
    {
        return match.captured(1).toLower();
    }
    return QString();
}

void WorkflowManager::startDownload(const QString& magnetLink)
{
    m_magnetLink = magnetLink;
    addTorrent(m_magnetLink);
}

void WorkflowManager::login()
{
    emit logMessage("Шаг 1.1: Аутентификация в qBittorrent Web UI...", LogCategory::QBITTORRENT);

    QUrl url(QString("%1:%2/api/v2/auth/login").arg(m_webUiHost).arg(m_webUiPort));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");

    QUrlQuery postData;
    postData.addQueryItem("username", m_webUiUser);
    postData.addQueryItem("password", m_webUiPassword);

    QNetworkReply* reply = m_netManager->post(request, postData.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onLoginFinished(reply); });
}

void WorkflowManager::onLoginFinished(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    // --- Блок 1: Попытка автозапуска qBittorrent ---
    // Срабатывает только если:
    // 1. Произошла ошибка отказа в соединении.
    // 2. Мы еще НЕ пытались запустить qBittorrent в этой сессии.
    if (reply->error() == QNetworkReply::ConnectionRefusedError && !m_qbtLaunchAttempted)
    {
        m_qbtLaunchAttempted = true;
        emit logMessage("Не удалось подключиться. Попытка запустить qBittorrent...", LogCategory::QBITTORRENT);

        QString qbtPath = AppSettings::instance().qbittorrentPath();
        if (qbtPath.isEmpty() || !QFileInfo::exists(qbtPath))
        {
            emit logMessage(
                "Путь к qbittorrent.exe не указан или неверен в настройках. Невозможно запустить автоматически.",
                LogCategory::APP);
            emit workflowAborted();
            reply->deleteLater();
            return;
        }

        // Запускаем qBittorrent в отдельном, независимом процессе
        bool started = QProcess::startDetached(qbtPath);

        if (!started)
        {
            emit logMessage("Не удалось запустить процесс qbittorrent.exe. Проверьте путь и права.", LogCategory::APP);
            emit workflowAborted();
            reply->deleteLater();
            return;
        }

        emit logMessage("qBittorrent запущен. Ожидание 5 секунд для инициализации...", LogCategory::QBITTORRENT);

        // Ждем 5 секунд, чтобы qBittorrent успел запуститься и инициализировать веб-сервер,
        // а затем пробуем залогиниться снова.
        QTimer::singleShot(5000, this,
                           [this]()
                           {
                               if (!m_cancelled)
                               {
                                   login();
                               }
                           });

        reply->deleteLater();
        return; // Прерываем выполнение текущего слота, ждем ответа от нового вызова login()
    }

    // --- Блок 2: Обработка всех остальных ошибок сети ---
    if (reply->error() != QNetworkReply::NoError)
    {
        QString errorMessage = "Ошибка сети (Login): " + reply->errorString();
        // Добавляем более понятное сообщение, если это все еще отказ в соединении (уже после попытки запуска)
        if (reply->error() == QNetworkReply::ConnectionRefusedError)
        {
            errorMessage = "Не удалось подключиться к qBittorrent. Убедитесь, что программа запущена, веб-интерфейс "
                           "включен и настройки в DubbingTool верны.";
        }
        emit logMessage(errorMessage, LogCategory::QBITTORRENT);
        emit workflowAborted();
        reply->deleteLater();
        return;
    }

    // --- Блок 3: Успешное завершение (код остается без изменений) ---
    QVariant cookieVariant = reply->header(QNetworkRequest::SetCookieHeader);
    if (cookieVariant.isValid())
    {
        m_cookies = cookieVariant.value<QList<QNetworkCookie>>();
        bool sidFound = false;
        for (const auto& cookie : m_cookies)
        {
            if (cookie.name() == "SID")
            {
                sidFound = true;
                break;
            }
        }
        if (sidFound)
        {
            emit logMessage("Аутентификация успешна. Проверка статуса в клиенте...", LogCategory::QBITTORRENT);
            downloadRss();
        }
        else
        {
            emit logMessage("Ошибка: SID cookie не получен. Проверьте логин/пароль в настройках.",
                            LogCategory::QBITTORRENT, LogLevel::Error);
            emit workflowAborted();
        }
    }
    else
    {
        emit logMessage("Ошибка: ответ на аутентификацию не содержит cookie.", LogCategory::QBITTORRENT,
                        LogLevel::Error);
        emit workflowAborted();
    }

    reply->deleteLater();
}

void WorkflowManager::checkExistingTorrents()
{
    QUrl url(QString("%1:%2/api/v2/torrents/info").arg(m_webUiHost).arg(m_webUiPort));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::CookieHeader, QVariant::fromValue(m_cookies));

    QNetworkReply* reply = m_netManager->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onTorrentListForHashCheckReceived(reply); });
}

void WorkflowManager::addTorrent(const QString& magnetLink)
{
    emit logMessage("Шаг 1.4: Добавление торрента через Web API...", LogCategory::APP);
    m_currentStep = Step::AddingTorrent;

    QUrl url(QString("%1:%2/api/v2/torrents/add").arg(m_webUiHost).arg(m_webUiPort));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::CookieHeader, QVariant::fromValue(m_cookies));

    QHttpMultiPart* multiPart = new QHttpMultiPart(QHttpMultiPart::FormDataType);

    QHttpPart urlsPart;
    urlsPart.setHeader(QNetworkRequest::ContentDispositionHeader, QVariant("form-data; name=\"urls\""));
    urlsPart.setBody(magnetLink.toUtf8());

    QHttpPart savePathPart;
    savePathPart.setHeader(QNetworkRequest::ContentDispositionHeader, QVariant("form-data; name=\"savepath\""));
    savePathPart.setBody(QDir(m_savePath).absolutePath().toUtf8());

    multiPart->append(urlsPart);
    multiPart->append(savePathPart);

    QNetworkReply* reply = m_netManager->post(request, multiPart);
    multiPart->setParent(reply);

    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onTorrentAdded(reply); });
}

void WorkflowManager::onTorrentAdded(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    if (reply->error() == QNetworkReply::NoError && reply->readAll().trimmed() == "Ok.")
    {
        emit logMessage("Торрент успешно добавлен в qBittorrent. Начинаем поиск хеша...", LogCategory::APP);
        findTorrentHashAndStartPolling();
    }
    else
    {
        emit logMessage("Ошибка добавления торрента: " + reply->errorString(), LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
    }
    reply->deleteLater();
}

void WorkflowManager::findTorrentHashAndStartPolling()
{
    m_hashFindAttempts = 0;
    connect(m_hashFindTimer, &QTimer::timeout, this, &WorkflowManager::onHashFindAttempt);
    onHashFindAttempt();
}

void WorkflowManager::onHashFindAttempt()
{
    if (m_cancelled)
    {
        m_hashFindTimer->stop();
        return;
    }
    if (m_hashFindAttempts >= MAX_HASH_FIND_ATTEMPTS)
    {
        emit logMessage("Ошибка: не удалось найти хеш торрента после нескольких попыток.", LogCategory::APP,
                        LogLevel::Error);
        m_hashFindTimer->stop();
        disconnect(m_hashFindTimer, &QTimer::timeout, this, &WorkflowManager::onHashFindAttempt);
        emit workflowAborted();
        return;
    }

    m_hashFindAttempts++;
    emit logMessage(QString("Шаг 1.5: Поиск хеша торрента (попытка %1)...").arg(m_hashFindAttempts), LogCategory::APP);

    QUrl url(QString("%1:%2/api/v2/torrents/info").arg(m_webUiHost).arg(m_webUiPort));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::CookieHeader, QVariant::fromValue(m_cookies));

    QNetworkReply* reply = m_netManager->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onTorrentListReceived(reply); });

    // Если это не первая попытка, таймер уже запущен. Если первая, запускаем его.
    if (!m_hashFindTimer->isActive())
    {
        m_hashFindTimer->start(HASH_FIND_INTERVAL_MS);
    }
}

void WorkflowManager::onTorrentListReceived(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    if (reply->error() != QNetworkReply::NoError)
    {
        emit logMessage("Ошибка сети при получении списка торрентов: " + reply->errorString(), LogCategory::APP,
                        LogLevel::Error);
        // Не прерываемся, таймер сделает следующую попытку
        reply->deleteLater();
        return;
    }

    QJsonArray torrents = QJsonDocument::fromJson(reply->readAll()).array();
    QString absoluteSavePath = QDir(m_savePath).absolutePath();

    for (const QJsonValue& value : torrents)
    {
        QJsonObject torrent = value.toObject();
        // Сверяем пути, предварительно нормализовав их
        if (QDir(torrent["save_path"].toString()).absolutePath() == absoluteSavePath)
        {
            m_torrentHash = torrent["hash"].toString();
            emit logMessage("Хеш торрента успешно найден: " + m_torrentHash, LogCategory::APP);

            m_hashFindTimer->stop();
            disconnect(m_hashFindTimer, &QTimer::timeout, this, &WorkflowManager::onHashFindAttempt);

            startPolling();
            reply->deleteLater();
            return;
        }
    }
    emit logMessage("Хеш пока не найден, ждем следующей попытки...", LogCategory::APP);
    reply->deleteLater();
}

void WorkflowManager::onTorrentListForHashCheckReceived(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    if (reply->error() != QNetworkReply::NoError)
    {
        emit logMessage("Ошибка сети при проверке торрентов: " + reply->errorString(), LogCategory::QBITTORRENT,
                        LogLevel::Error);
        emit logMessage("Не удалось проверить статус, переход к скачиванию нового.", LogCategory::APP);
        startDownload(m_magnetLink);
        reply->deleteLater();
        return;
    }

    QJsonArray torrents = QJsonDocument::fromJson(reply->readAll()).array();
    QJsonObject foundTorrent;
    for (const QJsonValue& value : torrents)
    {
        QJsonObject torrent = value.toObject();
        if (torrent["hash"].toString() == m_torrentHash)
        {
            foundTorrent = torrent;
            break;
        }
    }

    // --- Сценарий А: Торрент НАЙДЕН в клиенте по хешу ---
    if (!foundTorrent.isEmpty())
    {
        double progress = foundTorrent["progress"].toDouble();
        QString state = foundTorrent["state"].toString();
        emit logMessage(QString("Торрент уже существует в клиенте (Состояние: %1, Прогресс: %2%).")
                            .arg(state)
                            .arg(progress * 100, 0, 'f', 1),
                        LogCategory::APP);

        if (state == "missingFiles" || state == "error")
        {
            emit logMessage(
                "Состояние торрента проблемное. Удаляем его из клиента (без файлов) и начинаем скачивание заново.",
                LogCategory::APP);
            deleteTorrentAndRedownload();
            reply->deleteLater();
            return;
        }

        if (progress >= 1.0)
        {
            emit logMessage("Торрент уже скачан. Переходим к обработке.", LogCategory::APP);
            m_savePath = foundTorrent["save_path"].toString();
            m_mkvFilePath = findMkvFileInSavePath();
            if (m_mkvFilePath.isEmpty())
            {
                emit logMessage("Ошибка: торрент скачан, но MKV-файл не найден в его папке. Проверьте содержимое: " +
                                    m_savePath,
                                LogCategory::APP, LogLevel::Error);
                emit workflowAborted();
            }
            else
            {
                getMkvInfo();
            }
        }
        else
        {
            emit logMessage("Торрент не докачан. Возобновляем отслеживание.", LogCategory::APP);
            startPolling();
        }

        // --- Сценарий Б: Торрент НЕ НАЙДЕН в клиенте ---
    }
    else
    {
        emit logMessage("Торрент не найден в клиенте. Проверяем диск (в целевой папке)...", LogCategory::APP);
        m_savePath = m_paths->sourcesPath;
        m_mkvFilePath = findMkvFileInSavePath();
        if (!m_mkvFilePath.isEmpty())
        {
            emit logMessage("Найден готовый файл на диске. Переходим к обработке.", LogCategory::APP);
            getMkvInfo();
        }
        else
        {
            emit logMessage("Ничего не найдено. Начинаем скачивание.", LogCategory::APP);
            startDownload(m_magnetLink);
        }
    }

    reply->deleteLater();
}

QString WorkflowManager::findMkvFileInSavePath()
{
    QDir dir(m_savePath);
    if (!dir.exists())
        return QString();

    dir.setNameFilters({"*.mkv"});
    QFileInfoList list = dir.entryInfoList(QDir::Files, QDir::Name);

    for (const QFileInfo& fileInfo : list)
    {
        if (!fileInfo.fileName().startsWith("[DUB"))
        {
            return fileInfo.absoluteFilePath();
        }
    }
    return QString();
}

void WorkflowManager::deleteTorrentAndRedownload()
{
    emit logMessage("Удаление некорректного торрента из qBittorrent...", LogCategory::QBITTORRENT);

    QUrl url(QString("%1:%2/api/v2/torrents/delete").arg(m_webUiHost).arg(m_webUiPort));
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::CookieHeader, QVariant::fromValue(m_cookies));
    request.setHeader(QNetworkRequest::ContentTypeHeader, "application/x-www-form-urlencoded");

    QUrlQuery postData;
    postData.addQueryItem("hashes", m_torrentHash);
    postData.addQueryItem("deleteFiles", "false");

    QNetworkReply* reply = m_netManager->post(request, postData.toString(QUrl::FullyEncoded).toUtf8());
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onTorrentDeleted(reply); });
}

void WorkflowManager::onTorrentDeleted(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    if (reply->error() == QNetworkReply::NoError)
    {
        emit logMessage("Старый торрент успешно удален.", LogCategory::QBITTORRENT);
    }
    else
    {
        emit logMessage("Не удалось удалить старый торрент: " + reply->errorString(), LogCategory::QBITTORRENT);
    }
    startDownload(m_magnetLink);
    reply->deleteLater();
}

void WorkflowManager::startPolling()
{
    m_currentStep = Step::Polling;
    emit logMessage("Начинаем отслеживание прогресса скачивания...", LogCategory::APP);
    emit progressUpdated(0, "Скачивание торрента");
    m_progressTimer->disconnect();
    connect(m_progressTimer, &QTimer::timeout, this, &WorkflowManager::onPollingTimerTimeout);
    onPollingTimerTimeout();
    m_progressTimer->start(500);
}

void WorkflowManager::onPollingTimerTimeout()
{
    if (m_cancelled)
    {
        m_progressTimer->stop();
        return;
    }
    QUrl url(QString("%1:%2/api/v2/torrents/info").arg(m_webUiHost).arg(m_webUiPort));
    QUrlQuery query;
    query.addQueryItem("filter", "all");
    query.addQueryItem("hashes", m_torrentHash);
    url.setQuery(query);

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::CookieHeader, QVariant::fromValue(m_cookies));

    QNetworkReply* reply = m_netManager->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onTorrentProgressReceived(reply); });
}

void WorkflowManager::onTorrentProgressReceived(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        m_progressTimer->stop();
        reply->deleteLater();
        return;
    }
    if (reply->error() != QNetworkReply::NoError)
    {
        reply->deleteLater();
        return;
    }

    QJsonArray torrents = QJsonDocument::fromJson(reply->readAll()).array();
    if (torrents.isEmpty())
    {
        reply->deleteLater();
        return;
    }

    QJsonObject torrent = torrents[0].toObject();
    double progress = torrent["progress"].toDouble();
    int percentage = static_cast<int>(progress * 100);

    emit progressUpdated(percentage);

    if (progress >= 1.0)
    {
        m_progressTimer->stop();
        emit logMessage("Скачивание завершено (100%).", LogCategory::APP);
        getTorrentFiles();
    }
    reply->deleteLater();
}

void WorkflowManager::getTorrentFiles()
{
    emit logMessage("Шаг 1.6: Получение списка файлов в торренте...", LogCategory::APP);
    QUrl url(QString("%1:%2/api/v2/torrents/files").arg(m_webUiHost).arg(m_webUiPort));
    QUrlQuery query;
    query.addQueryItem("hash", m_torrentHash);
    url.setQuery(query);

    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::CookieHeader, QVariant::fromValue(m_cookies));
    QNetworkReply* reply = m_netManager->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onTorrentFilesReceived(reply); });
}

void WorkflowManager::onTorrentFilesReceived(QNetworkReply* reply)
{
    if (m_cancelled)
    {
        reply->deleteLater();
        return;
    }
    if (reply->error() != QNetworkReply::NoError)
    {
        emit logMessage("Ошибка сети при получении файлов торрента: " + reply->errorString(), LogCategory::QBITTORRENT,
                        LogLevel::Error);
        emit workflowAborted();
        reply->deleteLater();
        return;
    }

    QJsonArray files = QJsonDocument::fromJson(reply->readAll()).array();
    qint64 maxSize = 0;
    QString mainFileName;

    for (const QJsonValue& val : files)
    {
        QJsonObject file = val.toObject();
        QString name = file["name"].toString();
        if (name.endsWith(".mkv") && file["size"].toInteger() > maxSize)
        {
            maxSize = file["size"].toInteger();
            mainFileName = name;
        }
    }

    if (mainFileName.isEmpty())
    {
        emit logMessage("Ошибка: не удалось найти .mkv файл в торренте.", LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
    }
    else
    {
        m_mkvFilePath = m_paths->sourceMkv(mainFileName);
        emit logMessage("Найден основной файл: " + m_mkvFilePath, LogCategory::APP);
        getMkvInfo();
    }
    reply->deleteLater();
}

void WorkflowManager::getMkvInfo()
{
    prepareUserFiles();

    m_sourceFormat = SourceFormat::MKV;
    emit logMessage("Шаг 2: Получение информации о файле MKV...", LogCategory::APP);

    m_currentStep = Step::GettingMkvInfo;

    QByteArray jsonData;
    bool success = m_processManager->executeAndWait(m_mkvmergePath, {"-J", m_mkvFilePath}, jsonData);

    if (success)
    {
        QJsonDocument doc = QJsonDocument::fromJson(jsonData);
        QJsonObject root = doc.object();
        QJsonArray tracks = root["tracks"].toArray();
        qint64 containerDurationNs = 0;
        if (root.contains("container"))
        {
            const QJsonObject containerProps = root["container"].toObject()["properties"].toObject();
            containerDurationNs = parseJsonNanosecondsDuration(containerProps.value(QStringLiteral("duration")));
        }
        qint64 maxVideoTrackDurationNs = 0;
        for (const QJsonValue& val : tracks)
        {
            const QJsonObject track = val.toObject();
            if (track["type"].toString() != QStringLiteral("video"))
            {
                continue;
            }
            const QJsonObject props = track["properties"].toObject();
            const qint64 trackDurNs = parseJsonNanosecondsDuration(props.value(QStringLiteral("duration")));
            if (trackDurNs > maxVideoTrackDurationNs)
            {
                maxVideoTrackDurationNs = trackDurNs;
            }
        }
        const qint64 mergedDurationNs = qMax(containerDurationNs, maxVideoTrackDurationNs);
        if (mergedDurationNs > 0)
        {
            m_sourceDurationS = qMax(static_cast<qint64>(1), mergedDurationNs / 1000000000LL);
        }
        else
        {
            m_sourceDurationS = 0;
        }

        QMap<QString, QString> languageAliases;
        languageAliases["zho"] = "zh";
        languageAliases["chi"] = "zh";
        languageAliases["cmn"] = "zh";
        languageAliases["kor"] = "ko";
        languageAliases["jpn"] = "ja";
        languageAliases["jp"] = "ja";
        languageAliases["eng"] = "en";

        m_foundAudioTracks.clear();
        for (const QJsonValue& val : tracks)
        {
            QJsonObject track = val.toObject();
            QJsonObject props = track["properties"].toObject();
            QString codecId = props["codec_id"].toString();

            QString trackLanguage = props["language"].toString();
            QString templateLanguage = m_template.originalLanguage;

            bool languageMatch = false;
            if (!trackLanguage.isEmpty() && !templateLanguage.isEmpty())
            {
                // 1. Прямое совпадение (например, "jpn" == "jpn")
                // 2. Проверка по карте псевдонимов (например, trackLanguage="zho", templateLanguage="zh")
                // 3. "Фоллбэк" на startsWith (например, "jpn".startsWith("jp"))
                languageMatch = (trackLanguage == templateLanguage) ||
                                (languageAliases.contains(trackLanguage) &&
                                 languageAliases.value(trackLanguage) == templateLanguage) ||
                                trackLanguage.startsWith(templateLanguage);
            }

            if (track["type"].toString() == "video" && m_videoTrack.id == -1)
            {
                m_videoTrack.id = track["id"].toInt();
                m_videoTrack.codecId = codecId;
                m_videoTrack.extension = getExtensionForCodec(codecId);
            }
            else if (track["type"].toString() == "audio" && languageMatch)
            {
                AudioTrackInfo info;
                info.id = track["id"].toInt();
                info.codec = codecId;
                info.language = trackLanguage;
                info.name = props["track_name"].toString();
                m_foundAudioTracks.append(info);
            }
            else if (track["type"].toString() == "subtitles" && props["language"].toString() == "rus" &&
                     m_subtitleTrack.id == -1)
            {
                m_subtitleTrack.id = track["id"].toInt();
                m_subtitleTrack.codecId = codecId;
                m_subtitleTrack.extension = getExtensionForCodec(codecId);
            }
        }

        if (m_foundAudioTracks.isEmpty())
        {
            emit logMessage("Предупреждение: не найдено ни одной аудиодорожки на языке '" +
                                m_template.originalLanguage + "'. Оригинал не будет добавлен в сборку.",
                            LogCategory::APP, LogLevel::Warning);
        }
        else if (m_foundAudioTracks.size() == 1)
        {
            const auto& track = m_foundAudioTracks.first();
            m_originalAudioTrack.id = track.id;
            m_originalAudioTrack.codecId = track.codec;
            m_originalAudioTrack.extension = getExtensionForCodec(track.codec);
            emit logMessage(QString("Найдена одна оригинальная аудиодорожка (ID: %1).").arg(track.id),
                            LogCategory::APP);
        }
        else
        {
            emit logMessage(QString("Найдено %1 оригинальных аудиодорожек. Требуется выбор пользователя...")
                                .arg(m_foundAudioTracks.size()),
                            LogCategory::APP);
            emit multipleAudioTracksFound(m_foundAudioTracks);
            return;
        }

        loadChaptersForWorkflow();

        if (m_template.chaptersEnabled && m_chapterMarkers.isEmpty() && !m_skipChaptersForWorkflow)
        {
            m_chapterContinueKind = ChapterContinueKind::AfterMkvProbe;
            m_pendingMkvInfoRoot = root;
            m_wasUserInputRequested = true;
            m_lastStepBeforeRequest = Step::GettingMkvInfo;
            UserInputRequest req;
            req.chaptersRequired = true;
            req.chaptersReason =
                QStringLiteral("Для релиза ожидаются главы, но в контейнере не найдено и на главной странице не "
                               "указан файл XML. Укажите путь к файлу глав или выберите сборку без глав.");
            emit userInputRequired(req);
            return;
        }

        if (root.contains("attachments"))
        {
            extractAttachments(root["attachments"].toArray());
        }
        else
        {
            emit logMessage("Вложений в файле не найдено.", LogCategory::APP);
            m_currentStep = Step::ExtractingAttachments; // Имитируем завершение этого шага
            QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                      Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
        }
    }
    else
    {
        emit logMessage("Не удалось получить информацию о файле. Процесс остановлен.", LogCategory::APP);
        workflowAborted();
    }
}

void WorkflowManager::extractTracks()
{
    emit logMessage("Шаг 4: Извлечение дорожек (ffmpeg)...", LogCategory::APP);
    m_currentStep = Step::ExtractingTracks;

    if (m_videoTrack.id == -1)
    {
        emit logMessage("Критическая ошибка: в файле отсутствует видеодорожка. Извлечение невозможно.",
                        LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    QStringList args;
    args << "-y" << "-i" << m_mkvFilePath;

    QString videoOutPath = m_paths->extractedVideo(m_videoTrack.extension);
    args << "-map" << QString("0:%1").arg(m_videoTrack.id) << "-c:v" << "copy" << "-map_chapters" << "-1"
         << videoOutPath;

    if (m_originalAudioTrack.id != -1)
    {
        QString audioExtension = (m_sourceFormat == SourceFormat::MP4) ? "m4a" : "mka";
        QString audioOutPath = m_paths->extractedAudio(audioExtension);
        args << "-map" << QString("0:%1").arg(m_originalAudioTrack.id) << "-c:a" << "copy" << "-map_chapters" << "-1"
             << audioOutPath;
    }

    if (m_sourceFormat == SourceFormat::MKV && m_template.sourceHasSubtitles && m_overrideSubsPath.isEmpty() &&
        m_subtitleTrack.id != -1)
    {
        QString subsOutPath = m_paths->extractedSubs(m_subtitleTrack.extension);
        args << "-map" << QString("0:%1").arg(m_subtitleTrack.id) << "-c:s" << "copy" << "-map_chapters" << "-1"
             << subsOutPath;
    }
    else if (!m_overrideSubsPath.isEmpty())
    {
        emit logMessage("Пропускаем извлечение встроенных субтитров, так как указаны внешние файлы.", LogCategory::APP);
    }
    else if (m_sourceFormat == SourceFormat::MP4 && m_template.sourceHasSubtitles)
    {
        emit logMessage(
            "Предупреждение: MP4 файл не содержит субтитров формата ASS. Укажите субтитры через 'Свои субтитры'.",
            LogCategory::APP, LogLevel::Warning);
    }

    if (m_sourceDurationS <= 0)
    {
        const QString ffprobePath = AppSettings::instance().ffprobePath();
        if (!ffprobePath.isEmpty() && QFileInfo::exists(ffprobePath))
        {
            QByteArray durationOut;
            const QStringList probeArgs = {"-v",  "quiet",   "-show_entries", "format=duration",
                                           "-of", "csv=p=0", m_mkvFilePath};
            const bool probed = m_processManager->executeAndWait(ffprobePath, probeArgs, durationOut);
            if (probed && !durationOut.isEmpty())
            {
                bool ok = false;
                const double seconds = QString::fromUtf8(durationOut).trimmed().toDouble(&ok);
                if (ok && seconds > 0.0)
                {
                    m_sourceDurationS = qMax(static_cast<qint64>(1), static_cast<qint64>(std::llround(seconds)));
                    emit logMessage(
                        QStringLiteral("Source duration for progress (ffprobe): %1 s").arg(m_sourceDurationS),
                        LogCategory::DEBUG);
                }
            }
        }
    }

    emit progressUpdated(-1, "Извлечение дорожек (ffmpeg)");
    m_processManager->startProcess(m_ffmpegPath, args);
}

void WorkflowManager::onBitrateCheckResponse(bool accepted, const QString& pass1, const QString& pass2)
{
    if (m_cancelled)
    {
        return;
    }
    if (m_activeRenderHelper)
    {
        m_activeRenderHelper->onDialogFinished(accepted, pass1, pass2);
    }
}

void WorkflowManager::cancelOperation()
{
    if (m_cancelled)
    {
        return;
    }
    m_cancelled = true;
    emit logMessage("Получена команда на отмену операции...", LogCategory::APP);

    if (m_progressTimer != nullptr && m_progressTimer->isActive())
    {
        m_progressTimer->stop();
    }
    if (m_hashFindTimer != nullptr && m_hashFindTimer->isActive())
    {
        m_hashFindTimer->stop();
    }
    if (m_didLaunchNugen)
    {
        AudioProcessor::terminateNugenAmbProcess();
        m_didLaunchNugen = false;
    }
    if (m_activeRenderHelper)
    {
        m_activeRenderHelper->disconnect();
        m_activeRenderHelper->deleteLater();
        m_activeRenderHelper.clear();
    }

    if (m_processManager != nullptr)
    {
        m_processManager->killProcess();
    }

    emit logMessage("Операция отменена пользователем.", LogCategory::APP);
    emit workflowAborted();
}

void WorkflowManager::onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus)
{
    if (m_cancelled || ((m_processManager != nullptr) && m_processManager->wasKilled()))
    {
        if (m_progressTimer != nullptr && m_progressTimer->isActive())
        {
            m_progressTimer->stop();
        }
        return;
    }

    // mkvmerge returns exit code 1 for warnings, which is still a success.
    bool isMkvmergeStep = (m_currentStep == Step::AssemblingMkv || m_currentStep == Step::AssemblingSrtMaster);
    bool isMkvmergeWarning = (exitCode == 1 && isMkvmergeStep && exitStatus == QProcess::NormalExit);

    bool isFfmpegStep = (m_currentStep == Step::ConvertingAudio);
    bool isFfmpegExitCrash = (isFfmpegStep && (exitCode == -1073741819 || static_cast<uint>(exitCode) == 0xC0000005));

    if (isFfmpegExitCrash)
    {
        // Дополнительная проверка: если файл существует и не пустой, считаем это успехом
        QFileInfo checkFile(m_audioConversionCurrentOutputPath);
        if (checkFile.exists() && checkFile.size() > 0)
        {
            emit logMessage("FFmpeg завершился с ошибкой доступа при закрытии, но файл корректен. Продолжаем...",
                            LogCategory::APP);
            // Подменяем переменные, чтобы логика ниже пропустила этот шаг как успешный
            exitCode = 0;
            exitStatus = QProcess::NormalExit;
        }
    }

    if ((exitCode != 0 && !isMkvmergeWarning) || exitStatus != QProcess::NormalExit)
    {
        if (m_progressTimer != nullptr && m_progressTimer->isActive())
        {
            m_progressTimer->stop();
        }
        emit logMessage("Ошибка выполнения дочернего процесса. Рабочий процесс остановлен.", LogCategory::APP,
                        LogLevel::Error);
        emit workflowAborted();
        return;
    }

    switch (m_currentStep)
    {
    case Step::ExtractingAttachments:
    {
        emit logMessage("Извлечение вложений завершено.", LogCategory::APP);
        if (m_sourceFormat == SourceFormat::MP4)
        {
            extractTracksMp4();
        }
        else
        {
            extractTracks();
        }
        break;
    }
    case Step::ExtractingTracks:
    {
        emit logMessage("Извлечение дорожек завершено.", LogCategory::APP);
        emit progressUpdated(100);
        // --- Шаг 4.5: Автозамены и пауза для ручной правки ---
        QString extractedSubsPath = m_paths->extractedSubs("ass");
        if (QFileInfo::exists(extractedSubsPath))
        {
            m_assProcessor->applySubstitutions(extractedSubsPath, m_template.substitutions);
            if (m_template.pauseForSubEdit)
            {
                emit logMessage("Процесс приостановлен. Ожидание ручного редактирования субтитров...",
                                LogCategory::APP);
                emit pauseForSubEditRequest(extractedSubsPath);
                return;
            }
        }
        audioPreparation();
        break;
    }
    case Step::NormalizingAudio:
    {
        emit logMessage("Нормализация аудио завершена.", LogCategory::APP);
        if (m_didLaunchNugen)
        {
            emit logMessage("Закрытие NUGEN Audio AMB...", LogCategory::APP);
            AudioProcessor::terminateNugenAmbProcess();
            m_didLaunchNugen = false;
        }

        QString finalPath;
        QString errorString;
        if (AudioProcessor::finalizeNugenFiles(m_originalAudioPathBeforeNormalization, finalPath, &errorString))
        {
            emit logMessage("Нормализованный файл сохранен как: " + finalPath, LogCategory::APP);
            if (m_lastStepBeforeRequest == Step::AssemblingSrtMaster)
            {
                m_wavForSrtMasterPath = finalPath;
            }
            else
            {
                m_mainRuAudioPath = finalPath;
                emit audioPathUpdated(m_mainRuAudioPath);
            }
            m_wasNormalizationPerformed = true;
        }
        else
        {
            emit logMessage("ОШИБКА: " + errorString, LogCategory::APP, LogLevel::Error);
            emit workflowAborted();
            return;
        }
        processSubtitles();
        break;
    }
    case Step::AssemblingSrtMaster:
    {
        emit logMessage("Мастер-копия с SRT успешно собрана.", LogCategory::APP);
        convertAudioIfNeeded();
        break;
    }
    case Step::ConvertingAudio:
    {
        m_progressTimer->stop();
        QFile::remove(m_ffmpegProgressFile);
        if (m_audioConversionNeedsSecondPass)
        {
            m_audioConversionNeedsSecondPass = false;
            m_audioConversionCurrentOutputPath = m_finalAudioMp4Path;

            QStringList args;
            if (m_audioSecondPassCopyFromMka && QFileInfo::exists(m_finalAudioPath))
            {
                m_audioSecondPassCopyFromMka = false;
                emit logMessage(
                    QStringLiteral("Конвертация аудио для MKV завершена. Безпотерьный перенос MKA -> M4A (-c:a copy) "
                                   "для MP4 с сохранением праймера..."),
                    LogCategory::APP);
                args = AudioProcessor::buildConversionArgs(m_finalAudioPath, m_audioConversionCurrentOutputPath,
                                                           QStringLiteral("copy"));
            }
            else
            {
                m_audioSecondPassCopyFromMka = false;
                emit logMessage("Конвертация аудио для MKV завершена. Запуск отдельной конвертации для MP4...",
                                LogCategory::APP);
                args = AudioProcessor::buildConversionArgs(m_mainRuAudioPath, m_audioConversionCurrentOutputPath,
                                                           QStringLiteral("aac"), AppSettings::kDefaultAudioBitrateKbps,
                                                           m_ffmpegProgressFile, 2, 48000);
                m_progressTimer->disconnect();
                connect(m_progressTimer, &QTimer::timeout, this, &WorkflowManager::onAudioConversionProgress);
                m_progressTimer->start(500);
            }
            m_processManager->startProcess(m_ffmpegPath, args);
            break;
        }

        emit logMessage("Конвертация аудио успешно завершена.", LogCategory::APP);
        emit progressUpdated(100);
        m_audioConversionCurrentOutputPath.clear();
        assembleMkv(m_finalAudioPath);
        break;
    }
    case Step::AssemblingMkv:
    {
        emit logMessage("Финальный MKV файл успешно собран.", LogCategory::APP);
        if (!m_finalMkvPath.isEmpty() && QFileInfo::exists(m_finalMkvPath))
        {
            const AudioSyncVerifyResult syncRes = AudioProcessor::verifyMkvAudioSync(m_finalMkvPath, m_processManager);
            for (const QString& warn : syncRes.warnings)
            {
                emit logMessage(warn, LogCategory::APP, LogLevel::Warning);
            }
        }
        if (AppSettings::instance().deleteTempFiles())
        {
            emit logMessage("Удаление временных файлов...", LogCategory::APP);
            QString videoPath = m_paths->extractedVideo(m_videoTrack.extension);
            QString audioPath = m_paths->extractedAudio(m_sourceFormat == SourceFormat::MP4 ? "m4a" : "mka");
            if (m_sourceFormat == SourceFormat::MP4)
            {
                QFile::remove(m_paths->extractedAudio("mka"));
            }
            bool videoRemoved = QFile::remove(videoPath);
            bool audioRemoved = QFile::remove(audioPath);
            if (videoRemoved)
            {
                emit logMessage(" -> Временное видео удалено: " + videoPath, LogCategory::APP);
            }
            if (audioRemoved)
            {
                emit logMessage(" -> Временное аудио удалено: " + audioPath, LogCategory::APP);
            }
        }

        emit mkvFileReady(m_finalMkvPath);
        renderMp4();
        break;
    }
    case Step::RenderingMp4Pass1:
    {
        if (exitCode != 0)
        {
            emit logMessage("Ошибка рендера. Рабочий процесс остановлен.", LogCategory::APP, LogLevel::Error);
            emit workflowAborted();
            return;
        }

        if (m_renderPreset.isTwoPass())
        {
            emit logMessage("Первый проход рендера успешно завершен. Запуск второго прохода.", LogCategory::APP);
            m_currentStep = Step::RenderingMp4Pass2;
            emit progressUpdated(50, "Рендер MP4 (проход 2/2)");
            runRenderPass(m_currentStep);
        }
        else
        {
            emit logMessage("Рендер MP4 успешно завершен (один проход).", LogCategory::APP);
            RenderHelper* helper = new RenderHelper(m_renderPreset, m_tempVideoMp4Path, m_processManager, this);
            m_activeRenderHelper = helper;
            connect(helper, &RenderHelper::logMessage, this, &WorkflowManager::logMessage);
            connect(helper, &RenderHelper::finished, this, &WorkflowManager::onBitrateCheckFinished);
            connect(helper, &RenderHelper::showDialogRequest, this, &WorkflowManager::bitrateCheckRequest);
            helper->startCheck();
        }
        break;
    }
    case Step::RenderingMp4Pass2:
    {
        if (exitCode != 0)
        {
            emit logMessage("Ошибка второго прохода рендера. Рабочий процесс остановлен.", LogCategory::APP,
                            LogLevel::Error);
            emit workflowAborted();
            return;
        }

        emit logMessage("Второй проход и рендер MP4 успешно завершены.", LogCategory::APP);
        RenderHelper* helper = new RenderHelper(m_renderPreset, m_tempVideoMp4Path, m_processManager, this);
        m_activeRenderHelper = helper;
        connect(helper, &RenderHelper::logMessage, this, &WorkflowManager::logMessage);
        connect(helper, &RenderHelper::finished, this, &WorkflowManager::onBitrateCheckFinished);
        connect(helper, &RenderHelper::showDialogRequest, this, &WorkflowManager::bitrateCheckRequest);
        helper->startCheck();
        break;
    }
    case Step::RenderingMp4Audio:
    {
        emit logMessage("MP4 mux: аудиопроход завершен.", LogCategory::APP);
        m_mp4AudioReady = true;
        m_currentStep = Step::MuxingMp4;
        if (!runMp4MuxWithMp4Box())
        {
            emit workflowAborted();
        }
        break;
    }
    case Step::MuxingMp4:
    {
        emit logMessage("MP4 mux через MP4Box завершен.", LogCategory::APP);
        if (!m_outputMp4Path.isEmpty() && QFileInfo::exists(m_outputMp4Path))
        {
            const AudioSyncVerifyResult syncRes = AudioProcessor::verifyMp4AudioSync(m_outputMp4Path, m_processManager);
            for (const QString& warn : syncRes.warnings)
            {
                emit logMessage(warn, LogCategory::APP, LogLevel::Warning);
            }
        }
        QFile::remove(m_tempVideoMp4Path);
        QFile::remove(m_tempAudioForMp4Path);
        QFile::remove(m_tempMp4ChaptersTxtPath);
        finishWorkflow();
        break;
    }
    default:
        break;
    }
}

void WorkflowManager::finishWorkflow()
{
    const qint64 durationNs =
        m_sourceDurationS > 0 ? static_cast<qint64>(static_cast<double>(m_sourceDurationS) * 1e9) : 0;
    emit chapterMarkersReady(m_chapterMarkers, durationNs);
    maybeApplyChaptersToFinalMp4();
    emit logMessage("Все шаги автоматического процесса выполнены.", LogCategory::APP);
    emit filesReady(m_finalMkvPath, m_outputMp4Path);
    // Сигнал workflowAborted теперь используется только для ошибок или принудительной отмены.
    // Для штатного завершения используем сигнал finished.
    // В MainWindow слот finishWorkerProcess обрабатывает оба.
    emit finished({}, {}, "", "");
}

void WorkflowManager::audioPreparation()
{
    m_currentStep = Step::AudioPreparation;
    emit progressUpdated(-1, "Подготовка данных");

    UserInputRequest request;
    if (m_mainRuAudioPath.isEmpty())
    {
        request.audioFileRequired = true;
    }

    bool mainAudioIsWav = m_mainRuAudioPath.endsWith(".wav", Qt::CaseInsensitive);
    if (m_template.createSrtMaster && !mainAudioIsWav && m_wavForSrtMasterPath.isEmpty())
    {
        request.audioFileRequired = true;
        request.isWavRequired = true;
    }

    const bool needUserInput = request.isValid();

    if (needUserInput)
    {
        emit logMessage("Недостаточно данных. Запрос у пользователя...", LogCategory::APP);
        m_lastStepBeforeRequest = Step::AudioPreparation;
        emit progressUpdated(-1, "Запрос данных у пользователя");
        emit userInputRequired(request);
        return;
    }

    if (!m_isNormalizationEnabled || m_wasNormalizationPerformed)
    {
        processSubtitles();
        return;
    }

    QString nugenPath = AppSettings::instance().nugenAmbPath();
    if (nugenPath.isEmpty())
    {
        processSubtitles();
        return;
    }

    QString targetWavPath;
    if (!m_wavForSrtMasterPath.isEmpty())
    {
        targetWavPath = m_wavForSrtMasterPath;
        m_lastStepBeforeRequest = Step::AssemblingSrtMaster;
    }
    else if (mainAudioIsWav)
    {
        targetWavPath = m_mainRuAudioPath;
        m_lastStepBeforeRequest = Step::AudioPreparation;
    }

    if (targetWavPath.isEmpty())
    {
        processSubtitles();
        return;
    }
    emit logMessage("Шаг 5: Подготовка аудио...", LogCategory::APP);

    m_currentStep = Step::NormalizingAudio;
    QFileInfo nugenInfo(nugenPath);
    QString ambCmdPath = nugenInfo.dir().filePath("AMBCmd.exe");

    if (!QFileInfo::exists(ambCmdPath))
    {
        emit logMessage("Ошибка: AMBCmd.exe не найден. Шаг нормализации пропущен.", LogCategory::APP, LogLevel::Error);
        processSubtitles();
        return;
    }

    emit logMessage("Запуск GUI NUGEN AMB в фоновом режиме...", LogCategory::APP);
    emit progressUpdated(-1, "Запуск NUGEN Audio AMB");
    QProcess::startDetached(nugenPath);
    m_didLaunchNugen = true;

    m_originalAudioPathBeforeNormalization = targetWavPath;
    QString tempInputPath;
    if (!AudioProcessor::prepareNugenFiles(targetWavPath, tempInputPath))
    {
        emit logMessage("ОШИБКА: Не удалось скопировать временный аудиофайл.", LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    emit logMessage("Аудиофайл переименован в temp_audio_for_nugen.wav для безопасной обработки.", LogCategory::APP);

    QTimer::singleShot(3000, this,
                       [this, ambCmdPath, tempInputPath]()
                       {
                           if (m_cancelled)
                           {
                               return;
                           }
                           emit logMessage("Запуск AMBCmd для обработки файла: " + tempInputPath, LogCategory::APP);
                           emit progressUpdated(-1, "Нормализация аудиофайла");
                           m_processManager->startProcess(ambCmdPath, {"-a", tempInputPath});
                       });
}

void WorkflowManager::findFontsInProcessedSubs()
{
    m_currentStep = Step::FindingFonts;
    emit logMessage("Шаг 7: Поиск шрифтов в обработанных субтитрах...", LogCategory::APP);
    emit progressUpdated(-1, "Поиск шрифтов");

    QStringList subFilesToCheck;
    QString fullSubsPath = m_paths->processedFullSubs();
    QString signsSubsPath = m_paths->processedSignsSubs();

    if (QFileInfo::exists(fullSubsPath))
    {
        subFilesToCheck << fullSubsPath;
    }
    else if (QFileInfo::exists(signsSubsPath))
    {
        subFilesToCheck << signsSubsPath;
    }

    if (subFilesToCheck.isEmpty())
    {
        emit logMessage("Файлы субтитров для анализа не найдены. Пропускаем поиск шрифтов.", LogCategory::APP);
        QMetaObject::invokeMethod(this, "onFontFinderFinished", Qt::QueuedConnection,
                                  Q_ARG(FontFinderResult, FontFinderResult()));
    }
    else
    {
        m_fontFinder->findFontsInSubs(subFilesToCheck);
    }
}

void WorkflowManager::convertAudioIfNeeded()
{
    emit logMessage("Шаг 8: Проверка и конвертация аудио...", LogCategory::APP);

    if (m_mainRuAudioPath.isEmpty())
    {
        emit logMessage("КРИТИЧЕСКАЯ ОШИБКА: Аудиофайл отсутствует на шаге конвертации.", LogCategory::APP,
                        LogLevel::Error);
        emit workflowAborted();
        return;
    }

    QString targetFormat = m_template.targetAudioFormat;
    emit logMessage(QString("Целевой формат аудио: %1").arg(targetFormat), LogCategory::APP);

    if (targetFormat == QLatin1String("eac3") &&
        m_mainRuAudioPath.endsWith(QLatin1String(".eac3"), Qt::CaseInsensitive))
    {
        emit logMessage(QStringLiteral("Аудио уже в формате E-AC-3 — оставляем его для MKV и кодируем AAC 2.0 320 "
                                       "kbps для MP4."),
                        LogCategory::APP);
        m_currentStep = Step::ConvertingAudio;
        m_finalAudioPath = m_mainRuAudioPath;
        m_finalAudioMp4Path = m_paths->convertedRuAudio(QStringLiteral("m4a"));
        m_audioConversionNeedsSecondPass = false;
        m_audioConversionCurrentOutputPath = m_finalAudioMp4Path;
        m_ffmpegProgressFile = QDir(m_paths->sourcesPath).filePath(QStringLiteral("ffmpeg_progress.log"));

        const QStringList args = AudioProcessor::buildConversionArgs(
            m_mainRuAudioPath, m_audioConversionCurrentOutputPath, QStringLiteral("aac"),
            AppSettings::kDefaultAudioBitrateKbps, m_ffmpegProgressFile, 2, 48000);
        m_progressTimer->disconnect();
        connect(m_progressTimer, &QTimer::timeout, this, &WorkflowManager::onAudioConversionProgress);
        m_progressTimer->start(500);
        m_processManager->startProcess(m_ffmpegPath, args);
        return;
    }

    const AudioProbeInfo probeInfo = AudioProcessor::probeAudioInfo(m_mainRuAudioPath, m_processManager);
    QString effectiveFormat = targetFormat;
    if (targetFormat == QLatin1String("eac3") && !probeInfo.isPcm6Channel())
    {
        const QString codecDesc = probeInfo.codecName.isEmpty() ? QStringLiteral("неизвестно") : probeInfo.codecName;
        emit logMessage(QStringLiteral("E-AC-3 5.1 применяется только к 6-канальному PCM; обнаружено: %1, %2 "
                                       "кан. Переключение на AAC 2.0 320 kbps.")
                            .arg(codecDesc)
                            .arg(probeInfo.channels),
                        LogCategory::APP, LogLevel::Warning);
        effectiveFormat = QStringLiteral("aac");
    }

    const bool isAac = (effectiveFormat == QLatin1String("aac"));
    const bool isEac3 = (effectiveFormat == QLatin1String("eac3"));

    auto alreadyInTargetFormat = [&](const QString& path)
    {
        if (isAac)
            return path.endsWith(".mka", Qt::CaseInsensitive);
        return path.endsWith("." + effectiveFormat, Qt::CaseInsensitive);
    };

    if (!isAac && !isEac3 && alreadyInTargetFormat(m_mainRuAudioPath))
    {
        emit logMessage("Аудиофайл уже в целевом формате. Конвертация не требуется.", LogCategory::APP);
        m_finalAudioPath = m_mainRuAudioPath;
        m_finalAudioMp4Path.clear();
        m_audioConversionNeedsSecondPass = false;
        m_audioConversionCurrentOutputPath.clear();
        assembleMkv(m_finalAudioPath);
        return;
    }

    m_currentStep = Step::ConvertingAudio;
    // Для AAC и E-AC-3 5.1 кодируем отдельно в два контейнера из исходного WAV:
    // - mka / eac3 для mkvmerge (финальный MKV)
    // - m4a (AAC 2.0 320k) для MP4Box (финальный MP4, без двойного перекодирования)
    const QString outputExtension = isAac ? QStringLiteral("mka") : effectiveFormat;
    m_finalAudioPath = m_paths->convertedRuAudio(outputExtension);
    m_finalAudioMp4Path = (isAac || isEac3) ? m_paths->convertedRuAudio("m4a") : QString();
    m_audioConversionNeedsSecondPass = (isAac || isEac3);
    m_audioSecondPassCopyFromMka = isAac;
    m_audioConversionCurrentOutputPath = m_finalAudioPath;
    emit logMessage(QString("Запуск конвертации в %1...").arg(effectiveFormat.toUpper()), LogCategory::APP);

    m_ffmpegProgressFile = QDir(m_paths->sourcesPath).filePath("ffmpeg_progress.log");

    if (effectiveFormat != QLatin1String("aac") && effectiveFormat != QLatin1String("flac") &&
        effectiveFormat != QLatin1String("eac3"))
    {
        emit logMessage(QString("Ошибка: неизвестный целевой формат аудио '%1'").arg(effectiveFormat), LogCategory::APP,
                        LogLevel::Error);
        emit workflowAborted();
        return;
    }

    const int bitrateKbps = isEac3 ? AppSettings::kDefaultEac3BitrateKbps : AppSettings::kDefaultAudioBitrateKbps;
    const int channels = isEac3 ? 6 : (isAac ? 2 : 0);
    const int sampleRate = (isEac3 || isAac) ? 48000 : 0;

    const QStringList args =
        AudioProcessor::buildConversionArgs(m_mainRuAudioPath, m_audioConversionCurrentOutputPath, effectiveFormat,
                                            bitrateKbps, m_ffmpegProgressFile, channels, sampleRate);

    m_progressTimer->disconnect();
    connect(m_progressTimer, &QTimer::timeout, this, &WorkflowManager::onAudioConversionProgress);
    m_progressTimer->start(500);
    m_processManager->startProcess(m_ffmpegPath, args);
}

void WorkflowManager::onAudioConversionProgress()
{
    QFile progressFile(m_ffmpegProgressFile);
    if (!progressFile.open(QIODevice::ReadOnly))
    {
        return;
    }

    QTextStream in(&progressFile);
    qint64 totalDurationUs = 0;
    qint64 currentTimeUs = 0;

    // Узнаем общую длительность из mkvmerge -J
    totalDurationUs = m_sourceDurationS * 1000000;

    while (!in.atEnd())
    {
        QString line = in.readLine();
        if (line.startsWith("out_time_us="))
        {
            currentTimeUs = line.split('=').last().toLongLong();
        }
    }
    progressFile.close();

    if (totalDurationUs > 0)
    {
        int percentage = static_cast<int>((currentTimeUs * 100) / totalDurationUs);
        emit progressUpdated(percentage, "Конвертация аудио");
    }
}

void WorkflowManager::assembleMkv(const QString& russianAudioPath)
{
    emit logMessage("Шаг 9: Проверка компонентов для сборки MKV...", LogCategory::APP);
    m_currentStep = Step::AssemblingMkv;

    QString videoPath = m_paths->extractedVideo(m_videoTrack.extension);
    QString originalAudioPath = m_paths->extractedAudio(m_sourceFormat == SourceFormat::MP4 ? "m4a" : "mka");
    QString fullSubsPath = m_paths->processedFullSubs();
    QString signsPath = m_paths->processedSignsSubs();

    UserInputRequest request;
    if (!m_fontResult.notFoundFontNames.isEmpty())
    {
        request.missingFonts = m_fontResult.notFoundFontNames;
    }
    if (m_mainRuAudioPath.isEmpty())
    {
        request.audioFileRequired = true;
    }

    if (request.isValid() && !m_wereFontsRequested)
    {
        emit logMessage("Недостаточно файлов для сборки MKV. Запрос у пользователя...", LogCategory::APP);
        m_lastStepBeforeRequest = Step::AssemblingMkv;
        emit progressUpdated(-1, "Запрос файлов у пользователя");
        emit userInputRequired(request);
        m_wereFontsRequested = true;
        return;
    }

    if (m_mainRuAudioPath.isEmpty())
    {
        emit logMessage("Критическая ошибка: не указан путь к русской аудиодорожке. Сборка невозможна.",
                        LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    emit logMessage("Все необходимые файлы на месте. Начинаем сборку mkvmerge...", LogCategory::APP);

    QStringList fontPaths;
    for (const FoundFontInfo& fontInfo : m_fontResult.foundFonts)
    {
        fontPaths.append(fontInfo.path);
    }
    fontPaths.removeDuplicates();

    if (!m_fontResult.notFoundFontNames.isEmpty())
    {
        emit logMessage("ПРЕДУПРЕЖДЕНИЕ: Не все шрифты были предоставлены. Субтитры могут отображаться некорректно.",
                        LogCategory::APP, LogLevel::Warning);
        emit logMessage("Пропущены: " + m_fontResult.notFoundFontNames.join(", "), LogCategory::APP);
    }

    m_wereFontsRequested = false;

    QString outputFileName = PathManager::sanitizeForPath(
        QString("[DUB] %1 - %2.mkv").arg(m_template.seriesTitle).arg(m_episodeNumberForSearch));
    m_finalMkvPath = QDir(m_paths->resultPath).absoluteFilePath(outputFileName);

    QStringList args;
    args << "-o" << m_finalMkvPath;

    for (const QString& path : fontPaths)
    {
        args << "--attachment-name" << QFileInfo(path).fileName();
        QString mimeType = "application/octet-stream";
        if (path.endsWith(".ttf", Qt::CaseInsensitive))
        {
            mimeType = "application/x-font-ttf";
        }
        else if (path.endsWith(".otf", Qt::CaseInsensitive))
        {
            mimeType = "application/vnd.ms-opentype";
        }
        else if (path.endsWith(".ttc", Qt::CaseInsensitive))
        {
            mimeType = "application/font-collection";
        }
        args << "--attachment-mime-type" << mimeType;
        args << "--attach-file" << path;
    }

    if (!m_chaptersMuxPathForMkv.isEmpty() && QFileInfo::exists(m_chaptersMuxPathForMkv))
    {
        args << "--chapters" << m_chaptersMuxPathForMkv;
        emit logMessage(QStringLiteral("mkvmerge: добавлены главы (%1).").arg(m_chaptersMuxPathForMkv),
                        LogCategory::APP);
    }

    // Названия из шаблона
    QString animStudio = m_template.animationStudio;
    QString subAuthor = m_template.subAuthor;

    // Дорожка видео
    args << "--language" << "0:" + m_template.originalLanguage << "--track-name"
         << QString("0:Видеоряд [%1]").arg(animStudio) << videoPath;

    // Дорожка русского аудио (с флагом по умолчанию)
    args << "--default-track-flag" << "0:yes" << "--language" << "0:rus" << "--track-name" << "0:Русский [Дубляжная]"
         << russianAudioPath;

    // Дорожка оригинального аудио
    if (QFileInfo::exists(originalAudioPath))
    {
        if (m_sourceFormat == SourceFormat::MP4)
        {
            const qint64 origPrimerNs =
                AudioProcessor::probeFirstPacketPrimerNs(originalAudioPath, 0, m_processManager);
            if (origPrimerNs > 0)
            {
                const QString remuxedOrigMka = m_paths->extractedAudio("mka");
                QString remuxErr;
                if (AudioProcessor::remuxMp4AudioToMkaWithPrimer(originalAudioPath, 0, remuxedOrigMka, origPrimerNs,
                                                                 m_processManager, &remuxErr))
                {
                    originalAudioPath = remuxedOrigMka;
                    emit logMessage(QStringLiteral("Авто-коррекция праймера (оригинал из MP4): Edit List (%1 мс) "
                                                   "перенесён в CodecDelay без перекодирования.")
                                        .arg(static_cast<double>(origPrimerNs) / 1000000.0, 0, 'f', 2),
                                    LogCategory::APP);
                }
            }
        }
        args << "--default-track-flag" << "0:no" << "--language" << "0:" + m_template.originalLanguage << "--track-name"
             << QString("0:Оригинал [%1]").arg(animStudio) << originalAudioPath;
    }
    else if (m_template.useOriginalAudio)
    {
        emit logMessage("Критическая ошибка: Отсутствует оригинальная аудиодорожка, проверьте язык оригинального аудио "
                        "в шаблоне. Сборка остановлена.",
                        LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    QString subTrackAuthorName = m_template.isCustomTranslation ? "Дубляжная" : subAuthor;

    // Дорожки субтитров (если они существуют)
    if (QFileInfo::exists(signsPath))
    {
        args << "--forced-display-flag" << "0:yes" << "--default-track-flag" << "0:yes" << "--language" << "0:rus"
             << "--track-name" << QString("0:Надписи [%1]").arg(subTrackAuthorName) << signsPath;
    }
    if (QFileInfo::exists(fullSubsPath))
    {
        args << "--default-track-flag" << "0:no" << "--forced-display-flag" << "0:no" << "--language" << "0:rus"
             << "--track-name" << QString("0:Субтитры [%1]").arg(subTrackAuthorName) << fullSubsPath;
    }

    emit progressUpdated(-1, "Сборка MKV");
    m_processManager->startProcess(m_mkvmergePath, args);
}

void WorkflowManager::renderMp4()
{
    emit logMessage("Шаг 10: Рендер финального MP4 файла...", LogCategory::APP);
    emit progressUpdated(-1, "Рендер MP4");
    m_renderPreset = AppSettings::instance().findRenderPreset(m_template.renderPresetName);
    if (m_renderPreset.name.isEmpty())
    {
        emit logMessage("Критическая ошибка: пресет рендера '" + m_template.renderPresetName +
                            "' не найден. Процесс остановлен.",
                        LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    const QFileInfo mkvInfo(m_finalMkvPath);
    m_outputMp4Path = QDir(mkvInfo.absolutePath()).filePath(mkvInfo.completeBaseName() + QStringLiteral(".mp4"));
    m_tempVideoMp4Path = QDir(QFileInfo(m_outputMp4Path).absolutePath())
                             .filePath(QFileInfo(m_outputMp4Path).completeBaseName() + "_temp_video.mp4");
    m_tempAudioForMp4Path = QDir(QFileInfo(m_outputMp4Path).absolutePath())
                                .filePath(QFileInfo(m_outputMp4Path).completeBaseName() + "_temp_audio.m4a");
    m_tempMp4ChaptersTxtPath = QDir(QFileInfo(m_outputMp4Path).absolutePath())
                                   .filePath(QFileInfo(m_outputMp4Path).completeBaseName() + "_auto_chapters.txt");

    QFile::remove(m_tempVideoMp4Path);
    QFile::remove(m_tempAudioForMp4Path);
    QFile::remove(m_tempMp4ChaptersTxtPath);
    m_useExternalAudioForMp4Mux = false;
    m_mp4ChaptersEmbeddedInMux = false;
    m_mp4VideoReady = false;
    m_mp4AudioReady = false;
    m_renderAudioArgs.clear();

    m_currentStep = Step::RenderingMp4Pass1;
    runRenderPass(m_currentStep);
}

void WorkflowManager::runRenderPass(Step pass)
{
    QString commandTemplate =
        (pass == Step::RenderingMp4Pass1) ? m_renderPreset.commandPass1 : m_renderPreset.commandPass2;
    QStringList videoArgs;
    QStringList audioArgs;
    if (!prepareSplitRenderArgs(commandTemplate, m_tempVideoMp4Path, videoArgs, audioArgs))
    {
        emit logMessage("Ошибка: не удалось подготовить команду для рендера.", LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    const bool isFinalVideoPass = (!m_renderPreset.isTwoPass() && pass == Step::RenderingMp4Pass1) ||
                                  (m_renderPreset.isTwoPass() && pass == Step::RenderingMp4Pass2);
    if (isFinalVideoPass)
    {
        m_renderAudioArgs = audioArgs;
    }

    m_processManager->startProcess(m_ffmpegPath, videoArgs);
}

bool WorkflowManager::prepareSplitRenderArgs(const QString& commandTemplate, const QString& outputVideoPath,
                                             QStringList& outVideoArgs, QStringList& outAudioArgs)
{
    QString processedTemplate = commandTemplate;
    const QString inputMkv = QFileInfo(m_finalMkvPath).absoluteFilePath();
    const QString outputMp4 = QFileInfo(m_outputMp4Path).absoluteFilePath();

    processedTemplate.replace("%INPUT%", inputMkv);
    processedTemplate.replace("%OUTPUT%", outputMp4);

    const bool useHardsub = QFileInfo::exists(m_paths->processedSignsSubs());
    if (useHardsub)
    {
        QFileInfo subsInfo(m_paths->processedSignsSubs());
        m_processManager->setWorkingDirectory(subsInfo.absolutePath());
        const QString escapedFileName = subsInfo.fileName().replace("'", "\\'");
        processedTemplate.replace("%SIGNS%", QString("filename='%1'").arg(escapedFileName));
    }
    else
    {
        emit logMessage("Hardsub отключен. Фильтр субтитров удален из команды.", LogCategory::APP);
    }

    QStringList rawArgs = QProcess::splitCommand(processedTemplate);
    if (!rawArgs.isEmpty() && rawArgs.first().contains("ffmpeg"))
    {
        rawArgs.removeFirst();
    }
    if (rawArgs.isEmpty())
    {
        return false;
    }

    outVideoArgs.clear();
    outAudioArgs.clear();
    outAudioArgs << "-y" << "-hide_banner" << "-i" << inputMkv << "-vn";

    bool hasAudioMap = false;
    for (int i = 0; i < rawArgs.size(); ++i)
    {
        const QString arg = rawArgs.at(i);

        if (!useHardsub && arg == QLatin1String("-vf") && i + 1 < rawArgs.size())
        {
            const QStringList filters = rawArgs.at(i + 1).split(QLatin1Char(','), Qt::SkipEmptyParts);
            QStringList kept;
            for (const QString& f : filters)
            {
                const QString trimmed = f.trimmed();
                if (!trimmed.isEmpty() && trimmed != QLatin1String("subtitles=%SIGNS%"))
                {
                    kept.append(trimmed);
                }
            }
            if (!kept.isEmpty())
            {
                outVideoArgs << arg << kept.join(QLatin1Char(','));
            }
            ++i;
            continue;
        }

        if (arg == "-map" && i + 1 < rawArgs.size())
        {
            const QString mapVal = rawArgs.at(i + 1);
            if (mapVal.contains(":a"))
            {
                outAudioArgs << arg << mapVal;
                hasAudioMap = true;
            }
            else
            {
                outVideoArgs << arg << mapVal;
            }
            ++i;
            continue;
        }

        if (arg == "-c:a" || arg == "-codec:a" || arg == "-b:a" || arg == "-audio_bitrate" || arg == "-ac" ||
            arg == "-ar" || arg == "-af")
        {
            outAudioArgs << arg;
            if (i + 1 < rawArgs.size())
            {
                outAudioArgs << rawArgs.at(i + 1);
                ++i;
            }
            continue;
        }

        if (arg == "-map_metadata" || arg == "-map_chapters")
        {
            if (i + 1 < rawArgs.size())
            {
                ++i;
            }
            continue;
        }

        if (arg == outputMp4)
        {
            outVideoArgs << outputVideoPath;
            continue;
        }

        if (arg == "-an")
        {
            continue;
        }

        outVideoArgs << arg;
    }

    if (outVideoArgs.isEmpty())
    {
        return false;
    }

    const qsizetype videoOutIdx = outVideoArgs.size() - 1;
    if (!outVideoArgs.contains("-an") && videoOutIdx >= 0)
    {
        outVideoArgs.insert(videoOutIdx, "-an");
    }

    if (!hasAudioMap)
    {
        outAudioArgs << "-map" << "0:a:m:language:rus";
    }

    outAudioArgs << m_tempAudioForMp4Path;
    return true;
}

void WorkflowManager::startMp4MuxPipeline()
{
    const QString finalAudio = QFileInfo(m_finalAudioMp4Path).absoluteFilePath();
    const bool canUseExternalAudio =
        QFileInfo::exists(finalAudio) &&
        (finalAudio.endsWith(".m4a", Qt::CaseInsensitive) || finalAudio.endsWith(".aac", Qt::CaseInsensitive));

    const bool usesExternalM4aForMp4 =
        (m_template.targetAudioFormat == QLatin1String("aac") || m_template.targetAudioFormat == QLatin1String("eac3"));
    if (usesExternalM4aForMp4 && canUseExternalAudio)
    {
        m_useExternalAudioForMp4Mux = true;
        m_mp4AudioReady = true;
        emit logMessage("MP4 mux: используем отдельно подготовленное m4a-аудио.", LogCategory::APP);
    }
    else
    {
        m_useExternalAudioForMp4Mux = false;
        m_mp4AudioReady = false;
    }

    if (!m_mp4AudioReady)
    {
        if (m_renderAudioArgs.isEmpty())
        {
            emit logMessage("MP4 mux: не удалось подготовить аудиопроход из пресета.", LogCategory::APP,
                            LogLevel::Error);
            emit workflowAborted();
            return;
        }

        m_currentStep = Step::RenderingMp4Audio;
        emit progressUpdated(-1, "MP4: подготовка аудио");
        emit logMessage("MP4 mux: запуск отдельного аудиопрохода для .m4a.", LogCategory::APP);
        m_processManager->startProcess(m_ffmpegPath, m_renderAudioArgs);
        return;
    }

    m_currentStep = Step::MuxingMp4;
    if (!runMp4MuxWithMp4Box())
    {
        emit workflowAborted();
    }
}

bool WorkflowManager::runMp4MuxWithMp4Box()
{
    const QString mp4boxPath = AppSettings::instance().mp4boxPath();
    if (mp4boxPath.isEmpty() || !QFileInfo::exists(mp4boxPath))
    {
        emit logMessage("MP4Box не найден. Проверьте путь в настройках.", LogCategory::APP, LogLevel::Error);
        return false;
    }
    if (!QFileInfo::exists(m_tempVideoMp4Path))
    {
        emit logMessage("MP4 mux: временный видеофайл не найден.", LogCategory::APP, LogLevel::Error);
        return false;
    }

    const QString audioPath = m_useExternalAudioForMp4Mux ? QFileInfo(m_finalAudioMp4Path).absoluteFilePath()
                                                          : QFileInfo(m_tempAudioForMp4Path).absoluteFilePath();
    if (!QFileInfo::exists(audioPath))
    {
        emit logMessage("MP4 mux: аудиофайл для мукса не найден.", LogCategory::APP, LogLevel::Error);
        return false;
    }

    const QFileInfo videoInfo(m_tempVideoMp4Path);
    const QFileInfo audioInfo(audioPath);
    const QString muxBaseDir = videoInfo.absolutePath();
    const bool videoInBase = (videoInfo.absolutePath() == muxBaseDir);
    const bool audioInBase = (audioInfo.absolutePath() == muxBaseDir);
    const QString videoArg = videoInBase ? videoInfo.fileName() : QDir::toNativeSeparators(m_tempVideoMp4Path);
    const QString audioArg = audioInBase ? audioInfo.fileName() : QDir::toNativeSeparators(audioPath);

    QStringList args;
    args << "-add" << QString("%1#video").arg(videoArg) << "-add" << QString("%1#audio").arg(audioArg);

    m_mp4ChaptersEmbeddedInMux = false;
    if (!m_chapterMarkers.isEmpty() && ChapterHelper::writeOgmChapterText(m_chapterMarkers, m_tempMp4ChaptersTxtPath))
    {
        args << "-chap" << QDir::toNativeSeparators(m_tempMp4ChaptersTxtPath);
        m_mp4ChaptersEmbeddedInMux = true;
        emit logMessage("MP4 mux: главы будут вшиты через MP4Box.", LogCategory::APP);
    }
    args << "-new" << QDir::toNativeSeparators(m_outputMp4Path);

    m_processManager->setWorkingDirectory(muxBaseDir);
    emit progressUpdated(95, "MP4: mux через MP4Box");
    emit logMessage("MP4 mux: сборка финального MP4 через MP4Box...", LogCategory::APP);
    m_processManager->startProcess(mp4boxPath, args);
    return true;
}

void WorkflowManager::extractAttachments(const QJsonArray& attachments)
{
    emit logMessage("Шаг 3: Извлечение вложенных шрифтов...", LogCategory::APP);
    m_currentStep = Step::ExtractingAttachments;

    m_tempFontPaths.clear();

    QDir attachmentsDir(m_paths->attachedFontsDir());
    if (!attachmentsDir.exists())
        attachmentsDir.mkpath(".");

    QStringList args;
    args << m_mkvFilePath << "attachments";
    QStringList logFontNames;

    bool foundAnyFonts = false;
    for (const QJsonValue& val : attachments)
    {
        QJsonObject att = val.toObject();
        QString contentType = att["content_type"].toString();
        // Ищем шрифты по MIME-типу
        if (contentType.contains("font", Qt::CaseInsensitive) ||
            contentType.contains("octet-stream", Qt::CaseInsensitive))
        {
            QString id = QString::number(att["id"].toInt());
            QString rawFileName = att["file_name"].toString();
            QString fileName = QFileInfo(rawFileName).fileName();
            fileName.replace(QRegularExpression(QStringLiteral(R"([\\/:*?"<>|])")), QStringLiteral("_"));
            if (fileName.isEmpty() || fileName == QLatin1String(".") || fileName == QLatin1String(".."))
            {
                continue;
            }
            // Проверяем расширение, чтобы не извлекать картинки и прочее
            if (fileName.toLower().endsWith(".ttf") || fileName.toLower().endsWith(".otf") ||
                fileName.toLower().endsWith(".ttc"))
            {
                QString outputPath = attachmentsDir.filePath(fileName);
                args << QString("%1:%2").arg(id, outputPath);

                m_tempFontPaths.append(outputPath);
                logFontNames.append(fileName);
                foundAnyFonts = true;
            }
        }
    }

    if (foundAnyFonts)
    {
        emit logMessage("Найдены шрифты для извлечения: " + logFontNames.join(", "), LogCategory::APP);
        emit progressUpdated(-1, "Извлечение вложений");
        m_processManager->startProcess(m_mkvextractPath, args);
    }
    else
    {
        emit logMessage("Шрифтов среди вложений не найдено. Пропускаем шаг.", LogCategory::APP);
        m_currentStep = Step::ExtractingAttachments;
        QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                  Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
    }
}

void WorkflowManager::onProcessStdOut(const QString& output)
{
    if (!output.trimmed().isEmpty())
    {
        LogCategory category = LogCategory::DEBUG;
        switch (m_currentStep)
        {
        case Step::AssemblingMkv:
        case Step::AssemblingSrtMaster:
        case Step::GettingMkvInfo:
            category = LogCategory::MKVTOOLNIX;
            break;

        case Step::ExtractingTracks:
            // stderr/stdout are from ffmpeg; use FFMPEG so log UI treats frame=/time= as in-place progress.
            category = LogCategory::FFMPEG;
            break;
        case Step::ExtractingAttachments:
            category = LogCategory::MKVTOOLNIX;
            break;

        case Step::ConvertingAudio:
        case Step::RenderingMp4Pass1:
        case Step::RenderingMp4Pass2:
        case Step::RenderingMp4Audio:
            category = LogCategory::FFMPEG;
            break;
        case Step::MuxingMp4:
            category = LogCategory::APP;
            break;

        default:
            break;
        }
        emit logMessage(output, category);
    }

    if (m_currentStep == Step::ExtractingTracks || m_currentStep == Step::ExtractingAttachments ||
        m_currentStep == Step::AssemblingMkv || m_currentStep == Step::AssemblingSrtMaster)
    {
        QRegularExpression re("Progress: (\\d+)%");
        auto it = re.globalMatch(output);
        while (it.hasNext())
        {
            auto match = it.next();
            int percentage = match.captured(1).toInt();
            emit progressUpdated(percentage);
        }
    }
}

void WorkflowManager::onProcessStdErr(const QString& output)
{
    if (!output.trimmed().isEmpty())
    {
        LogCategory category = LogCategory::DEBUG;
        switch (m_currentStep)
        {
        case Step::AssemblingMkv:
        case Step::AssemblingSrtMaster:
        case Step::GettingMkvInfo:
            category = LogCategory::MKVTOOLNIX;
            break;

        case Step::ExtractingTracks:
            // stderr/stdout are from ffmpeg; use FFMPEG so log UI treats frame=/time= as in-place progress.
            category = LogCategory::FFMPEG;
            break;
        case Step::ExtractingAttachments:
            category = LogCategory::MKVTOOLNIX;
            break;

        case Step::ConvertingAudio:
        case Step::RenderingMp4Pass1:
        case Step::RenderingMp4Pass2:
        case Step::RenderingMp4Audio:
            category = LogCategory::FFMPEG;
            break;
        case Step::MuxingMp4:
            category = LogCategory::APP;
            break;

        default:
            break;
        }
        emit logMessage(output, category);
    }

    // FFmpeg stderr progress (time=...): track extraction uses the same stats as encode; render passes use full source
    // duration.
    if (m_currentStep == Step::RenderingMp4Pass1 || m_currentStep == Step::RenderingMp4Pass2 ||
        m_currentStep == Step::ExtractingTracks)
    {
        const int percentage = parseFfmpegTimeProgressPercent(output, m_sourceDurationS);
        if (percentage >= 0)
        {
            emit progressUpdated(percentage);
        }
    }
}

void WorkflowManager::killChildProcesses()
{
    if (m_processManager)
    {
        m_processManager->killProcess();
    }
}

ProcessManager* WorkflowManager::getProcessManager() const
{
    return m_processManager;
}

void WorkflowManager::convertToSrtAndAssembleMaster()
{
    if (!m_template.createSrtMaster)
    {
        emit logMessage("Создание мастер-копии с SRT пропущено (отключено в шаблоне).", LogCategory::APP);
        convertAudioIfNeeded();
        return;
    }

    emit logMessage("--- Начало сборки мастер-копии с SRT ---", LogCategory::APP);
    m_currentStep = Step::AssemblingSrtMaster;

    QStringList args;
    QString outputMkvPath = m_paths->masterMkv(PathManager::sanitizeForPath(
        QString("[DUB x TVOЁ] %1 - %2.mkv").arg(m_template.seriesTitle, m_episodeNumberForSearch)));
    args << "-o" << outputMkvPath;

    QString videoPath = m_paths->extractedVideo(m_videoTrack.extension);
    args << videoPath;

    QString wavPath = m_wavForSrtMasterPath.isEmpty() ? m_mainRuAudioPath : m_wavForSrtMasterPath;
    args << "--language" << "0:rus" << wavPath;
    args << "--language" << "0:rus" << m_paths->masterSrt();

    emit progressUpdated(0, "Сборка SRT-копии");
    m_processManager->startProcess(m_mkvmergePath, args);
}

QString WorkflowManager::getExtensionForCodec(const QString& codecId)
{
    // Видео
    if (codecId == "V_MPEG4/ISO/AVC")
        return "h264";
    if (codecId == "V_MPEGH/ISO/HEVC")
        return "h265"; // или .hevc
    if (codecId == "V_AV1")
        return "ivf";
    if (codecId == "V_VP8")
        return "ivf";
    if (codecId == "V_VP9")
        return "ivf";

    // Аудио
    if (codecId == "A_AAC")
        return "aac";
    if (codecId == "A_AC3")
        return "ac3";
    if (codecId == "A_EAC3")
        return "eac3";
    if (codecId == "A_DTS")
        return "dts";
    if (codecId == "A_FLAC")
        return "flac";
    if (codecId == "A_OPUS")
        return "opus";
    if (codecId == "A_VORBIS")
        return "ogg";
    if (codecId == "A_MP3")
        return "mp3";

    // Субтитры
    if (codecId == "S_TEXT/ASS")
        return "ass";
    if (codecId == "S_TEXT/SSA")
        return "ssa";
    if (codecId == "S_TEXT/UTF8")
        return "srt";
    if (codecId == "S_VOBSUB")
        return "sub";
    if (codecId == "S_HDMV/PGS")
        return "sup";

    // Фоллбэк для неизвестных форматов
    emit logMessage(
        QString("Предупреждение: неизвестный CodecID '%1', будет использовано расширение .bin").arg(codecId),
        LogCategory::APP, LogLevel::Warning);
    return "bin";
}

QString WorkflowManager::getExtensionForFfprobeCodec(const QString& codecName)
{
    // Видео
    if (codecName == "h264")
        return "h264";
    if (codecName == "hevc")
        return "h265";
    if (codecName == "av1")
        return "ivf";
    if (codecName == "vp8")
        return "ivf";
    if (codecName == "vp9")
        return "ivf";

    // Аудио
    if (codecName == "aac")
        return "aac";
    if (codecName == "ac3")
        return "ac3";
    if (codecName == "eac3")
        return "eac3";
    if (codecName == "dts")
        return "dts";
    if (codecName == "flac")
        return "flac";
    if (codecName == "opus")
        return "opus";
    if (codecName == "vorbis")
        return "ogg";
    if (codecName == "mp3")
        return "mp3";

    // Фоллбэк
    emit logMessage(
        QString("Предупреждение: неизвестный кодек ffprobe '%1', будет использовано расширение .bin").arg(codecName),
        LogCategory::APP, LogLevel::Warning);
    return "bin";
}

SourceFormat WorkflowManager::detectSourceFormat(const QString& filePath)
{
    QString ext = QFileInfo(filePath).suffix().toLower();
    if (ext == "mkv")
        return SourceFormat::MKV;
    if (ext == "mp4")
        return SourceFormat::MP4;
    return SourceFormat::Unknown;
}

void WorkflowManager::getMp4Info()
{
    prepareUserFiles();

    emit logMessage("Шаг 2: Получение информации о файле MP4 (ffprobe)...", LogCategory::APP);
    m_currentStep = Step::GettingMkvInfo;

    QString ffprobePath = AppSettings::instance().ffprobePath();

    if (!QFileInfo::exists(ffprobePath))
    {
        emit logMessage("Критическая ошибка: ffprobe.exe не найден. Проверьте настройки пути к ffmpeg.",
                        LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    QByteArray jsonData;
    QStringList args = {"-v", "quiet", "-print_format", "json", "-show_streams", "-show_format", m_mkvFilePath};
    bool success = m_processManager->executeAndWait(ffprobePath, args, jsonData);

    if (!success || jsonData.isEmpty())
    {
        emit logMessage("Не удалось получить информацию о MP4 файле через ffprobe.", LogCategory::APP);
        emit workflowAborted();
        return;
    }

    QJsonDocument doc = QJsonDocument::fromJson(jsonData);
    QJsonObject root = doc.object();
    QJsonArray streams = root["streams"].toArray();

    // Получаем длительность из format
    if (root.contains("format"))
    {
        m_sourceDurationS = static_cast<qint64>(root["format"].toObject()["duration"].toString().toDouble());
    }

    m_foundAudioTracks.clear();
    for (const auto& val : streams)
    {
        QJsonObject stream = val.toObject();
        QString codecType = stream["codec_type"].toString();
        QString codecName = stream["codec_name"].toString();
        int streamIndex = stream["index"].toInt();

        if (codecType == "video" && m_videoTrack.id == -1)
        {
            m_videoTrack.id = streamIndex;
            m_videoTrack.codecId = codecName;
            m_videoTrack.extension = getExtensionForFfprobeCodec(codecName);

            // Parse video bitrate (ffprobe reports in bps as string)
            QString bitRateStr = stream["bit_rate"].toString();
            if (!bitRateStr.isEmpty())
            {
                m_videoTrack.bitrateKbps = static_cast<int>(bitRateStr.toLongLong() / 1000);
            }

            // Parse frame rate (e.g. "25/1", "24000/1001")
            m_videoTrack.frameRate = stream["r_frame_rate"].toString();
            m_videoTrack.avgFrameRate = stream["avg_frame_rate"].toString();

            emit logMessage(QString("Видеодорожка найдена: индекс %1, кодек %2, битрейт %3 kbps, fps %4, avg %5")
                                .arg(streamIndex)
                                .arg(codecName)
                                .arg(m_videoTrack.bitrateKbps)
                                .arg(m_videoTrack.frameRate)
                                .arg(m_videoTrack.avgFrameRate),
                            LogCategory::APP);
        }
        else if (codecType == "audio")
        {
            // Для MP4 от режиссёра берём все аудиодорожки
            QString language = "und";
            if (stream.contains("tags"))
            {
                language = stream["tags"].toObject()["language"].toString("und");
            }

            AudioTrackInfo info;
            info.id = streamIndex;
            info.codec = codecName;
            info.language = language;
            info.name = stream.contains("tags") ? stream["tags"].toObject()["title"].toString() : "";
            m_foundAudioTracks.append(info);
        }
    }

    if (m_videoTrack.id == -1)
    {
        emit logMessage("Критическая ошибка: в MP4 файле не найдена видеодорожка.", LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    // Обработка аудиодорожек
    if (m_foundAudioTracks.isEmpty())
    {
        emit logMessage("Предупреждение: в MP4 файле не найдено аудиодорожек. Оригинал не будет добавлен в сборку.",
                        LogCategory::APP, LogLevel::Warning);
    }
    else if (m_foundAudioTracks.size() == 1)
    {
        const auto& track = m_foundAudioTracks.first();
        m_originalAudioTrack.id = track.id;
        m_originalAudioTrack.codecId = track.codec;
        m_originalAudioTrack.extension = getExtensionForFfprobeCodec(track.codec);
        emit logMessage(QString("Найдена одна аудиодорожка (индекс: %1, кодек: %2).").arg(track.id).arg(track.codec),
                        LogCategory::APP);
    }
    else
    {
        emit logMessage(
            QString("Найдено %1 аудиодорожек. Требуется выбор пользователя...").arg(m_foundAudioTracks.size()),
            LogCategory::APP);
        emit multipleAudioTracksFound(m_foundAudioTracks);
        return;
    }

    loadChaptersForWorkflow();

    if (m_template.chaptersEnabled && m_chapterMarkers.isEmpty() && !m_skipChaptersForWorkflow)
    {
        m_chapterContinueKind = ChapterContinueKind::AfterMp4Probe;
        m_wasUserInputRequested = true;
        m_lastStepBeforeRequest = Step::GettingMkvInfo;
        UserInputRequest req;
        req.chaptersRequired = true;
        req.chaptersReason =
            QStringLiteral("Для релиза ожидаются главы, но в контейнере не найдено и на главной странице не "
                           "указан файл XML. Укажите путь к файлу глав или выберите сборку без глав.");
        emit userInputRequired(req);
        return;
    }

    // MP4 не содержит attachments (шрифтов) - пропускаем этот шаг
    emit logMessage("MP4 файл не содержит вложенных шрифтов. Пропускаем извлечение вложений.", LogCategory::APP);
    m_currentStep = Step::ExtractingAttachments;
    QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                              Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
}

void WorkflowManager::extractTracksMp4()
{
    emit logMessage("Шаг 4: Извлечение дорожек из MP4 (ffmpeg)...", LogCategory::APP);
    m_currentStep = Step::ExtractingTracks;

    if (m_videoTrack.id == -1)
    {
        emit logMessage("Критическая ошибка: в файле отсутствует видеодорожка. Извлечение невозможно.",
                        LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    // Извлекаем видео и аудио одной командой ffmpeg
    QStringList args;
    args << "-y" << "-i" << m_mkvFilePath;

    // Видео
    QString videoOutPath = m_paths->extractedVideo(m_videoTrack.extension);
    args << "-map" << QString("0:%1").arg(m_videoTrack.id) << "-c" << "copy" << "-map_chapters" << "-1" << videoOutPath;

    // Аудио
    if (m_originalAudioTrack.id != -1)
    {
        QString audioOutPath = m_paths->extractedAudio("m4a");
        args << "-map" << QString("0:%1").arg(m_originalAudioTrack.id) << "-c" << "copy" << "-map_chapters" << "-1"
             << audioOutPath;
    }

    // Субтитры в MP4 не извлекаем — используем override subs
    if (!m_overrideSubsPath.isEmpty())
    {
        emit logMessage("Используются внешние субтитры: " + m_overrideSubsPath, LogCategory::APP);
    }
    else if (m_template.sourceHasSubtitles)
    {
        emit logMessage(
            "Предупреждение: MP4 файл не содержит субтитров формата ASS. Укажите субтитры через 'Свои субтитры'.",
            LogCategory::APP, LogLevel::Warning);
    }

    emit progressUpdated(-1, "Извлечение дорожек (ffmpeg)");
    m_processManager->startProcess(m_ffmpegPath, args);
}

void WorkflowManager::resumeWithUserInput(const UserInputResponse& response)
{
    if (m_cancelled)
    {
        return;
    }
    if (!response.isValid())
    {
        emit logMessage("Процесс прерван пользователем в диалоге выбора файлов.", LogCategory::APP);
        m_chapterContinueKind = ChapterContinueKind::None;
        m_pendingMkvInfoRoot = QJsonObject();
        emit workflowAborted();
        return;
    }

    const Step resumeFromStep = m_lastStepBeforeRequest;

    const bool chapterResume = (m_chapterContinueKind != ChapterContinueKind::None);
    if (chapterResume)
    {
        if (response.buildWithoutChapters)
        {
            m_skipChaptersForWorkflow = true;
            emit logMessage(QStringLiteral("Главы: сборка без глав в контейнере (по выбору пользователя)."),
                            LogCategory::APP);
        }
        else if (!response.chaptersXmlPath.isEmpty())
        {
            m_userChaptersXmlPath = response.chaptersXmlPath.trimmed();
            loadChaptersForWorkflow();
            if (m_template.chaptersEnabled && m_chapterMarkers.isEmpty() && !m_skipChaptersForWorkflow)
            {
                warnIfExpectedChaptersMissing();
            }
        }
        m_wasUserInputRequested = false;
        continueWorkflowAfterChaptersResolved();
        return;
    }

    m_wasUserInputRequested = false;
    emit logMessage("Данные от пользователя получены. Возобновление работы...", LogCategory::APP);

    if (!response.audioPath.isEmpty())
    {
        emit logMessage("Пользователь предоставил аудиофайл. Обработка...", LogCategory::APP);
        QString newAudioPath = handleUserFile(response.audioPath, m_paths->sourcesPath);
        if (!newAudioPath.isEmpty())
        {
            if (m_mainRuAudioPath.isEmpty())
            {
                m_mainRuAudioPath = newAudioPath;
                emit audioPathUpdated(m_mainRuAudioPath);
            }
            else
            {
                m_wavForSrtMasterPath = newAudioPath;
            }
        }
    }
    else if (resumeFromStep == Step::AudioPreparation && m_template.createSrtMaster &&
             !m_mainRuAudioPath.endsWith(".wav"))
    {
        emit logMessage("WAV для мастер-копии не предоставлен. Сборка мастер-копии отменена.", LogCategory::APP);
        m_template.createSrtMaster = false;
    }

    if (!response.resolvedFonts.isEmpty())
    {
        for (auto it = response.resolvedFonts.constBegin(); it != response.resolvedFonts.constEnd(); ++it)
        {
            m_fontResult.foundFonts.append({it.value(), it.key()});
            m_fontResult.notFoundFontNames.removeOne(it.key());
        }
    }

    if (resumeFromStep == Step::AudioPreparation)
    {
        audioPreparation();
    }
    else if (resumeFromStep == Step::ProcessingSubs)
    {
        processSubtitles();
    }
    else if (resumeFromStep == Step::AssemblingMkv)
    {
        assembleMkv(m_finalAudioPath);
    }
}

void WorkflowManager::resumeWithSignStyles(const QStringList& styles)
{
    if (m_cancelled)
    {
        return;
    }
    // if (styles.isEmpty()) {
    //     emit logMessage("Не выбрано ни одного стиля для надписей. Процесс остановлен.", LogCategory::APP);
    //     emit workflowAborted();
    //     return;
    // }
    m_template.signStyles = styles;
    emit logMessage("Стили для надписей получены. Продолжаем...", LogCategory::APP);
    m_wasUserInputRequested = false;
    processSubtitles();
}

void WorkflowManager::resumeWithSelectedAudioTrack(int trackId)
{
    if (m_cancelled)
    {
        return;
    }
    if (trackId < 0)
    {
        emit logMessage("Выбор аудиодорожки отменен пользователем. Процесс прерван.", LogCategory::APP);
        emit workflowAborted();
        return;
    }

    bool found = false;
    for (const auto& track : m_foundAudioTracks)
    {
        if (track.id == trackId)
        {
            m_originalAudioTrack.id = track.id;
            m_originalAudioTrack.codecId = track.codec;
            m_originalAudioTrack.extension = (m_sourceFormat == SourceFormat::MP4)
                                                 ? getExtensionForFfprobeCodec(track.codec)
                                                 : getExtensionForCodec(track.codec);
            found = true;
            break;
        }
    }

    if (!found)
    {
        emit logMessage("Критическая ошибка: ID выбранной дорожки не найден. Процесс прерван.", LogCategory::APP,
                        LogLevel::Error);
        emit workflowAborted();
        return;
    }

    emit logMessage("Пользователь выбрал аудиодорожку с ID: " + QString::number(trackId) + ". Продолжаем...",
                    LogCategory::APP);

    loadChaptersForWorkflow();

    if (m_template.chaptersEnabled && m_chapterMarkers.isEmpty() && !m_skipChaptersForWorkflow)
    {
        m_chapterContinueKind = ChapterContinueKind::AfterAudioTrack;
        m_wasUserInputRequested = true;
        m_lastStepBeforeRequest = Step::GettingMkvInfo;
        UserInputRequest req;
        req.chaptersRequired = true;
        req.chaptersReason =
            QStringLiteral("Для релиза ожидаются главы, но в контейнере не найдено и на главной странице не "
                           "указан файл XML. Укажите путь к файлу глав или выберите сборку без глав.");
        emit userInputRequired(req);
        return;
    }

    if (m_sourceFormat == SourceFormat::MP4)
    {
        // MP4 не содержит attachments — сразу переходим к извлечению треков
        emit logMessage("MP4 файл не содержит вложенных шрифтов. Пропускаем извлечение вложений.", LogCategory::APP);
        m_currentStep = Step::ExtractingAttachments;
        QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                  Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
    }
    else
    {
        QByteArray jsonData;
        m_processManager->executeAndWait(m_mkvmergePath, {"-J", m_mkvFilePath}, jsonData);
        QJsonDocument doc = QJsonDocument::fromJson(jsonData);
        if (doc.object().contains("attachments"))
        {
            extractAttachments(doc.object()["attachments"].toArray());
        }
        else
        {
            emit logMessage("Вложений в файле не найдено.", LogCategory::APP);
            m_currentStep = Step::ExtractingAttachments;
            QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                      Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
        }
    }
}

void WorkflowManager::processSubtitles()
{
    emit logMessage("Шаг 6: Обработка субтитров...", LogCategory::APP);
    m_currentStep = Step::ProcessingSubs;

    QString subsToAnalyze;
    if ((m_template.signStyles.isEmpty() || m_template.forceSignStyleRequest) && !m_wereStylesRequested)
    {
        if (!m_overrideSubsPath.isEmpty())
            subsToAnalyze = m_overrideSubsPath;
        else
        {
            QString extractedSubs = m_paths->extractedSubs("ass");
            if (QFileInfo::exists(extractedSubs))
                subsToAnalyze = extractedSubs;
        }
        if (!subsToAnalyze.isEmpty())
        {
            emit logMessage("Шаг 6.2: Запрос стилей и актёров для надписей...", LogCategory::APP);
            emit progressUpdated(-1, "Запрос стилей и актёров для разделения субтитров от надписей");
            m_lastStepBeforeRequest = Step::ProcessingSubs;
            m_wereStylesRequested = true;
            emit signStylesRequest(subsToAnalyze);
            return;
        }
    }

    runAssProcessing();
}

void WorkflowManager::runAssProcessing()
{
    QFile::remove(m_paths->processedFullSubs());
    QFile::remove(m_paths->processedSignsSubs());
    QFile::remove(m_paths->masterSrt());

    QString extractedSubs = m_paths->extractedSubs("ass");
    QString overrideSubs = m_overrideSubsPath;
    QString overrideSigns = m_overrideSignsPath;

    bool hasExtracted = QFileInfo::exists(extractedSubs);
    bool hasOverrideSubs = !overrideSubs.isEmpty() && QFileInfo::exists(overrideSubs);
    bool hasOverrideSigns = !overrideSigns.isEmpty() && QFileInfo::exists(overrideSigns);

    QString outputFileBase = m_paths->processedFullSubs().left(m_paths->processedFullSubs().lastIndexOf('_'));
    if (m_isSrtMasterDecoupled && hasOverrideSubs && m_template.createSrtMaster)
    {
        emit logMessage("АКТИВИРОВАН РАЗДЕЛЕННЫЙ РЕЖИМ ОБРАБОТКИ СУБТИТРОВ.", LogCategory::APP);
        bool srtSuccess = false;
        bool releaseSuccess = false;

        // 1. Поток для SRT-мастера: override_subs -> master.srt
        emit logMessage("Создание SRT из файла 'Свои субтитры'...", LogCategory::APP);
        srtSuccess = m_assProcessor->convertToSrt(overrideSubs, m_paths->masterSrt(), m_template.signStyles);
        if (hasOverrideSigns)
        {
            // 2. Поток для релиза: override_signs -> _signs.ass
            emit logMessage("Обработка файла 'Свои надписи' для релиза...", LogCategory::APP);
            releaseSuccess = m_assProcessor->copySignsFile(overrideSigns, m_paths->processedSignsSubs());
        }
        else
        {
            emit logMessage("Свои надписи не указаны. Вырезаем надписи из основного файла субтитров для видео...",
                            LogCategory::APP);
            releaseSuccess = m_assProcessor->processExistingFile(overrideSubs, outputFileBase, m_template);
            if (releaseSuccess)
            {
                QFile::remove(m_paths->processedFullSubs());
            }
        }
        if (!srtSuccess || !releaseSuccess)
        {
            emit logMessage("Ошибка во время раздельной обработки субтитров.", LogCategory::APP, LogLevel::Error);
            emit workflowAborted();
            return;
        }

        emit logMessage("Генерация текстов постов...", LogCategory::APP);
        EpisodeData data;
        data.episodeNumber = m_episodeNumberForPost;
        data.cast = m_template.cast;
        emit postsReady(m_template, data);
        m_wereStylesRequested = false;

        findFontsInProcessedSubs();
        return;
    }
    bool success = false;
    if (hasOverrideSubs && hasOverrideSigns)
    {
        emit logMessage("Сценарий: используются свои субтитры для диалогов и свои надписи для надписей.",
                        LogCategory::APP);
        success = m_assProcessor->processFromTwoSources(overrideSubs, overrideSigns, outputFileBase, m_template);
    }
    else if (hasOverrideSubs)
    {
        emit logMessage("Сценарий: используются свои субтитры. Файл будет разделен на диалоги и надписи.",
                        LogCategory::APP);
        success = m_assProcessor->processExistingFile(overrideSubs, outputFileBase, m_template);
    }
    else if (hasOverrideSigns)
    {
        if (hasExtracted)
        {
            emit logMessage("Сценарий: используются извлеченные субтитры для диалогов и свои надписи.",
                            LogCategory::APP);
            success = m_assProcessor->processFromTwoSources(extractedSubs, overrideSigns, outputFileBase, m_template);
        }
        else
        {
            emit logMessage("Сценарий: извлеченных субтитров нет, используются только свои надписи.", LogCategory::APP);
            QString outputPath = m_paths->processedSignsSubs();
            success = m_assProcessor->copySignsFile(overrideSigns, outputPath);
        }
    }
    else
    {
        if (hasExtracted)
        {
            emit logMessage("Сценарий: используются извлеченные субтитры. Файл будет разделен.", LogCategory::APP);
            success = m_assProcessor->processExistingFile(extractedSubs, outputFileBase, m_template);
        }
        else
        {
            emit logMessage("Сценарий: субтитры не найдены и не указаны. Выходной файл будет без субтитров и надписей.",
                            LogCategory::APP);
            success = true;
        }
    }

    if (!success)
    {
        emit logMessage("Во время обработки субтитров произошла ошибка.", LogCategory::APP, LogLevel::Error);
        emit workflowAborted();
        return;
    }

    emit logMessage("Обработка субтитров успешно завершена.", LogCategory::APP);

    if (m_template.createSrtMaster)
    {
        m_assProcessor->convertToSrt(m_paths->processedFullSubs(), m_paths->masterSrt(), m_template.signStyles);
    }

    emit logMessage("Генерация текстов постов...", LogCategory::APP);
    EpisodeData data;
    data.episodeNumber = m_episodeNumberForPost;
    data.cast = m_template.cast;
    emit postsReady(m_template, data);
    m_wereStylesRequested = false;

    findFontsInProcessedSubs();
}

void WorkflowManager::onFontFinderFinished(const FontFinderResult& result)
{
    if (m_cancelled || ((m_processManager != nullptr) && m_processManager->wasKilled()))
    {
        return;
    }

    emit logMessage("Поиск шрифтов завершен.", LogCategory::APP);
    m_fontResult = result;
    convertToSrtAndAssembleMaster();
}

QString WorkflowManager::handleUserFile(const QString& sourcePath, const QString& destDir, const QString& newName)
{
    if (sourcePath.isEmpty() || !QFileInfo::exists(sourcePath))
    {
        return QString();
    }

    UserFileAction action = AppSettings::instance().userFileAction();

    if (action == UserFileAction::UseOriginalPath)
    {
        return sourcePath;
    }

    QFileInfo sourceInfo(sourcePath);
    QString finalName = newName.isEmpty() ? sourceInfo.fileName() : newName;
    QFileInfo destInfo(QDir(destDir), finalName);

    if (sourceInfo == destInfo)
    {
        return sourceInfo.absoluteFilePath();
    }

    if (destInfo.exists())
    {
        QFile::remove(destInfo.absoluteFilePath());
    }

    bool success = false;
    if (action == UserFileAction::Move)
    {
        success = QFile::rename(sourceInfo.absoluteFilePath(), destInfo.absoluteFilePath());
        if (success)
        {
            return destInfo.absoluteFilePath();
        }
        // Если rename не удался (например, разные диски), пробуем скопировать
    }

    // Действие Copy или фоллбэк для Move
    success = QFile::copy(sourceInfo.absoluteFilePath(), destInfo.absoluteFilePath());

    if (success)
    {
        if (action == UserFileAction::Move)
        {
            // Если это был фоллбэк для Move, удаляем исходник
            QFile::remove(sourceInfo.absoluteFilePath());
        }
        return destInfo.absoluteFilePath();
    }

    // Если ничего не получилось, возвращаем исходный путь и логируем предупреждение
    emit logMessage("ПРЕДУПРЕЖДЕНИЕ: не удалось переместить/скопировать файл. Будет использован оригинальный путь: " +
                        sourcePath,
                    LogCategory::APP, LogLevel::Warning);
    return sourceInfo.absoluteFilePath();
}

void WorkflowManager::warnIfExpectedChaptersMissing()
{
    if (m_template.chaptersEnabled && m_chapterMarkers.isEmpty())
    {
        emit logMessage(QStringLiteral("ВНИМАНИЕ: для релиза ожидались главы, но ни встроенных, ни валидного "
                                       "внешнего файла не найдено. Возможно, не приложен XML глав."),
                        LogCategory::APP);
    }
}

void WorkflowManager::loadChaptersForWorkflow()
{
    m_chaptersMuxPathForMkv.clear();
    m_chapterMarkers.clear();

    if (!m_template.chaptersEnabled || m_skipChaptersForWorkflow)
    {
        return;
    }

    const QString extPath = m_userChaptersXmlPath.trimmed();
    if (!extPath.isEmpty() && QFileInfo::exists(extPath))
    {
        m_chapterMarkers = ChapterHelper::loadChaptersFromFile(extPath);
        if (!m_chapterMarkers.isEmpty())
        {
            m_chaptersMuxPathForMkv = QFileInfo(extPath).absoluteFilePath();
            emit logMessage(QStringLiteral("Главы: используется внешний файл: %1").arg(m_chaptersMuxPathForMkv),
                            LogCategory::APP);
        }
        else
        {
            emit logMessage(QStringLiteral("ПРЕДУПРЕЖДЕНИЕ: не удалось разобрать файл глав: %1").arg(extPath),
                            LogCategory::APP, LogLevel::Warning);
        }
        warnIfExpectedChaptersMissing();
        return;
    }
    if (!extPath.isEmpty() && !QFileInfo::exists(extPath))
    {
        emit logMessage(QStringLiteral("ПРЕДУПРЕЖДЕНИЕ: файл глав не найден: %1").arg(extPath), LogCategory::APP,
                        LogLevel::Warning);
    }

    if (m_sourceFormat == SourceFormat::MKV && QFileInfo::exists(m_mkvFilePath))
    {
        const QString embPath = QDir(m_paths->sourcesPath).filePath(QStringLiteral("chapters_embedded.xml"));
        if (ChapterHelper::extractEmbeddedChaptersToFile(m_mkvextractPath, m_mkvFilePath, embPath, m_processManager))
        {
            m_chapterMarkers = ChapterHelper::loadChaptersFromFile(embPath);
            if (!m_chapterMarkers.isEmpty())
            {
                const QString muxCopy = QDir(m_paths->sourcesPath).filePath(QStringLiteral("chapters_mux.xml"));
                if (ChapterHelper::writeMatroskaChapterXml(m_chapterMarkers, muxCopy))
                {
                    m_chaptersMuxPathForMkv = muxCopy;
                }
                else
                {
                    m_chaptersMuxPathForMkv = QFileInfo(embPath).absoluteFilePath();
                }
                emit logMessage(QStringLiteral("Главы: взяты из встроенных глав MKV."), LogCategory::APP);
            }
        }
    }
    else if (m_sourceFormat == SourceFormat::MP4 && QFileInfo::exists(m_mkvFilePath))
    {
        const QString ffprobePath = AppSettings::instance().ffprobePath();
        if (!ffprobePath.isEmpty() && QFileInfo::exists(ffprobePath))
        {
            QByteArray json;
            const QStringList args = {QStringLiteral("-v"),
                                      QStringLiteral("quiet"),
                                      QStringLiteral("-show_chapters"),
                                      QStringLiteral("-print_format"),
                                      QStringLiteral("json"),
                                      QStringLiteral("-i"),
                                      m_mkvFilePath};
            if (m_processManager->executeAndWait(ffprobePath, args, json))
            {
                m_chapterMarkers = ChapterHelper::parseFfprobeChaptersJson(json);
                if (!m_chapterMarkers.isEmpty())
                {
                    const QString muxCopy = QDir(m_paths->sourcesPath).filePath(QStringLiteral("chapters_mux.xml"));
                    if (ChapterHelper::writeMatroskaChapterXml(m_chapterMarkers, muxCopy))
                    {
                        m_chaptersMuxPathForMkv = muxCopy;
                    }
                    emit logMessage(QStringLiteral("Главы: взяты из встроенных метаданных MP4."), LogCategory::APP);
                }
            }
        }
    }
}

void WorkflowManager::continueWorkflowAfterChaptersResolved()
{
    switch (m_chapterContinueKind)
    {
    case ChapterContinueKind::None:
        return;
    case ChapterContinueKind::AfterMkvProbe:
    {
        QJsonObject root = m_pendingMkvInfoRoot;
        m_pendingMkvInfoRoot = QJsonObject();
        m_chapterContinueKind = ChapterContinueKind::None;
        if (root.contains(QStringLiteral("attachments")))
        {
            extractAttachments(root[QStringLiteral("attachments")].toArray());
        }
        else
        {
            emit logMessage(QStringLiteral("Вложений в файле не найдено."), LogCategory::APP);
            m_currentStep = Step::ExtractingAttachments;
            QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                      Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
        }
        break;
    }
    case ChapterContinueKind::AfterMp4Probe:
        m_chapterContinueKind = ChapterContinueKind::None;
        emit logMessage(QStringLiteral("MP4 файл не содержит вложенных шрифтов. Пропускаем извлечение вложений."),
                        LogCategory::APP);
        m_currentStep = Step::ExtractingAttachments;
        QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                  Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
        break;
    case ChapterContinueKind::AfterAudioTrack:
        m_chapterContinueKind = ChapterContinueKind::None;
        if (m_sourceFormat == SourceFormat::MP4)
        {
            emit logMessage(QStringLiteral("MP4 файл не содержит вложенных шрифтов. Пропускаем извлечение вложений."),
                            LogCategory::APP);
            m_currentStep = Step::ExtractingAttachments;
            QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                      Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
        }
        else
        {
            QByteArray jsonData;
            m_processManager->executeAndWait(m_mkvmergePath, {QStringLiteral("-J"), m_mkvFilePath}, jsonData);
            QJsonDocument doc = QJsonDocument::fromJson(jsonData);
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("attachments")))
            {
                extractAttachments(obj[QStringLiteral("attachments")].toArray());
            }
            else
            {
                emit logMessage(QStringLiteral("Вложений в файле не найдено."), LogCategory::APP);
                m_currentStep = Step::ExtractingAttachments;
                QMetaObject::invokeMethod(this, "onProcessFinished", Qt::QueuedConnection, Q_ARG(int, 0),
                                          Q_ARG(QProcess::ExitStatus, QProcess::NormalExit));
            }
        }
        break;
    }
}

void WorkflowManager::maybeApplyChaptersToFinalMp4()
{
    if (m_mp4ChaptersEmbeddedInMux)
    {
        emit logMessage(QStringLiteral("Главы уже добавлены в MP4 на этапе mux через MP4Box."), LogCategory::APP);
        return;
    }
    if (m_chapterMarkers.isEmpty() || m_outputMp4Path.isEmpty() || !QFileInfo::exists(m_outputMp4Path))
    {
        return;
    }
    emit logMessage(QStringLiteral("Запись глав в финальный MP4 через MP4Box..."), LogCategory::APP);

    const QString mp4boxPath = AppSettings::instance().mp4boxPath();
    const QString chaptersTxt = QDir(QFileInfo(m_outputMp4Path).absolutePath()).filePath("auto_mp4_chapters.txt");
    if (!mp4boxPath.isEmpty() && QFileInfo::exists(mp4boxPath) &&
        ChapterHelper::writeOgmChapterText(m_chapterMarkers, chaptersTxt))
    {
        QByteArray out;
        const QStringList args = {QStringLiteral("-chap"), QDir::toNativeSeparators(chaptersTxt),
                                  QDir::toNativeSeparators(m_outputMp4Path)};
        const bool ok = m_processManager->executeAndWait(mp4boxPath, args, out);
        QFile::remove(chaptersTxt);
        if (ok)
        {
            emit logMessage(QStringLiteral("Главы записаны в MP4 через MP4Box."), LogCategory::APP);
            return;
        }
        emit logMessage(QStringLiteral("ПРЕДУПРЕЖДЕНИЕ: MP4Box не смог добавить главы, используем ffmpeg fallback."),
                        LogCategory::APP, LogLevel::Warning);
    }

    const qint64 durNs = m_sourceDurationS > 0 ? static_cast<qint64>(static_cast<double>(m_sourceDurationS) * 1e9) : 0;
    QString err;
    if (ChapterHelper::applyChaptersToMp4(m_outputMp4Path, m_chapterMarkers, durNs, m_ffmpegPath, m_processManager,
                                          &err))
    {
        emit logMessage(QStringLiteral("Главы записаны в MP4 через ffmpeg fallback."), LogCategory::APP);
    }
    else
    {
        emit logMessage(QStringLiteral("ПРЕДУПРЕЖДЕНИЕ: не удалось записать главы в MP4: %1").arg(err),
                        LogCategory::APP, LogLevel::Warning);
    }
}

void WorkflowManager::prepareUserFiles()
{
    emit logMessage("Перемещение пользовательских файлов в структуру проекта...", LogCategory::APP);

    // 1. Русская аудиодорожка
    QString oldAudioPath = m_config.audioPath;
    QString newAudioPath = handleUserFile(oldAudioPath, m_paths->sourcesPath);

    if (newAudioPath != oldAudioPath && !newAudioPath.isEmpty())
    {
        m_mainRuAudioPath = newAudioPath;
        emit audioPathUpdated(m_mainRuAudioPath);
        emit logMessage("Путь к аудиодорожке обновлен: " + m_mainRuAudioPath, LogCategory::APP);
    }
    else if (!newAudioPath.isEmpty())
    {
        // Путь не изменился, но файл существует
        m_mainRuAudioPath = newAudioPath;
    }

    // 2. Свои субтитры
    QString newSubsPath = handleUserFile(m_config.overrideSubsPath, m_paths->sourcesPath, "override_subs.ass");
    if (!newSubsPath.isEmpty() && newSubsPath != m_overrideSubsPath)
    {
        m_overrideSubsPath = newSubsPath;
        emit overrideSubsPathUpdated(m_overrideSubsPath);
        emit logMessage("Путь к файлу субтитров обновлен: " + m_overrideSubsPath, LogCategory::APP);
    }
    else if (!newSubsPath.isEmpty())
    {
        m_overrideSubsPath = newSubsPath;
    }

    // 3. Свои надписи
    QString newSignsPath = handleUserFile(m_config.overrideSignsPath, m_paths->sourcesPath, "override_signs.ass");
    if (!newSignsPath.isEmpty() && newSignsPath != m_overrideSignsPath)
    {
        m_overrideSignsPath = newSignsPath;
        emit overrideSignsPathUpdated(m_overrideSignsPath);
        emit logMessage("Путь к файлу надписей обновлен: " + m_overrideSignsPath, LogCategory::APP);
    }
    else if (!newSignsPath.isEmpty())
    {
        m_overrideSignsPath = newSignsPath;
    }
}

void WorkflowManager::onBitrateCheckFinished(RerenderDecision decision, const RenderPreset& newPreset)
{
    if (m_cancelled)
    {
        return;
    }
    if (decision == RerenderDecision::Rerender)
    {
        emit logMessage("Получено решение о перерендере.", LogCategory::APP);
        m_renderPreset = newPreset;
        m_currentStep = Step::RenderingMp4Pass1;
        runRenderPass(m_currentStep);
    }
    else
    {
        m_mp4VideoReady = true;
        startMp4MuxPipeline();
    }
}

void WorkflowManager::resumeAfterSubEdit()
{
    if (m_cancelled)
    {
        return;
    }
    emit logMessage("Редактирование завершено, процесс возобновлен.", LogCategory::APP);
    audioPreparation();
}
