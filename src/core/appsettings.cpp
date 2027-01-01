#include "appsettings.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMutexLocker>
#include <QStandardPaths>

#include <qprocess.h>

static QString findExecutablePath(const QString& exeName)
{
    // 1. Ищем в tools/ рядом с exe
    const QString kAppDir = QCoreApplication::applicationDirPath();
    QString candidate = QDir(kAppDir).filePath("tools/" + exeName);
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    // 2. Ищем рядом с exe
    candidate = QDir(kAppDir).filePath(exeName);
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    // 3. Ищем в PATH
    QString path = QStandardPaths::findExecutable(exeName);
    if (!path.isEmpty())
    {
        return QDir::toNativeSeparators(path);
    }

    // 4. Фоллбэк — просто имя, вызывающий код проверит существование
    return exeName;
}

/**
 * @brief Load a tool path from settings, re-detecting if the stored path no longer exists.
 */
static QString loadToolPath(const QSettings& settings, const QString& key, const QString& exeName)
{
    QString stored = settings.value(key).toString();
    if (!stored.isEmpty() && QFileInfo::exists(stored))
    {
        return stored;
    }
    return findExecutablePath(exeName);
}

AppSettings& AppSettings::instance()
{
    static AppSettings self;
    return self;
}

AppSettings::AppSettings(QObject* parent) : QObject(parent)
{
    if (QCoreApplication::organizationName().isEmpty())
    {
        QCoreApplication::setOrganizationName(QStringLiteral("MyCompany"));
    }
    if (QCoreApplication::applicationName().isEmpty())
    {
        QCoreApplication::setApplicationName(QStringLiteral("DubbingTool"));
    }
}

void AppSettings::load()
{
    QMutexLocker lock(&m_mutex);
    QSettings settings;

    m_setupCompleted = settings.value("general/setupCompleted", false).toBool();
    m_qbittorrentHost = settings.value("webUi/host", "http://127.0.0.1").toString();
    m_qbittorrentPort = settings.value("webUi/port", 8080).toInt();
    m_qbittorrentUser = settings.value("webUi/user", "admin").toString();
    m_qbittorrentPassword = settings.value("webUi/password", "").toString();
    m_mkvmergePath = loadToolPath(settings, "paths/mkvmerge", "mkvmerge.exe");
    m_mkvextractPath = loadToolPath(settings, "paths/mkvextract", "mkvextract.exe");
    m_ffmpegPath = loadToolPath(settings, "paths/ffmpeg", "ffmpeg.exe");
    m_aacAtCodecChecked = false;
    m_hasAacAtCodec = false;
    m_qbittorrentPath = loadToolPath(settings, "paths/qbittorrent", "qbittorrent.exe");
    m_mp4boxPath = loadToolPath(settings, "paths/mp4box", "mp4box.exe");
    m_nugenAmbPath = settings.value("paths/nugenAmb", "").toString();
    m_deleteTempFiles = settings.value("general/deleteTempFiles", true).toBool();
    m_userFileAction = static_cast<UserFileAction>(
        settings.value("general/userFileAction", static_cast<int>(UserFileAction::UseOriginalPath)).toInt());
    m_projectDirectory = settings.value("general/projectDirectory", "").toString();

    m_renderPresets.clear();
    int renderPresetsCount = settings.beginReadArray("renderPresets");
    for (int i = 0; i < renderPresetsCount; ++i)
    {
        settings.setArrayIndex(i);
        RenderPreset preset;
        preset.name = settings.value("name").toString();
        preset.commandPass1 = settings.value("commandPass1").toString();
        preset.commandPass2 = settings.value("commandPass2").toString();
        preset.targetBitrateKbps = settings.value("targetBitrateKbps", 0).toInt();
        m_renderPresets.append(preset);
    }
    settings.endArray();

    m_enabledLogCategories.clear();
    QVariantList enabledCategoriesInts = settings.value("logging/enabledCategories").toList();
    if (enabledCategoriesInts.isEmpty())
    {
        m_enabledLogCategories.insert(LogCategory::APP);
    }
    else
    {
        for (const QVariant& val : enabledCategoriesInts)
        {
            m_enabledLogCategories.insert(static_cast<LogCategory>(val.toInt()));
        }
    }

    if (m_renderPresets.isEmpty())
    {
        loadDefaults();
        save();
    }
    else
    {
        const int schemaVersion = settings.value("renderPresets/schemaVersion", 1).toInt();
        if (schemaVersion < 2)
        {
            const QSet<QString> standardNames = {QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)"),
                                                 QStringLiteral("CPU (libx265, 2-прохода)"),
                                                 QStringLiteral("INTEL (hevc_qsv, 1-проход)")};
            bool changed = false;
            for (auto& preset : m_renderPresets)
            {
                if (standardNames.contains(preset.name))
                {
                    if (preset.commandPass1.contains(QLatin1String("-b:a 256k")))
                    {
                        preset.commandPass1.replace(QLatin1String("-b:a 256k"), QLatin1String("-b:a 320k"));
                        changed = true;
                    }
                    if (preset.commandPass2.contains(QLatin1String("-b:a 256k")))
                    {
                        preset.commandPass2.replace(QLatin1String("-b:a 256k"), QLatin1String("-b:a 320k"));
                        changed = true;
                    }
                }
            }
            settings.setValue("renderPresets/schemaVersion", 2);
            if (changed)
            {
                save();
            }
        }
    }
}

