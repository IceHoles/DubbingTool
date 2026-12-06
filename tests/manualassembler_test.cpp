#include "appsettings.h"
#include "fakeprocessrunner.h"
#include "manualassembler.h"

#include <QDir>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <QtTest/QtTest>

class ManualAssemblerTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase();
    void testDirectAssemblyFromContainer();
    void testEmptyPathsNotAddedToArgs();
    void testEmptySubAuthorDoesNotProduceBrackets();
    void testMkvmergeWarningExitCode1Succeeds();
    void testAudioConversionUses320k();
    void testSuggestOutputFileName();
    void testSanitizeOutputFileNameAndWorkDir();
    void testMkvmergeFailureLogsBufferedOutput();
    void testAudioConversion6ChPcmUsesEac3640k();
    void testAudioConversion2ChPcmRejectsEac3FallbackToAac();
    void testAudioConversionPreEncodedEac3IsNotReencoded();
    void testFinishedNotEmittedBeforeMkvmergeCompletes();
};

void ManualAssemblerTest::initTestCase()
{
    AppSettings::instance().setMkvmergePath(QStringLiteral("mkvmerge.exe"));
    AppSettings::instance().setFfmpegPath(QStringLiteral("ffmpeg.exe"));
}

void ManualAssemblerTest::testDirectAssemblyFromContainer()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("sample.mp4");
    params["videoTrackId"] = 1;
    params["useAudioFromVideo"] = true;
    params["audioTrackFromVideoId"] = 2;
    params["russianAudioPath"] = tempDir.filePath("voice.mka");
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = false;

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);

    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
    const auto& mkvmergeCall = starts.last();
    const QStringList args = mkvmergeCall.arguments;

    QVERIFY(args.contains("--video-tracks"));
    int idxVideo = args.indexOf("--video-tracks");
    QCOMPARE(args.at(idxVideo + 1), QStringLiteral("1"));

    QVERIFY(args.contains("--audio-tracks"));
    int idxAudio = args.indexOf("--audio-tracks");
    QCOMPARE(args.at(idxAudio + 1), QStringLiteral("2"));

    QVERIFY(args.contains("--no-subtitles"));
    QVERIFY(args.contains("--no-attachments"));

    QVERIFY(args.contains("--track-order"));
    int idxOrder = args.indexOf("--track-order");
    QCOMPARE(args.at(idxOrder + 1), QStringLiteral("0:1,1:0,0:2"));
}

void ManualAssemblerTest::testEmptyPathsNotAddedToArgs()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("video.mkv");
    params["russianAudioPath"] = "";
    params["subtitlesPath"] = "";
    params["signsPath"] = "";
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = false;

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);

    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
    const QStringList args = starts.last().arguments;

    for (const QString& arg : args)
    {
        QVERIFY2(!arg.isEmpty(), "Empty argument passed to mkvmerge");
    }
}

void ManualAssemblerTest::testEmptySubAuthorDoesNotProduceBrackets()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("video.mkv");
    params["subtitlesPath"] = tempDir.filePath("dialogs.ass");
    params["studio"] = "DubStudio";
    params["subAuthor"] = "";
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = false;

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);

    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
    const QStringList args = starts.last().arguments;

    for (const QString& arg : args)
    {
        QVERIFY2(!arg.contains("[]"), "Found empty brackets '[]' in arguments");
        QVERIFY2(!arg.contains("[ ]"), "Found empty brackets '[ ]' in arguments");
    }
}

void ManualAssemblerTest::testMkvmergeWarningExitCode1Succeeds()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("video.mkv");
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = false;

    FakeProcessRunner fakeRunner;
    fakeRunner.setAsyncExitCode(1); // mkvmerge exit code 1 (warning)

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);

    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);
}

void ManualAssemblerTest::testAudioConversionUses320k()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("video.mkv");
    params["russianAudioPath"] = tempDir.filePath("raw_audio.wav");
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = true;
    params["convertAudioFormat"] = "aac";

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);

    assembler.start();

    QTRY_VERIFY_WITH_TIMEOUT(!fakeRunner.startInvocations().isEmpty(), 5000);

    const auto starts = fakeRunner.startInvocations();
    const auto& firstCall = starts.first(); // ffmpeg audio conversion pass
    const QStringList args = firstCall.arguments;

    QVERIFY(args.contains("-b:a"));
    int idxBitrate = args.indexOf("-b:a");
    QCOMPARE(args.at(idxBitrate + 1), QStringLiteral("320k"));
    QVERIFY(!args.contains("256k"));
}

