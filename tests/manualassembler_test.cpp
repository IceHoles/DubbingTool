#include "appsettings.h"
#include "assprocessor.h"
#include "fakeprocessrunner.h"
#include "manualassembler.h"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextStream>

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
    void testDeriveTvoeOutputFileName();
    void testTvoeAssemblyWithWavAndAssStrippingSigns();
    void testTvoeAssemblyWithFlacDecodesToPcmFirst();
    void testTvoeAssemblyRejectsLossyAudio();
    void testEmptyRussianAudioSkipsConversion();
    void testAssToSrtNestedTagsAndChronologicalSort();
    void testAssProcessFromTwoSourcesPreservesTrailingSectionsAndDedupsStyles();
    void testInputEqualsOutputAbortsAndConflictsDetected();
    void testM4aStereoAacRemuxesToMkaWithPrimerWithoutDoubleEncoding();
    void testMp4VideoWithAudioPrimerExtractsOrigMkaToPreventVideoShift();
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
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);

    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QVERIFY(!starts.isEmpty());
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

void ManualAssemblerTest::testDeriveTvoeOutputFileName()
{
    QCOMPARE(ManualAssembler::deriveTvoeOutputFileName(QStringLiteral("[DUB] Title - 05.mkv")),
             QStringLiteral("[DUB x TVOЁ] Title - 05.mkv"));
    QCOMPARE(ManualAssembler::deriveTvoeOutputFileName(QStringLiteral("[DUB x TVOЁ] Title - 05.mkv")),
             QStringLiteral("[DUB x TVOЁ] Title - 05.mkv"));
    QCOMPARE(ManualAssembler::deriveTvoeOutputFileName(QStringLiteral("[dub x tvoe] Title - 05.mkv")),
             QStringLiteral("[dub x tvoe] Title - 05.mkv"));
    QCOMPARE(ManualAssembler::deriveTvoeOutputFileName(QStringLiteral("Title.mkv")),
             QStringLiteral("[DUB x TVOЁ] Title.mkv"));
    QCOMPARE(ManualAssembler::deriveTvoeOutputFileName(QString()), QString());
}