void AppSettings::save()
{
    QMutexLocker lock(&m_mutex);
    QSettings settings;
    settings.setValue("webUi/host", m_qbittorrentHost);
    settings.setValue("webUi/port", m_qbittorrentPort);
    settings.setValue("webUi/user", m_qbittorrentUser);
    settings.setValue("webUi/password", m_qbittorrentPassword);
    settings.setValue("paths/mkvmerge", m_mkvmergePath);
    settings.setValue("paths/mkvextract", m_mkvextractPath);
    settings.setValue("paths/ffmpeg", m_ffmpegPath);
    settings.setValue("paths/mp4box", m_mp4boxPath);
    settings.setValue("paths/qbittorrent", m_qbittorrentPath);
    settings.setValue("paths/nugenAmb", m_nugenAmbPath);
    settings.setValue("general/setupCompleted", m_setupCompleted);
    settings.setValue("general/deleteTempFiles", m_deleteTempFiles);
    settings.setValue("general/userFileAction", static_cast<int>(m_userFileAction));
    settings.setValue("general/projectDirectory", m_projectDirectory);

    settings.beginWriteArray("renderPresets");
    for (int i = 0; i < m_renderPresets.size(); ++i)
    {
        settings.setArrayIndex(i);
        settings.setValue("name", m_renderPresets[i].name);
        settings.setValue("commandPass1", m_renderPresets[i].commandPass1);
        settings.setValue("commandPass2", m_renderPresets[i].commandPass2);
        settings.setValue("targetBitrateKbps", m_renderPresets[i].targetBitrateKbps);
    }
    settings.endArray();
    settings.setValue("renderPresets/schemaVersion", 2);

    QVariantList enabledCategoriesInts;
    for (const auto& category : m_enabledLogCategories)
    {
        enabledCategoriesInts.append(static_cast<int>(category));
    }
    settings.setValue("logging/enabledCategories", enabledCategoriesInts);
}

QList<RenderPreset> AppSettings::defaultRenderPresets()
{
    RenderPreset nvenc, cpu_2pass, intel;

    // Команды содержат универсальный плейсхолдер %SIGNS%
    // WorkflowManager подставит туда свой _signs.ass
    // ManualRenderer подставит туда %INPUT% с нужным номером дорожки субтитров/субтитры указанные вручную или
    // удалит фильтр %INPUT% - входной файл в кавычках %OUTPUT% - выходной файл в кавычках %SIGNS% - экранированный
    // путь к файлу с надписями для фильтра subtitles

    nvenc.name = "NVIDIA (hevc_nvenc, 1-проход)";
    nvenc.commandPass1 =
        "ffmpeg -y -hide_banner -i \"%INPUT%\" -vf \"subtitles=%SIGNS%\" -c:v hevc_nvenc -preset p7 -tune hq "
        "-profile:v main -rc vbr -b:v 4M -minrate 4M -maxrate 8M -bufsize 16M -rc-lookahead 32 -spatial-aq 1 "
        "-aq-strength 15 -multipass 2 -2pass 1 -c:a aac -b:a 320k -map 0:v:0 -map 0:a:m:language:rus -tag:v hvc1 "
        "-map_metadata -1 -movflags +faststart \"%OUTPUT%\"";
    nvenc.targetBitrateKbps = 4000;
    cpu_2pass.name = "CPU (libx265, 2-прохода)";
    cpu_2pass.commandPass1 =
        "ffmpeg -y -hide_banner -i \"%INPUT%\" -vf \"subtitles=%SIGNS%\" -c:v libx265 -b:v 4000k -preset medium "
        "-x265-params pass=1 -an -f mp4 NUL"; // Для Windows, для Linux /dev/null
    cpu_2pass.commandPass2 = "ffmpeg -y -hide_banner -i \"%INPUT%\" -vf \"subtitles=%SIGNS%\" -c:v libx265 -b:v "
                             "4000k -preset medium -x265-params pass=2 -c:a aac -b:a 320k -map 0:v:0 -map "
                             "0:a:m:language:rus -tag:v hvc1 -map_metadata -1 -movflags +faststart \"%OUTPUT%\"";
    cpu_2pass.targetBitrateKbps = 4000;
    intel.name = "INTEL (hevc_qsv, 1-проход)";
    intel.commandPass1 =
        "ffmpeg -y -hide_banner -i \"%INPUT%\" -vf \"subtitles=%SIGNS%\" -c:v hevc_qsv -rate_control VBR -b:v "
        "4150k -minrate 4100k -maxrate 8000k -bufsize 8000k -g 48 -look_ahead 1 -look_ahead_depth 32 -preset slow "
        "-profile:v main -low_power 0 -c:a aac -b:a 320k -map 0:v:0 -map 0:a:m:language:rus -tag:v hvc1 "
        "-map_metadata -1 -movflags +faststart \"%OUTPUT%\"";
    intel.targetBitrateKbps = 4000;

    return {nvenc, cpu_2pass, intel};
}

