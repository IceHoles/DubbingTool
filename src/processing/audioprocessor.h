#ifndef AUDIOPROCESSOR_H
#define AUDIOPROCESSOR_H

#include "appsettings.h"
#include "iprocessrunner.h"

#include <QObject>
#include <QString>
#include <QStringList>

class QTimer;

class AudioProcessor : public QObject
{
    Q_OBJECT

public:
    enum class State
    {
        Idle,
        Normalizing,
        Converting
    };

    explicit AudioProcessor(IProcessRunner* runner = nullptr, QObject* parent = nullptr);
    ~AudioProcessor() override;

    // Asynchronous operations
    bool startNormalization(const QString& inputWav);
    bool startConversion(const QString& inputAudio, const QString& outputAudio,
                         const QString& format = QStringLiteral("aac"),
                         int bitrateKbps = AppSettings::kDefaultAudioBitrateKbps);

    // Synchronous operations
    bool normalizeNugenAmb(const QString& inputWav, QString& outputWav);
    bool convertAudio(const QString& inputAudio, const QString& outputAudio,
                      const QString& format = QStringLiteral("aac"),
                      int bitrateKbps = AppSettings::kDefaultAudioBitrateKbps);

    // State & control
    State state() const
    {
        return m_state;
    }
    void cancel();
    void setNugenLaunchDelayMs(int ms)
    {
        m_nugenLaunchDelayMs = ms;
    }
    void setManageNugenGui(bool enabled)
    {
        m_manageNugenGui = enabled;
    }
    bool manageNugenGui() const
    {
        return m_manageNugenGui;
    }

    // Static utilities
    static QStringList buildConversionArgs(const QString& inputAudio, const QString& outputAudio,
                                           const QString& format = QStringLiteral("aac"),
                                           int bitrateKbps = AppSettings::kDefaultAudioBitrateKbps,
                                           const QString& progressLogPath = QString());
    static QString getTempNugenWavPath(const QString& inputWav);
    static QString getCorrectedNugenWavPath(const QString& inputWav);
    static QString getFinalCorrectedWavPath(const QString& inputWav);
    static bool prepareNugenFiles(const QString& inputWav, QString& tempInputWav);
    static bool finalizeNugenFiles(const QString& inputWav, QString& finalWavPath, QString* errorString = nullptr);
    static void terminateNugenAmbProcess();

signals:
    void logMessage(const QString& message, LogCategory category, LogLevel level = LogLevel::Info);
    void progressUpdated(int value, const QString& status);
    void normalizationFinished(bool success, const QString& outputPath);
    void conversionFinished(bool success, const QString& outputPath);

private slots:
    void onProcessFinished(int exitCode);
    void onProcessOutput(const QString& text);
    void onConversionProgress();

private:
    double probeAudioDuration(const QString& audioPath);
    void cleanupProgressFile();

    IProcessRunner* m_runner = nullptr;
    bool m_ownsRunner = false;
    State m_state = State::Idle;

    // Normalization state
    QString m_originalWavPath;
    bool m_didLaunchNugen = false;
    bool m_manageNugenGui = true;
    int m_nugenLaunchDelayMs = 3000;

    // Conversion state
    QString m_currentInputAudio;
    QString m_currentOutputAudio;
    QString m_progressLogPath;
    QTimer* m_progressTimer = nullptr;
    double m_sourceAudioDurationS = 0.0;
};

#endif // AUDIOPROCESSOR_H