void ManualAssemblerTest::testTvoeAssemblyWithWavAndAssStrippingSigns()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString assPath = tempDir.filePath(QStringLiteral("subs.ass"));
    QFile assFile(assPath);
    QVERIFY(assFile.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&assFile);
    out.setEncoding(QStringConverter::Utf8);
    out << "[Script Info]\n"
        << "Title: Test\n\n"
        << "[V4+ Styles]\n"
        << "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, Italic, "
           "Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, MarginL, "
           "MarginR, MarginV, Encoding\n"
        << "Style: Default,Arial,40,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,2,0,2,10,10,10,"
           "1\n"
        << "Style: SignStyle,Arial,40,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,0,0,0,0,100,100,0,0,1,2,0,2,10,10,10,"
           "1\n\n"
        << "[Events]\n"
        << "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
        << "Dialogue: 0,0:00:01.00,0:00:03.00,Default,Hero,0,0,0,,Hello world\n"
        << "Dialogue: 0,0:00:04.00,0:00:06.00,SignStyle,,0,0,0,,Remove by style\n"
        << "Dialogue: 0,0:00:07.00,0:00:09.00,Default,SignActor,0,0,0,,Remove by actor\n"
        << "Dialogue: 0,0:00:10.00,0:00:12.00,Default,,0,0,0,,{\\p1}m 0 0 l 100 0 100 100{\\p0}\n"
        << "Dialogue: 0,0:00:13.00,0:00:14.00,Default,,0,0,0,,{\\fad(100,100)}\n"
        << "Dialogue: 0,0:00:15.00,0:00:17.00,Default,Hero,0,0,0,,Second line\n";
    assFile.close();

    // Verify AssProcessor::convertToSrt directly
    const QString checkSrtPath = tempDir.filePath(QStringLiteral("check.srt"));
    AssProcessor assProcessor;
    QVERIFY(assProcessor.convertToSrt(assPath, checkSrtPath, {QStringLiteral("SignStyle"), QStringLiteral("SignActor")},
                                      true));
    QFile checkSrt(checkSrtPath);
    QVERIFY(checkSrt.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString srtContent = QString::fromUtf8(checkSrt.readAll());
    checkSrt.close();
    QVERIFY(srtContent.contains(QStringLiteral("Hello world")));
    QVERIFY(srtContent.contains(QStringLiteral("Second line")));
    QVERIFY(!srtContent.contains(QStringLiteral("Remove by style")));
    QVERIFY(!srtContent.contains(QStringLiteral("Remove by actor")));
    QVERIFY(!srtContent.contains(QStringLiteral("m 0 0 l 100 0")));
    QVERIFY(!srtContent.contains(QStringLiteral("00:00:13,000")));

    // Verify ManualAssembler TVOЁ mode with container MP4 + WAV + ASS
    const QString wavPath = tempDir.filePath(QStringLiteral("voice.wav"));
    QVariantMap params;
    params[QStringLiteral("tvoeMode")] = true;
    params[QStringLiteral("tvoeStripSigns")] = true;
    params[QStringLiteral("tvoeSignStyles")] = QStringList({QStringLiteral("SignStyle"), QStringLiteral("SignActor")});
    params[QStringLiteral("videoPath")] = tempDir.filePath(QStringLiteral("sample.mp4"));
    params[QStringLiteral("videoTrackId")] = 0;
    params[QStringLiteral("russianAudioPath")] = wavPath;
    params[QStringLiteral("subtitlesPath")] = assPath;
    params[QStringLiteral("outputName")] = QStringLiteral("[DUB] Title - 05.mkv");
    params[QStringLiteral("workDir")] = tempDir.path();
    params[QStringLiteral("normalizeAudio")] = false;
    params[QStringLiteral("convertAudio")] = true; // must be ignored in TVOЁ mode

    FakeProcessRunner fakeRunner;
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(
            R"({"streams":[{"codec_name":"pcm_s24le","channels":2,"sample_fmt":"s32","bits_per_raw_sample":"24"}],"format":{"duration":"60.0"}})"));

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QCOMPARE(starts.size(), 1);
    QVERIFY(starts.first().program.contains(QStringLiteral("mkvmerge")));
    const QStringList args = starts.first().arguments;
    QVERIFY(args.contains(QStringLiteral("--video-tracks")));
    QVERIFY(args.contains(QStringLiteral("--no-audio")));
    QVERIFY(args.contains(QStringLiteral("--no-subtitles")));
    QVERIFY(args.contains(QStringLiteral("--no-attachments")));
    QVERIFY(args.contains(QStringLiteral("--no-chapters")));
    QVERIFY(args.contains(wavPath));
    QVERIFY(args.at(args.indexOf(QStringLiteral("-o")) + 1).endsWith(QStringLiteral("[DUB x TVOЁ] Title - 05.mkv")));

    bool hasSrtArg = false;
    for (const QString& arg : args)
    {
        if (arg.endsWith(QStringLiteral(".srt"), Qt::CaseInsensitive))
        {
            hasSrtArg = true;
            break;
        }
    }
    QVERIFY(hasSrtArg);
    QVERIFY(!QFile::exists(tempDir.filePath(QStringLiteral("dt_temp_tvoe_subs.srt"))));
}

void ManualAssemblerTest::testTvoeAssemblyWithFlacDecodesToPcmFirst()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString flacPath = tempDir.filePath(QStringLiteral("voice.flac"));
    QVariantMap params;
    params[QStringLiteral("tvoeMode")] = true;
    params[QStringLiteral("videoPath")] = tempDir.filePath(QStringLiteral("sample.mkv"));
    params[QStringLiteral("russianAudioPath")] = flacPath;
    params[QStringLiteral("outputName")] = QStringLiteral("[DUB] Title - 01.mkv");
    params[QStringLiteral("workDir")] = tempDir.path();
    params[QStringLiteral("normalizeAudio")] = false;

    FakeProcessRunner fakeRunner;
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(
            R"({"streams":[{"codec_name":"flac","channels":2,"sample_fmt":"s32","bits_per_raw_sample":"24"}],"format":{"duration":"60.0"}})"));

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QCOMPARE(starts.size(), 2);
    QVERIFY(starts.at(0).program.contains(QStringLiteral("ffmpeg")));
    const QStringList ffmpegArgs = starts.at(0).arguments;
    QVERIFY(ffmpegArgs.contains(QStringLiteral("-c:a")));
    QCOMPARE(ffmpegArgs.at(ffmpegArgs.indexOf(QStringLiteral("-c:a")) + 1), QStringLiteral("pcm_s24le"));
    const QString tempWav = ffmpegArgs.last();
    QVERIFY(tempWav.endsWith(QStringLiteral(".wav")));

    QVERIFY(starts.at(1).program.contains(QStringLiteral("mkvmerge")));
    QVERIFY(starts.at(1).arguments.contains(tempWav));
}