void AppSettings::loadDefaults()
{
    if (m_renderPresets.isEmpty())
    {
        m_renderPresets = defaultRenderPresets();
    }
}

RenderPreset AppSettings::findRenderPreset(const QString& name) const
{
    QMutexLocker lock(&m_mutex);
    for (const auto& preset : m_renderPresets)
    {
        if (preset.name == name)
            return preset;
    }
    return m_renderPresets.isEmpty() ? RenderPreset() : m_renderPresets.first();
}

// Геттеры и сеттеры
QSet<LogCategory> AppSettings::enabledLogCategories() const
{
    QMutexLocker lock(&m_mutex);
    return m_enabledLogCategories;
}
void AppSettings::setEnabledLogCategories(const QSet<LogCategory>& categories)
{
    QMutexLocker lock(&m_mutex);
    m_enabledLogCategories = categories;
}
QString AppSettings::qbittorrentHost() const
{
    QMutexLocker lock(&m_mutex);
    return m_qbittorrentHost;
}
void AppSettings::setQbittorrentHost(const QString& host)
{
    QMutexLocker lock(&m_mutex);
    m_qbittorrentHost = host;
}
int AppSettings::qbittorrentPort() const
{
    QMutexLocker lock(&m_mutex);
    return m_qbittorrentPort;
}
void AppSettings::setQbittorrentPort(int port)
{
    QMutexLocker lock(&m_mutex);
    m_qbittorrentPort = port;
}
QString AppSettings::qbittorrentUser() const
{
    QMutexLocker lock(&m_mutex);
    return m_qbittorrentUser;
}
void AppSettings::setQbittorrentUser(const QString& user)
{
    QMutexLocker lock(&m_mutex);
    m_qbittorrentUser = user;
}
QString AppSettings::qbittorrentPassword() const
{
    QMutexLocker lock(&m_mutex);
    return m_qbittorrentPassword;
}
void AppSettings::setQbittorrentPassword(const QString& password)
{
    QMutexLocker lock(&m_mutex);
    m_qbittorrentPassword = password;
}
QString AppSettings::mkvmergePath() const
{
    QMutexLocker lock(&m_mutex);
    return m_mkvmergePath;
}
void AppSettings::setMkvmergePath(const QString& path)
{
    QMutexLocker lock(&m_mutex);
    m_mkvmergePath = path;
}
QString AppSettings::mkvextractPath() const
{
    QMutexLocker lock(&m_mutex);
    return m_mkvextractPath;
}
void AppSettings::setMkvextractPath(const QString& path)
{
    QMutexLocker lock(&m_mutex);
    m_mkvextractPath = path;
}
QString AppSettings::mkvpropeditPath() const
{
    QMutexLocker lock(&m_mutex);
    const QString kAppDir = QCoreApplication::applicationDirPath();
    QString candidate = QDir(kAppDir).filePath(QStringLiteral("tools/mkvpropedit.exe"));
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    candidate = QDir(kAppDir).filePath(QStringLiteral("mkvpropedit.exe"));
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    const QFileInfo mkvmergeInfo(m_mkvmergePath);
    candidate = QDir(mkvmergeInfo.absolutePath()).filePath(QStringLiteral("mkvpropedit.exe"));
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    const QString inPath = QStandardPaths::findExecutable(QStringLiteral("mkvpropedit.exe"));
    if (!inPath.isEmpty())
    {
        return QDir::toNativeSeparators(inPath);
    }

    return QDir::toNativeSeparators(candidate);
}
QString AppSettings::ffmpegPath() const
{
    QMutexLocker lock(&m_mutex);
    return m_ffmpegPath;
}
void AppSettings::setFfmpegPath(const QString& path)
{
    QMutexLocker lock(&m_mutex);
    if (m_ffmpegPath != path)
    {
        m_ffmpegPath = path;
        m_aacAtCodecChecked = false;
        m_hasAacAtCodec = false;
    }
}