void ManualAssemblerTest::testSuggestOutputFileName()
{
    // Space before episode number
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Title 05.mp4")),
             QStringLiteral("[DUB] Title - 05.mkv"));

    // Underscore before episode number
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Title_05.mkv")),
             QStringLiteral("[DUB] Title - 05.mkv"));

    // Already has spaced hyphen
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Title - 05.mp4")),
             QStringLiteral("[DUB] Title - 05.mkv"));

    // Hyphen without spaces normalized
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Title-05.mkv")),
             QStringLiteral("[DUB] Title - 05.mkv"));

    // Numbers in title before episode number
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Mob Psycho 100 05.mp4")),
             QStringLiteral("[DUB] Mob Psycho 100 - 05.mkv"));

    // 4-digit year should not be treated as episode number
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Movie 2026.mp4")),
             QStringLiteral("[DUB] Movie 2026.mkv"));

    // Tags/resolution in brackets
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("Show 01 [1080p].mkv")),
             QStringLiteral("[DUB] Show - 01 [1080p].mkv"));

    // Repeated [DUB] prefix should not be duplicated
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("[DUB] Title - 05.mkv")),
             QStringLiteral("[DUB] Title - 05.mkv"));

    // Only tags without main part should not have leading space
    QCOMPARE(ManualAssembler::suggestOutputFileName(QStringLiteral("[1080p].mp4")),
             QStringLiteral("[DUB] [1080p].mkv"));

    // Empty path
    QCOMPARE(ManualAssembler::suggestOutputFileName(QString()), QString());
}

void ManualAssemblerTest::testSanitizeOutputFileNameAndWorkDir()
{
    QCOMPARE(ManualAssembler::sanitizeOutputFileName(QStringLiteral("Re:Zero - 05.mkv")),
             QStringLiteral("Re Zero - 05.mkv"));
    QCOMPARE(ManualAssembler::sanitizeOutputFileName(QStringLiteral("some/nested/dir/Title: 01.mkv")),
             QStringLiteral("Title 01.mkv"));
    QCOMPARE(ManualAssembler::sanitizeOutputFileName(QStringLiteral("C:\\other\\dir\\Anime?02*.mkv")),
             QStringLiteral("Anime 02 .mkv"));

    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString nestedWorkDir = tempDir.filePath(QStringLiteral("sub/output_folder"));
    QVERIFY(!QDir(nestedWorkDir).exists());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath(QStringLiteral("sample.mkv"));
    params["outputName"] = QStringLiteral("other/folder/Re:Zero - 05.mkv");
    params["workDir"] = nestedWorkDir;
    params["normalizeAudio"] = false;
    params["convertAudio"] = false;

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);

    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    QSignalSpy spyLog(&assembler, &ManualAssembler::logMessage);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);
    QVERIFY(QDir(nestedWorkDir).exists());

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
    const QStringList args = starts.last().arguments;
    const int idxOut = args.indexOf(QStringLiteral("-o"));
    QVERIFY(idxOut >= 0 && idxOut + 1 < args.size());
    const QString expectedOut = QDir(nestedWorkDir).filePath(QStringLiteral("Re Zero - 05.mkv"));
    QCOMPARE(args.at(idxOut + 1), expectedOut);

    bool foundSuccessWithPath = false;
    for (const QList<QVariant>& entry : spyLog)
    {
        if (entry.at(2).value<LogLevel>() == LogLevel::Success &&
            entry.at(0).toString().contains(QDir::toNativeSeparators(expectedOut)))
        {
            foundSuccessWithPath = true;
            break;
        }
    }
    QVERIFY(foundSuccessWithPath);

    // Fallback to russianAudioPath directory when workDir and videoPath are empty
    QVariantMap audioOnlyParams;
    const QString audioSubDir = tempDir.filePath(QStringLiteral("audio_dir"));
    QVERIFY(QDir().mkpath(audioSubDir));
    audioOnlyParams["russianAudioPath"] = QDir(audioSubDir).filePath(QStringLiteral("rus.mka"));
    audioOnlyParams["outputName"] = QStringLiteral("audio_only.mkv");
    audioOnlyParams["normalizeAudio"] = false;
    audioOnlyParams["convertAudio"] = false;

    FakeProcessRunner audioRunner;
    ManualAssembler audioAssembler(audioOnlyParams, nullptr, &audioRunner);
    QSignalSpy spyAudioFinished(&audioAssembler, &ManualAssembler::finished);
    audioAssembler.start();
    QTRY_COMPARE_WITH_TIMEOUT(spyAudioFinished.count(), 1, 5000);

    const QStringList audioArgs = audioRunner.startInvocations().last().arguments;
    const int idxAudioOut = audioArgs.indexOf(QStringLiteral("-o"));
    QVERIFY(idxAudioOut >= 0 && idxAudioOut + 1 < audioArgs.size());
    QCOMPARE(audioArgs.at(idxAudioOut + 1), QDir(audioSubDir).filePath(QStringLiteral("audio_only.mkv")));
}