void ManualAssemblerTest::testTvoeAssemblyRejectsLossyAudio()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params[QStringLiteral("tvoeMode")] = true;
    params[QStringLiteral("videoPath")] = tempDir.filePath(QStringLiteral("sample.mkv"));
    params[QStringLiteral("russianAudioPath")] = tempDir.filePath(QStringLiteral("voice.mka"));
    params[QStringLiteral("outputName")] = QStringLiteral("[DUB] Title - 01.mkv");
    params[QStringLiteral("workDir")] = tempDir.path();
    params[QStringLiteral("normalizeAudio")] = false;

    FakeProcessRunner fakeRunner;
    fakeRunner.setCustomExecuteResponse(
        QStringLiteral("ffprobe"), true,
        QByteArrayLiteral(R"({"streams":[{"codec_name":"aac","channels":2}],"format":{"duration":"60.0"}})"));

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    QSignalSpy spyLog(&assembler, &ManualAssembler::logMessage);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), false);
    QVERIFY(fakeRunner.startInvocations().isEmpty());

    bool foundError = false;
    for (const QList<QVariant>& entry : spyLog)
    {
        if (entry.at(2).value<LogLevel>() == LogLevel::Error && entry.at(0).toString().contains(QStringLiteral("TVOЁ")))
        {
            foundError = true;
            break;
        }
    }
    QVERIFY(foundError);
}

void ManualAssemblerTest::testEmptyRussianAudioSkipsConversion()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    QVariantMap params;
    params[QStringLiteral("videoPath")] = tempDir.filePath(QStringLiteral("video.mkv"));
    params[QStringLiteral("russianAudioPath")] = QString();
    params[QStringLiteral("outputName")] = QStringLiteral("result.mkv");
    params[QStringLiteral("workDir")] = tempDir.path();
    params[QStringLiteral("normalizeAudio")] = false;
    params[QStringLiteral("convertAudio")] = true;
    params[QStringLiteral("convertAudioFormat")] = QStringLiteral("auto");

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.takeFirst().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QCOMPARE(starts.size(), 1);
    QVERIFY(starts.first().program.contains(QLatin1String("mkvmerge"), Qt::CaseInsensitive));
}

void ManualAssemblerTest::testAssToSrtNestedTagsAndChronologicalSort()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString assPath = tempDir.filePath(QStringLiteral("order_test.ass"));
    const QString srtPath = tempDir.filePath(QStringLiteral("order_test.srt"));
    QFile f(assPath);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("[Script Info]\n"
            "ScriptType: v4.00+\n\n"
            "[V4+ Styles]\n"
            "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, Bold, "
            "Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, Shadow, Alignment, "
            "MarginL, MarginR, MarginV, Encoding\n\n"
            "Style: BIStyle,Arial,20,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,-1,-1,0,0,100,100,0,0,1,2,0,2,10,10,"
            "10,1\n\n"
            "[Events]\n"
            "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
            "Dialogue: 0,0:00:05.00,0:00:07.00,BIStyle,,0,0,0,,Second\n"
            "Dialogue: 0,0:00:02.00,0:00:04.00,BIStyle,Надпись,0,0,0,,SkipSign\n"
            "Dialogue: 0,0:00:01.00,0:00:03.00,BIStyle,,0,0,0,,First\n");
    f.close();

    AssProcessor processor;
    QVERIFY(processor.convertToSrt(assPath, srtPath, {}, true));

    QFile outFile(srtPath);
    QVERIFY(outFile.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString content = QString::fromUtf8(outFile.readAll());
    QVERIFY(content.contains(QStringLiteral("<b><i>First</i></b>")));
    QVERIFY(content.contains(QStringLiteral("<b><i>Second</i></b>")));
    QVERIFY(!content.contains(QStringLiteral("</b></i>")));
    QVERIFY(!content.contains(QStringLiteral("SkipSign")));
    QVERIFY(content.indexOf(QStringLiteral("First")) < content.indexOf(QStringLiteral("Second")));
}