QString AppSettings::ffprobePath() const
{
    QMutexLocker lock(&m_mutex);
    // 1. Ищем в tools/ рядом с exe
    const QString kAppDir = QCoreApplication::applicationDirPath();
    QString candidate = QDir(kAppDir).filePath("tools/ffprobe.exe");
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    // 2. Ищем рядом с exe
    candidate = QDir(kAppDir).filePath("ffprobe.exe");
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    // 3. Ищем рядом с ffmpeg
    QFileInfo ffmpegInfo(m_ffmpegPath);
    candidate = QDir(ffmpegInfo.absolutePath()).filePath("ffprobe.exe");
    if (QFileInfo::exists(candidate))
    {
        return QDir::toNativeSeparators(candidate);
    }

    // 4. Ищем в PATH
    QString inPath = QStandardPaths::findExecutable("ffprobe.exe");
    if (!inPath.isEmpty())
    {
        return QDir::toNativeSeparators(inPath);
    }

    // 5. Фоллбэк — вернём предполагаемый путь (вызывающий код проверит существование)
    return QDir::toNativeSeparators(candidate);
}
QString AppSettings::qbittorrentPath() const
{
    QMutexLocker lock(&m_mutex);
    return m_qbittorrentPath;
}
void AppSettings::setQbittorrentPath(const QString& path)
{
    QMutexLocker lock(&m_mutex);
    m_qbittorrentPath = path;
}
QString AppSettings::nugenAmbPath() const
{
    QMutexLocker lock(&m_mutex);
    return m_nugenAmbPath;
}
void AppSettings::setNugenAmbPath(const QString& path)
{
    QMutexLocker lock(&m_mutex);
    m_nugenAmbPath = path;
}
QString AppSettings::mp4boxPath() const
{
    QMutexLocker lock(&m_mutex);
    return m_mp4boxPath;
}
void AppSettings::setMp4boxPath(const QString& path)
{
    QMutexLocker lock(&m_mutex);
    m_mp4boxPath = path;
}
bool AppSettings::deleteTempFiles() const
{
    QMutexLocker lock(&m_mutex);
    return m_deleteTempFiles;
}
void AppSettings::setDeleteTempFiles(bool enabled)
{
    QMutexLocker lock(&m_mutex);
    m_deleteTempFiles = enabled;
}
UserFileAction AppSettings::userFileAction() const
{
    QMutexLocker lock(&m_mutex);
    return m_userFileAction;
}
void AppSettings::setUserFileAction(UserFileAction action)
{
    QMutexLocker lock(&m_mutex);
    m_userFileAction = action;
}
QString AppSettings::projectDirectory() const
{
    QMutexLocker lock(&m_mutex);
    return m_projectDirectory;
}
void AppSettings::setProjectDirectory(const QString& directory)
{
    QMutexLocker lock(&m_mutex);
    m_projectDirectory = directory;
}
QString AppSettings::effectiveProjectDirectory() const
{
    QMutexLocker lock(&m_mutex);
    return m_projectDirectory.isEmpty() ? QStringLiteral("downloads") : m_projectDirectory;
}
bool AppSettings::isNugenAmbAvailable() const
{
    QMutexLocker lock(&m_mutex);
    if (m_nugenAmbPath.isEmpty())
    {
        return false;
    }

    QFileInfo nugenInfo(m_nugenAmbPath);
    if (!nugenInfo.exists())
    {
        return false;
    }

    const QString ambCmdPath = nugenInfo.dir().filePath("AMBCmd.exe");
    return QFileInfo::exists(ambCmdPath);
}
QList<RenderPreset> AppSettings::renderPresets() const
{
    QMutexLocker lock(&m_mutex);
    return m_renderPresets;
}
void AppSettings::setRenderPresets(const QList<RenderPreset>& presets)
{
    QMutexLocker lock(&m_mutex);
    m_renderPresets = presets;
}
bool AppSettings::hasAacAtCodec() const
{
    QMutexLocker lock(&m_mutex);
    if (!m_aacAtCodecChecked)
    {
        m_aacAtCodecChecked = true;
        if (QFileInfo::exists(m_ffmpegPath))
        {
            QProcess process;
            process.start(m_ffmpegPath, {"-encoders"});
            if (process.waitForFinished(5000))
            {
                QString output = process.readAllStandardOutput();
                m_hasAacAtCodec = output.contains("aac_at");
            }
            else
            {
                process.kill();
                process.waitForFinished(1000);
            }
        }
    }
    return m_hasAacAtCodec;
}

bool AppSettings::isSetupCompleted() const
{
    QMutexLocker lock(&m_mutex);
    return m_setupCompleted;
}

void AppSettings::setSetupCompleted(bool completed)
{
    QMutexLocker lock(&m_mutex);
    m_setupCompleted = completed;
}
