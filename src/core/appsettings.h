#ifndef APPSETTINGS_H
#define APPSETTINGS_H

#include "releasetemplate.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QObject>
#include <QRecursiveMutex>
#include <QSet>
#include <QSettings>

enum class LogCategory
{
    APP,
    FFMPEG,
    MKVTOOLNIX,
    QBITTORRENT,
    DEBUG
};

enum class LogLevel
{
    Info,
    Warning,
    Error,
    Success
};

enum class UserFileAction
{
    Move,
    Copy,
    UseOriginalPath
};

struct RenderPreset
{
    QString name;
    QString commandPass1;
    QString commandPass2;      // Может быть пустой для однопроходного
    int targetBitrateKbps = 0; // Целевой битрейт в кбит/с. 0 - не проверять.

    bool isTwoPass() const
    {
        return !commandPass2.isEmpty();
    }
};

class AppSettings : public QObject
{
    Q_OBJECT

private:
    explicit AppSettings(QObject* parent = nullptr);
    AppSettings(const AppSettings&) = delete;
    AppSettings& operator=(const AppSettings&) = delete;

public:
    static constexpr int kDefaultAudioBitrateKbps = 320;
    static constexpr int kDefaultEac3BitrateKbps = 640;
    static QString defaultAudioBitrateArg()
    {
        return QStringLiteral("320k");
    }
    static QList<RenderPreset> defaultRenderPresets();

    static AppSettings& instance();
    void load();
    void save();

    QSet<LogCategory> enabledLogCategories() const;
    void setEnabledLogCategories(const QSet<LogCategory>& categories);
    QString qbittorrentHost() const;
    void setQbittorrentHost(const QString& host);
    int qbittorrentPort() const;
    void setQbittorrentPort(int port);
    QString qbittorrentUser() const;
    void setQbittorrentUser(const QString& user);
    QString qbittorrentPassword() const;
    void setQbittorrentPassword(const QString& password);
    QString mkvmergePath() const;
    void setMkvmergePath(const QString& path);
    QString mkvextractPath() const;
    void setMkvextractPath(const QString& path);
    QString mkvpropeditPath() const;
    QString ffmpegPath() const;
    void setFfmpegPath(const QString& path);
    QString ffprobePath() const;
    QString qbittorrentPath() const;
    void setQbittorrentPath(const QString& path);
    QString nugenAmbPath() const;
    void setNugenAmbPath(const QString& path);
    QString mp4boxPath() const;
    void setMp4boxPath(const QString& path);
    bool deleteTempFiles() const;
    void setDeleteTempFiles(bool enabled);
    UserFileAction userFileAction() const;
    void setUserFileAction(UserFileAction action);
    QString projectDirectory() const;
    void setProjectDirectory(const QString& directory);
    [[nodiscard]] QString effectiveProjectDirectory() const;
    [[nodiscard]] bool isNugenAmbAvailable() const;
    QList<RenderPreset> renderPresets() const;
    void setRenderPresets(const QList<RenderPreset>& presets);
    RenderPreset findRenderPreset(const QString& name) const;
    bool isSetupCompleted() const;
    void setSetupCompleted(bool completed);

    bool hasAacAtCodec() const;

private:
    void loadDefaults();
    mutable QRecursiveMutex m_mutex;
    bool m_setupCompleted = false;
    mutable bool m_aacAtCodecChecked = false;
    mutable bool m_hasAacAtCodec = false;
    QSet<LogCategory> m_enabledLogCategories;
    QString m_qbittorrentHost;
    int m_qbittorrentPort = 8080;
    QString m_qbittorrentUser;
    QString m_qbittorrentPassword;
    QString m_mkvmergePath;
    QString m_mkvextractPath;
    QString m_ffmpegPath;
    QString m_qbittorrentPath;
    QString m_nugenAmbPath;
    QString m_mp4boxPath;
    bool m_deleteTempFiles = false;
    UserFileAction m_userFileAction = UserFileAction::Move;
    QString m_projectDirectory;
    QList<RenderPreset> m_renderPresets;
};

#endif // APPSETTINGS_H