void ManualAssemblerTest::testAssProcessFromTwoSourcesPreservesTrailingSectionsAndDedupsStyles()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString baseAss = tempDir.filePath(QStringLiteral("base.ass"));
    const QString signsAss = tempDir.filePath(QStringLiteral("signs.ass"));
    const QString outBase = tempDir.filePath(QStringLiteral("merged"));
    const QString outFullAss = outBase + QStringLiteral("_full.ass");

    QFile fBase(baseAss);
    QVERIFY(fBase.open(QIODevice::WriteOnly | QIODevice::Text));
    fBase.write("[Script Info]\n"
                "ScriptType: v4.00+\n\n"
                "[V4+ Styles]\n"
                "Format: Name, Fontname, Fontsize\n"
                "Style: Default,Arial,20\n\n"
                "[Events]\n"
                "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
                "Dialogue: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,BaseLine\n\n"
                "[Aegisub Extradata]\n"
                "Data: 1,aegisub_key,val\n");
    fBase.close();

    QFile fSigns(signsAss);
    QVERIFY(fSigns.open(QIODevice::WriteOnly | QIODevice::Text));
    fSigns.write("[Script Info]\n"
                 "ScriptType: v4.00+\n\n"
                 "[V4+ Styles]\n"
                 "Format: Name, Fontname, Fontsize\n"
                 "Style: Default,Times,24\n"
                 "Style: SignStyle,Impact,30\n\n"
                 "[Events]\n"
                 "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n"
                 "Dialogue: 0,0:00:03.00,0:00:04.00,SignStyle,,0,0,0,,SignLine\n");
    fSigns.close();

    AssProcessor processor;
    ReleaseTemplate tpl;
    QVERIFY(processor.processFromTwoSources(baseAss, signsAss, outBase, tpl));

    QFile fOut(outFullAss);
    QVERIFY(fOut.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString content = QString::fromUtf8(fOut.readAll());

    const qsizetype baseLinePos = content.indexOf(QStringLiteral("BaseLine"));
    const qsizetype signLinePos = content.indexOf(QStringLiteral("SignLine"));
    const qsizetype extradataPos = content.indexOf(QStringLiteral("[Aegisub Extradata]"));
    QVERIFY(baseLinePos >= 0 && signLinePos >= 0 && extradataPos >= 0);
    QVERIFY(baseLinePos < extradataPos);
    QVERIFY(signLinePos < extradataPos);

    QCOMPARE(content.count(QStringLiteral("Style: Default,")), 1);
    QCOMPARE(content.count(QStringLiteral("Style: SignStyle,")), 1);
}

void ManualAssemblerTest::testInputEqualsOutputAbortsAndConflictsDetected()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString videoPath = tempDir.filePath(QStringLiteral("[DUB] Title - 01.mkv"));
    QFile f(videoPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy");
    f.close();

    QVariantMap params;
    params[QStringLiteral("videoPath")] = videoPath;
    params[QStringLiteral("outputName")] = QStringLiteral("[DUB] Title - 01.mkv");
    params[QStringLiteral("workDir")] = QString();
    params[QStringLiteral("normalizeAudio")] = false;
    params[QStringLiteral("convertAudio")] = false;

    const QString resolved = ManualAssembler::computeOutputPath(params);
    QString conflict;
    QVERIFY(ManualAssembler::conflictsWithInputPaths(resolved, params, &conflict));
    QCOMPARE(conflict, videoPath);

    FakeProcessRunner fakeRunner;
    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.first().at(0).toBool(), false);
    QVERIFY(fakeRunner.startInvocations().isEmpty());
}

