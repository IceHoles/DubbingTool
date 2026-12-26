#include "appsettings.h"
#include "audioprocessor.h"
#include "fakeprocessrunner.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <QtTest/QtTest>

class AudioProcessorTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void testBuildConversionArgsAac320k();
    void testBuildConversionArgsAacStereo20();
    void testBuildConversionArgsEac3_51();
    void testBuildConversionArgsFlac();
    void testProbeAudioInfoVariants();
    void testNugenNamingAndFileHelpers();
    void testStartConversionWithFakeRunner();
    void testStartNormalizationWithFakeRunner();
    void testConvertAudioSyncWithFakeRunner();
};

void AudioProcessorTest::initTestCase()
{
    AppSettings::instance().setFfmpegPath(QStringLiteral("ffmpeg.exe"));
}

void AudioProcessorTest::testBuildConversionArgsAac320k()
{
    const QString input = QStringLiteral("input.wav");
    const QString output = QStringLiteral("output.mka");
    const QString progressLog = QStringLiteral("log.txt");

    const QStringList args =
        AudioProcessor::buildConversionArgs(input, output, QStringLiteral("aac"), 320, progressLog);

    QVERIFY(args.contains(QStringLiteral("-y")));
    QVERIFY(args.contains(QStringLiteral("-i")));
    QVERIFY(args.contains(input));
    QVERIFY(args.contains(output));
    QVERIFY(args.contains(QStringLiteral("-b:a")));

    const int idxBitrate = args.indexOf(QStringLiteral("-b:a"));
    QCOMPARE(args.at(idxBitrate + 1), QStringLiteral("320k"));
    QVERIFY(args.contains(QStringLiteral("-progress")));
}

