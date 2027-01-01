#ifndef MANUALRENDERER_H
#define MANUALRENDERER_H

#include "appsettings.h"
#include "chapterhelper.h"
#include "mediaprobe.h"
#include "renderhelper.h"

#include <QDir>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QStringList>
#include <QVariantMap>

class IProcessRunner;

enum class RenderState
{
    Init,
    VideoPass1,
    VideoPass2,
    AudioPass,
    MuxMP4Box
};

inline QString escapePathForFfmpegFilter(const QString& path)
{
    QString escaped = QDir::toNativeSeparators(path);
    escaped.replace("\\", "/");
    // "C\:/path"
    escaped.replace(":", "\\:");
    // Docs: "Inside a single-quoted string, a single quote can be included by escaping it with a backslash."
    escaped.replace("'", "\\'");
    return escaped;
}

class ManualRenderer : public QObject
{
    Q_OBJECT

public:
    explicit ManualRenderer(const QVariantMap& params, QObject* parent = nullptr,
                            IProcessRunner* processRunner = nullptr);
    ~ManualRenderer() override;

    void start();
    bool parsePreset(const QString& commandTemplate, QStringList& outVideoArgs, QStringList& outAudioArgs);
    IProcessRunner* getProcessRunner() const
    {
        return m_processRunner;
    }
    IProcessRunner* getProcessManager() const
    {
        return m_processRunner;
    }

public slots:
    void cancelOperation();
    void onBitrateCheckResponse(bool accepted, const QString& pass1, const QString& pass2);

signals:
    void logMessage(const QString&, LogCategory, LogLevel = LogLevel::Info);
    void finished();
    void progressUpdated(int percentage, const QString& stageName = "");
    void bitrateCheckRequest(const RenderPreset& preset, double actualBitrate);

private slots:
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessText(const QString& output);
    void onProcessError(const QString& error);
    void onBitrateCheckFinished(RerenderDecision decision, const RenderPreset& newPreset);

private:
#ifdef DUBBINGTOOL_ENABLE_TEST_HOOKS
    friend class ManualRendererTest;
#endif
    void runStep();
    void cleanupTempFiles();
    void emitFinishedOnce();
    QList<ChapterMarker> prepareChapters();

    QVariantMap m_params;
    IProcessRunner* m_processRunner = nullptr;
    bool m_ownsProcessRunner = false;
    RenderPreset m_preset;

    RenderState m_currentState = RenderState::Init;
    bool m_cancelled = false;
    bool m_finishedEmitted = false;
    QPointer<RenderHelper> m_activeRenderHelper;
    qint64 m_sourceDurationS = 0;
    MediaProbeResult m_inputProbeResult;
    QString m_tempExtractedSubsPath;
    QString m_tempFontsDir;
    QString m_outputBaseDir;

    QString m_actualInputMkv;
    QString m_tempVideoMp4;
    QString m_tempAudioM4a;
    QString m_tempChaptersTxt;
    QString m_finalOutputMp4;

    QStringList m_currentVideoArgs;
    QStringList m_currentAudioArgs;
    QStringList m_lastProcessLines;
};

#endif // MANUALRENDERER_H