void ManualAssemblerTest::testM4aStereoAacRemuxesToMkaWithPrimerWithoutDoubleEncoding()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString m4aPath = tempDir.filePath(QStringLiteral("rus_at.m4a"));
    QFile f(m4aPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy m4a");
    f.close();

    QVariantMap params;
    params[QStringLiteral("videoPath")] = tempDir.filePath(QStringLiteral("video.mkv"));
    params[QStringLiteral("russianAudioPath")] = m4aPath;
    params[QStringLiteral("outputName")] = QStringLiteral("out.mkv");
    params[QStringLiteral("workDir")] = tempDir.path();
    params[QStringLiteral("normalizeAudio")] = false;
    params[QStringLiteral("convertAudio")] = true;
    params[QStringLiteral("convertAudioFormat")] = QStringLiteral("auto");

    FakeProcessRunner fakeRunner;
    fakeRunner.setExecuteHandler(
        [](const QString& program, const QStringList& arguments, QByteArray& output) -> bool
        {
            const QString base = QFileInfo(program).fileName().toLower();
            if (base.contains(QStringLiteral("ffprobe")))
            {
                if (arguments.contains(QStringLiteral("-read_intervals")))
                {
                    output = QByteArrayLiteral(
                        R"({"streams":[{"time_base":"1/48000"}],"packets":[{"pts":-2112,"pts_time":"-0.044000"}]})");
                }
                else
                {
                    output = QByteArrayLiteral(
                        R"({"streams":[{"codec_name":"aac","channels":2,"sample_rate":"48000"}],"format":{"duration":"60.0"}})");
                }
                return true;
            }
            if (base.contains(QStringLiteral("ffmpeg")) && !arguments.isEmpty())
            {
                QFile outF(arguments.last());
                if (outF.open(QIODevice::WriteOnly))
                {
                    outF.write("remuxed mka");
                }
            }
            output.clear();
            return true;
        });

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.first().at(0).toBool(), true);

    // Must NOT have started an async lossy aac_at/aac re-encode; only mkvmerge was started asynchronously!
    const auto starts = fakeRunner.startInvocations();
    QCOMPARE(starts.size(), 1);
    QVERIFY(QFileInfo(starts.first().program).fileName().contains(QStringLiteral("mkvmerge"), Qt::CaseInsensitive));
    QVERIFY(starts.first().arguments.join(QLatin1Char(' ')).contains(QStringLiteral("dt_temp_rus_remux.mka")));

    // Sync executions must include ffmpeg -c:a copy and mkvpropedit codec-delay=44000000
    bool sawStreamCopy = false;
    bool sawCodecDelay = false;
    for (const auto& ex : fakeRunner.executeInvocations())
    {
        if (ex.arguments.contains(QStringLiteral("copy")))
        {
            sawStreamCopy = true;
        }
        if (ex.arguments.contains(QStringLiteral("codec-delay=44000000")))
        {
            sawCodecDelay = true;
        }
    }
    QVERIFY(sawStreamCopy);
    QVERIFY(sawCodecDelay);
}

void ManualAssemblerTest::testMp4VideoWithAudioPrimerExtractsOrigMkaToPreventVideoShift()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString mp4Video = tempDir.filePath(QStringLiteral("source.mp4"));
    QFile fVid(mp4Video);
    QVERIFY(fVid.open(QIODevice::WriteOnly));
    fVid.write("dummy mp4");
    fVid.close();

    QVariantMap params;
    params[QStringLiteral("videoPath")] = mp4Video;
    params[QStringLiteral("videoTrackId")] = 0;
    params[QStringLiteral("useAudioFromVideo")] = true;
    params[QStringLiteral("audioTrackFromVideoId")] = 1;
    params[QStringLiteral("audioTrackFromVideoTypeIndex")] = 0;
    params[QStringLiteral("russianAudioPath")] = tempDir.filePath(QStringLiteral("rus.mka"));
    params[QStringLiteral("outputName")] = QStringLiteral("out.mkv");
    params[QStringLiteral("workDir")] = tempDir.path();
    params[QStringLiteral("normalizeAudio")] = false;
    params[QStringLiteral("convertAudio")] = false;

    FakeProcessRunner fakeRunner;
    fakeRunner.setExecuteHandler(
        [](const QString& program, const QStringList& arguments, QByteArray& output) -> bool
        {
            const QString base = QFileInfo(program).fileName().toLower();
            if (base.contains(QStringLiteral("ffprobe")) && arguments.contains(QStringLiteral("-read_intervals")))
            {
                output = QByteArrayLiteral(
                    R"({"streams":[{"time_base":"1/48000"}],"packets":[{"pts":-1024,"pts_time":"-0.021333"}]})");
                return true;
            }
            if (base.contains(QStringLiteral("ffmpeg")) && !arguments.isEmpty())
            {
                QFile outF(arguments.last());
                if (outF.open(QIODevice::WriteOnly))
                {
                    outF.write("orig remuxed mka");
                }
            }
            output.clear();
            return true;
        });

    ManualAssembler assembler(params, nullptr, &fakeRunner);
    QSignalSpy spyFinished(&assembler, &ManualAssembler::finished);
    assembler.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QCOMPARE(spyFinished.first().at(0).toBool(), true);

    const auto starts = fakeRunner.startInvocations();
    QCOMPARE(starts.size(), 1);
    const QStringList mkvArgs = starts.first().arguments;
    QVERIFY(mkvArgs.contains(QStringLiteral("--no-audio")));
    QVERIFY(!mkvArgs.contains(QStringLiteral("--audio-tracks")));
    QVERIFY(mkvArgs.join(QLatin1Char(' ')).contains(QStringLiteral("dt_temp_vid_orig_primer.mka")));
}

QTEST_MAIN(ManualAssemblerTest)
#include "manualassembler_test.moc"