void ManualAssemblerTest::testMkvmergeFailureLogsBufferedOutput()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath(QStringLiteral("video.mkv"));
    params["outputName"] = QStringLiteral("result.mkv");
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = false;

    FakeProcessRunner fakeRunner;
    fakeRunner.setAsyncExitCode(2);

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    QSignalSpy spyLog(&assembler, &ManualAssembler::logMessage);

    assembler.start();
    emit fakeRunner.processOutput(QStringLiteral("Progress: 10%"));
    emit fakeRunner.processStdErr(QStringLiteral("Error: No appendable tracks found."));

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), false);

    bool foundBufferedError = false;
    for (const QList<QVariant>& entry : spyLog)
    {
        if (entry.at(1).value<LogCategory>() == LogCategory::APP && entry.at(2).value<LogLevel>() == LogLevel::Error &&
            entry.at(0).toString().contains(QStringLiteral("No appendable tracks found.")))
        {
            foundBufferedError = true;
            break;
        }
    }
    QVERIFY(foundBufferedError);
}

void ManualAssemblerTest::testAudioConversion6ChPcmUsesEac3640k()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString wavPath = tempDir.filePath(QStringLiteral("voice_51.wav"));

    for (const QString& mode : {QStringLiteral("auto"), QStringLiteral("eac3")})
    {
        QVariantMap params;
        params["videoPath"] = tempDir.filePath("video.mkv");
        params["russianAudioPath"] = wavPath;
        params["outputName"] = "result.mkv";
        params["workDir"] = tempDir.path();
        params["normalizeAudio"] = false;
        params["convertAudio"] = true;
        params["convertAudioFormat"] = mode;

        FakeProcessRunner fakeRunner;
        fakeRunner.setCustomExecuteResponse(
            QStringLiteral("ffprobe"), true,
            QByteArrayLiteral(R"({"streams":[{"codec_name":"pcm_s24le","channels":6}],"format":{"duration":"60.0"}})"));

        ManualAssembler assembler(params, nullptr, &fakeRunner);
        QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
        assembler.start();

        QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
        QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

        const auto starts = fakeRunner.startInvocations();
        QVERIFY(starts.size() >= 2);
        const QStringList ffmpegArgs = starts.first().arguments;
        QVERIFY(ffmpegArgs.contains(QStringLiteral("-c:a")));
        QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-c:a")) + 1), QStringLiteral("eac3"));
        QVERIFY(ffmpegArgs.contains(QStringLiteral("-b:a")));
        QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("640k"));
        QVERIFY(ffmpegArgs.contains(QStringLiteral("-ac")));
        QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-ac")) + 1), QStringLiteral("6"));
        QVERIFY(ffmpegArgs.contains(QStringLiteral("-ar")));
        QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-ar")) + 1), QStringLiteral("48000"));
        QVERIFY(ffmpegArgs.last().endsWith(QStringLiteral(".eac3")));
    }
}

