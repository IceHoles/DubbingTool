#ifndef MANUALASSEMBLER_H
#define MANUALASSEMBLER_H

#include "appsettings.h"
#include "audioprocessor.h"
#include "iprocessrunner.h"

#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QVariantMap>

class IProcessRunner;

class ManualAssembler : public QObject
{
    Q_OBJECT

public:
    explicit ManualAssembler(const QVariantMap& params, QObject* parent = nullptr,
                             IProcessRunner* processRunner = nullptr);
    ~ManualAssembler() override;
    void start();
    IProcessRunner* getProcessRunner() const
    {
        return m_processRunner;
    }
    IProcessRunner* getProcessManager() const
    {
        return m_processRunner;
    }

    static QString suggestOutputFileName(const QString& videoPath);
    static QString sanitizeOutputFileName(const QString& outputName);
    static QString deriveTvoeOutputFileName(const QString& outputName);
    static QString computeOutputPath(const QVariantMap& params, QString* outTargetDir = nullptr);
    static bool conflictsWithInputPaths(const QString& outputPath, const QVariantMap& params,
                                        QString* conflictingInput = nullptr);

public slots:
    void cancelOperation();

signals:
    void logMessage(const QString&, LogCategory, LogLevel = LogLevel::Info);
    void progressUpdated(int percentage, const QString& stageName = "");
    /// Emitted when the worker stops. \a success is true only after MKV was built successfully.
    void finished(bool success);

private slots:
    void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void onProcessText(const QString& output);
    void onNormalizationFinished(bool success, const QString& outputPath);
    void onConversionFinished(bool success, const QString& outputPath);

private:
    void normalizeAudio();
    void convertAudio();
    void prepareTvoeAudioAndAssemble();
    void processSubtitlesAndAssemble();
    QString resolveChaptersPathForMkvMerge();
    bool resolveOutputPath(QString& outFullPath, QString& outTargetDir);
    void cleanupTempFiles();
    void assemble();
    void assembleTvoeMaster();

    QVariantMap m_params;
    IProcessRunner* m_processRunner = nullptr;
    AudioProcessor* m_audioProcessor = nullptr;
    bool m_ownsProcessRunner = false;

    enum class Step
    {
        Idle,
        NormalizingAudio,
        ConvertingAudio,
        AssemblingMkv
    };
    Step m_currentStep = Step::Idle;
    bool m_finishedEmitted = false;

    QString m_finalMkvPath;
    QString m_tempTvoeSrtPath;
    QString m_tempTvoePcmWavPath;
    QStringList m_tempFilesToClean;
    QStringList m_lastMkvmergeLines;
};

#endif // MANUALASSEMBLER_H