void AudioProcessorTest::testBuildConversionArgsAacStereo20()
{
    const QStringList args =
        AudioProcessor::buildConversionArgs(QStringLiteral("voice_51.wav"), QStringLiteral("voice_20.m4a"),
                                            QStringLiteral("aac"), 320, QString(), 2, 48000);

    QVERIFY(args.contains(QStringLiteral("-b:a")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("320k"));
    QVERIFY(args.contains(QStringLiteral("-ac")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-ac")) + 1), QStringLiteral("2"));
    QVERIFY(args.contains(QStringLiteral("-ar")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-ar")) + 1), QStringLiteral("48000"));
}

void AudioProcessorTest::testBuildConversionArgsEac3_51()
{
    const QStringList args =
        AudioProcessor::buildConversionArgs(QStringLiteral("voice_51.wav"), QStringLiteral("voice.eac3"),
                                            QStringLiteral("eac3"), AppSettings::kDefaultEac3BitrateKbps);

    QVERIFY(args.contains(QStringLiteral("-c:a")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-c:a")) + 1), QStringLiteral("eac3"));
    QVERIFY(args.contains(QStringLiteral("-b:a")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("640k"));
    QVERIFY(args.contains(QStringLiteral("-ac")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-ac")) + 1), QStringLiteral("6"));
    QVERIFY(args.contains(QStringLiteral("-ar")));
    QCOMPARE(args.at(args.indexOf(QStringLiteral("-ar")) + 1), QStringLiteral("48000"));
}

void AudioProcessorTest::testBuildConversionArgsFlac()
{
    const QString input = QStringLiteral("input.wav");
    const QString output = QStringLiteral("output.flac");

    const QStringList args = AudioProcessor::buildConversionArgs(input, output, QStringLiteral("flac"));

    QVERIFY(args.contains(QStringLiteral("-c:a")));
    const int idxCodec = args.indexOf(QStringLiteral("-c:a"));
    QCOMPARE(args.at(idxCodec + 1), QStringLiteral("flac"));
    QVERIFY(!args.contains(QStringLiteral("-b:a")));
}

void AudioProcessorTest::testProbeAudioInfoVariants()
{
    FakeProcessRunner fakeRunner;

    // 6-channel PCM
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(R"({"streams":[{"codec_name":"pcm_s24le","channels":6}],"format":{"duration":"1420.5"}})"));
    AudioProbeInfo info = AudioProcessor::probeAudioInfo(QStringLiteral("voice_51.wav"), &fakeRunner);
    QCOMPARE(info.codecName, QStringLiteral("pcm_s24le"));
    QCOMPARE(info.channels, 6);
    QVERIFY(qAbs(info.durationSec - 1420.5) < 0.01);
    QVERIFY(info.isPcm6Channel());

    // 2-channel PCM
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(R"({"streams":[{"codec_name":"pcm_s16le","channels":2}],"format":{"duration":"60.0"}})"));
    info = AudioProcessor::probeAudioInfo(QStringLiteral("voice_20.wav"), &fakeRunner);
    QCOMPARE(info.channels, 2);
    QVERIFY(!info.isPcm6Channel());

    // 6-channel FLAC (not PCM)
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(
            R"({"streams":[{"codec_name":"flac","channels":6,"sample_fmt":"s32","bits_per_raw_sample":"24"}],"format":{"duration":"60.0"}})"));
    info = AudioProcessor::probeAudioInfo(QStringLiteral("voice_51.flac"), &fakeRunner);
    QCOMPARE(info.codecName, QStringLiteral("flac"));
    QCOMPARE(info.channels, 6);
    QCOMPARE(info.sampleFmt, QStringLiteral("s32"));
    QCOMPARE(info.bitsPerRawSample, 24);
    QVERIFY(!info.isPcm());
    QVERIFY(!info.isPcm6Channel());
    QVERIFY(info.isFlac());
    QVERIFY(info.isLosslessForTvoe());
    QCOMPARE(info.preferredPcmCodec(), QStringLiteral("pcm_s24le"));

    // 16-bit FLAC
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(
            R"({"streams":[{"codec_name":"flac","channels":2,"sample_fmt":"s16","bits_per_raw_sample":16}],"format":{"duration":"60.0"}})"));
    info = AudioProcessor::probeAudioInfo(QStringLiteral("voice_16.flac"), &fakeRunner);
    QVERIFY(info.isFlac());
    QVERIFY(info.isLosslessForTvoe());
    QCOMPARE(info.bitsPerRawSample, 16);
    QCOMPARE(info.preferredPcmCodec(), QStringLiteral("pcm_s16le"));

    // Lossy AAC is not lossless for TVOЁ
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(R"({"streams":[{"codec_name":"aac","channels":2}],"format":{"duration":"60.0"}})"));
    info = AudioProcessor::probeAudioInfo(QStringLiteral("voice.mka"), &fakeRunner);
    QVERIFY(!info.isLosslessForTvoe());

    // PCM conversion args
    const QStringList pcm24Args = AudioProcessor::buildConversionArgs(
        QStringLiteral("in.flac"), QStringLiteral("out.wav"), QStringLiteral("pcm_s24le"));
    QVERIFY(pcm24Args.contains(QStringLiteral("-c:a")));
    QCOMPARE(pcm24Args.at(pcm24Args.indexOf(QStringLiteral("-c:a")) + 1), QStringLiteral("pcm_s24le"));

    const QStringList pcm16Args = AudioProcessor::buildConversionArgs(
        QStringLiteral("in.flac"), QStringLiteral("out.wav"), QStringLiteral("pcm_s16le"));
    QVERIFY(pcm16Args.contains(QStringLiteral("-c:a")));
    QCOMPARE(pcm16Args.at(pcm16Args.indexOf(QStringLiteral("-c:a")) + 1), QStringLiteral("pcm_s16le"));
}

void AudioProcessorTest::testNugenNamingAndFileHelpers()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputWav = tempDir.filePath(QStringLiteral("episode_01.wav"));
    QFile file(inputWav);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("DUMMY_AUDIO_DATA");
    file.close();

    const QString tempWav = AudioProcessor::getTempNugenWavPath(inputWav);
    const QString correctedTempWav = AudioProcessor::getCorrectedNugenWavPath(inputWav);
    const QString finalWav = AudioProcessor::getFinalCorrectedWavPath(inputWav);

    QCOMPARE(tempWav, tempDir.filePath(QStringLiteral("temp_audio_for_nugen.wav")));
    QCOMPARE(correctedTempWav, tempDir.filePath(QStringLiteral("temp_audio_for_nugen_corrected.wav")));
    QCOMPARE(finalWav, tempDir.filePath(QStringLiteral("episode_01_corrected.wav")));

    QString preparedTemp;
    QVERIFY(AudioProcessor::prepareNugenFiles(inputWav, preparedTemp));
    QVERIFY(QFile::exists(tempWav));

    // Simulate NUGEN creating the corrected file
    QFile correctedFile(correctedTempWav);
    QVERIFY(correctedFile.open(QIODevice::WriteOnly));
    correctedFile.write("CORRECTED_DATA");
    correctedFile.close();

    QString resolvedFinal;
    QString errorMsg;
    QVERIFY(AudioProcessor::finalizeNugenFiles(inputWav, resolvedFinal, &errorMsg));
    QCOMPARE(resolvedFinal, finalWav);
    QVERIFY(QFile::exists(finalWav));
    QVERIFY(!QFile::exists(tempWav));
    QVERIFY(!QFile::exists(correctedTempWav));
}

void AudioProcessorTest::testStartConversionWithFakeRunner()
{
    FakeProcessRunner fakeRunner;
    AudioProcessor processor(&fakeRunner);

    QSignalSpy spyFinished(&processor, &AudioProcessor::conversionFinished);

    const QString input = QStringLiteral("audio.wav");
    const QString output = QStringLiteral("audio.mka");

    QVERIFY(processor.startConversion(input, output, QStringLiteral("aac"), 320));

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    const QList<QVariant> args = spyFinished.takeFirst();
    QCOMPARE(args.at(0).toBool(), true);
    QCOMPARE(args.at(1).toString(), output);

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
    const auto& call = starts.first();
    QVERIFY(call.arguments.contains(QStringLiteral("320k")));
    QVERIFY(call.arguments.contains(QStringLiteral("-progress")));
    const int idxProgress = call.arguments.indexOf(QStringLiteral("-progress"));
    QVERIFY(idxProgress >= 0 && idxProgress + 1 < call.arguments.size());
    QVERIFY(!call.arguments.at(idxProgress + 1).isEmpty());
}

void AudioProcessorTest::testStartNormalizationWithFakeRunner()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString ambExe = tempDir.filePath(QStringLiteral("AMBCmd.exe"));
    QFile dummyExe(ambExe);
    QVERIFY(dummyExe.open(QIODevice::WriteOnly));
    dummyExe.close();

    AppSettings::instance().setNugenAmbPath(ambExe);

    const QString inputWav = tempDir.filePath(QStringLiteral("voice.wav"));
    QFile dummyWav(inputWav);
    QVERIFY(dummyWav.open(QIODevice::WriteOnly));
    dummyWav.close();

    FakeProcessRunner fakeRunner;
    AudioProcessor processor(&fakeRunner);
    processor.setManageNugenGui(false);
    processor.setNugenLaunchDelayMs(0); // instant launch for tests

    // Simulate NUGEN AMB writing corrected file
    const QString correctedTemp = AudioProcessor::getCorrectedNugenWavPath(inputWav);
    QFile dummyCorrected(correctedTemp);
    QVERIFY(dummyCorrected.open(QIODevice::WriteOnly));
    dummyCorrected.close();

    QSignalSpy spyFinished(&processor, &AudioProcessor::normalizationFinished);
    QVERIFY(processor.startNormalization(inputWav));

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    const QList<QVariant> args = spyFinished.takeFirst();
    QCOMPARE(args.at(0).toBool(), true);
    QCOMPARE(args.at(1).toString(), AudioProcessor::getFinalCorrectedWavPath(inputWav));

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
    QCOMPARE(starts.first().program, ambExe);
}

void AudioProcessorTest::testConvertAudioSyncWithFakeRunner()
{
    FakeProcessRunner fakeRunner;
    fakeRunner.setCustomExecuteResponse(QStringLiteral("ffmpeg"), true, QByteArray());

    AudioProcessor processor(&fakeRunner);
    const bool ok =
        processor.convertAudio(QStringLiteral("in.wav"), QStringLiteral("out.mka"), QStringLiteral("aac"), 320);
    QVERIFY(ok);

    const auto execs = fakeRunner.executeInvocations();
    QVERIFY(!execs.isEmpty());
    QVERIFY(execs.first().arguments.contains(QStringLiteral("320k")));
}

QTEST_MAIN(AudioProcessorTest)
#include "audioprocessor_test.moc"