void ManualAssemblerTest::testAudioConversion2ChPcmRejectsEac3FallbackToAac()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("video.mkv");
    params["russianAudioPath"] = tempDir.filePath("voice_20.wav");
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = true;
    params["convertAudioFormat"] = QStringLiteral("eac3");

    FakeProcessRunner fakeRunner;
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(R"({"streams":[{"codec_name":"pcm_s16le","channels":2}],"format":{"duration":"60.0"}})"));

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    QSignalSpy spyLog(&assembler, &ManualAssembler::logMessage);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(starts.size() >= 2);
    const QStringList ffmpegArgs = starts.first().arguments;
    QVERIFY(!ffmpegArgs.contains(QStringLiteral("eac3")));
    QVERIFY(ffmpegArgs.contains(QStringLiteral("-b:a")));
    QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("320k"));
    QVERIFY(ffmpegArgs.contains(QStringLiteral("-ac")));
    QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-ac")) + 1), QStringLiteral("2"));
    QVERIFY(ffmpegArgs.contains(QStringLiteral("-ar")));
    QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-ar")) + 1), QStringLiteral("48000"));
    QVERIFY(ffmpegArgs.last().endsWith(QStringLiteral(".mka")));

    bool foundWarning = false;
    for (const QList<QVariant>& entry : spyLog)
    {
        if (entry.at(2).value<LogLevel>() == LogLevel::Warning &&
            entry.at(0).toString().contains(QStringLiteral("AAC 2.0 320 kbps")))
        {
            foundWarning = true;
            break;
        }
    }
    QVERIFY(foundWarning);
}

void ManualAssemblerTest::testAudioConversionPreEncodedEac3IsNotReencoded()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString eac3Path = tempDir.filePath(QStringLiteral("movie_51.eac3"));

    for (const QString& mode : {QStringLiteral("auto"), QStringLiteral("eac3")})
    {
        QVariantMap params;
        params["videoPath"] = tempDir.filePath("video.mkv");
        params["russianAudioPath"] = eac3Path;
        params["outputName"] = "result.mkv";
        params["workDir"] = tempDir.path();
        params["normalizeAudio"] = false;
        params["convertAudio"] = true;
        params["convertAudioFormat"] = mode;

        FakeProcessRunner fakeRunner;
        fakeRunner.setCustomExecuteResponse(
            QStringLiteral("ffprobe"), true,
            QByteArrayLiteral(R"({"streams":[{"codec_name":"eac3","channels":6}],"format":{"duration":"60.0"}})"));

        ManualAssembler assembler(params, nullptr, &fakeRunner);
        QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
        assembler.start();

        QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
        QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

        // Must invoke only mkvmerge directly without re-encoding .eac3 through ffmpeg
        const auto starts = fakeRunner.startInvocations();
        QCOMPARE(starts.size(), 1);
        QCOMPARE(starts.first().program, QStringLiteral("mkvmerge.exe"));
        QVERIFY(starts.first().arguments.contains(eac3Path));
    }
}

void ManualAssemblerTest::testFinishedNotEmittedBeforeMkvmergeCompletes()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params["videoPath"] = tempDir.filePath("video.mkv");
    params["russianAudioPath"] = tempDir.filePath("voice.wav");
    params["outputName"] = "result.mkv";
    params["workDir"] = tempDir.path();
    params["normalizeAudio"] = false;
    params["convertAudio"] = true;
    params["convertAudioFormat"] = QStringLiteral("aac");

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);

    QSignalSpy spyProcFinished(&fakeRunner, &IProcessRunner::processFinished);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);

    int finishedCountWhenFfmpegExited = -1;
    QObject::connect(&fakeRunner, &IProcessRunner::processFinished, &assembler,
                     [&](int, QProcess::ExitStatus)
                     {
                         if (fakeRunner.startInvocations().size() == 1)
                         {
                             finishedCountWhenFfmpegExited = spyFinished.count();
                         }
                     });

    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    // Must not finish when only ffmpeg completed; must wait for mkvmerge (2 processFinished signals)
    QCOMPARE(finishedCountWhenFfmpegExited, 0);
    QCOMPARE(spyProcFinished.count(), 2);
    QCOMPARE(fakeRunner.startInvocations().size(), 2);
    QVERIFY(fakeRunner.startInvocations().last().program.contains(QStringLiteral("mkvmerge")));
}

QTEST_MAIN(ManualAssemblerTest)
#include "manualassembler_test.moc"
