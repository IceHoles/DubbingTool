#include "appsettings.h"
#include "fakeprocessrunner.h"
#include "manualrenderer.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>

#include <QtTest/QtTest>

class ManualRendererTest : public QObject
{
    Q_OBJECT

private:
    QTemporaryDir m_testEnvDir;

private slots:
    void initTestCase();
    void fake_executeAndWait_mkvmergeProbeJson();
    void fake_executeAndWait_ffprobeStreamsJson();
    void fake_startProcess_emitsFinished();
    void testParsePresetCompositeVfWithoutHardsub();
    void testParsePresetUnquotedVfSubtitlesSignsWithoutHardsub();
    void testParsePresetTransfersAudioOptionsAndBitrate();
    void testInputSameAsOutputAborts();
    void testFullRenderPipeline();
    void testParsePresetEmptyTemplateReturnsFalse();
    void testParsePresetWithExternalWavAudio();
    void testCreatesMissingOutputDirAndUsesCompleteBaseName();
    void testExternalHardsubWithApostropheAndHashInPath();
    void testForcedAacOverridesSeparatedBitrate();
    void testMp4BoxWorkingDirPreservedWithEmbeddedChapters();
    void testCancelEmitsFinishedOnce();
    void testDefaultStereoAacMkvUsesStreamCopyWithoutDoubleEncoding();
    void testDefaultEac3MkvAutoEncodesToStereoAac320k();
};

void ManualRendererTest::initTestCase()
{
    AppSettings::instance().setRenderPresets(AppSettings::defaultRenderPresets());

    QVERIFY(m_testEnvDir.isValid());

    const QString fakeMp4box = m_testEnvDir.filePath(QStringLiteral("mp4box.exe"));
    QFile fBox(fakeMp4box);
    QVERIFY(fBox.open(QIODevice::WriteOnly));
    fBox.write("fake mp4box");
    fBox.close();

    AppSettings::instance().setMp4boxPath(fakeMp4box);
    AppSettings::instance().setFfmpegPath(QStringLiteral("ffmpeg.exe"));
    AppSettings::instance().setMkvmergePath(QStringLiteral("mkvmerge.exe"));
}

void ManualRendererTest::fake_executeAndWait_mkvmergeProbeJson()
{
    FakeProcessRunner fake;
    QByteArray output;
    const QStringList args = {QStringLiteral("-J"), QStringLiteral("dummy.mkv")};
    QVERIFY(fake.executeAndWait(QStringLiteral("mkvmerge.exe"), args, output));
    QVERIFY(output.contains("\"tracks\""));
    QVERIFY(output.contains("\"container\""));
}

void ManualRendererTest::fake_executeAndWait_ffprobeStreamsJson()
{
    FakeProcessRunner fake;
    QByteArray output;
    const QStringList args = {QStringLiteral("-v"),   QStringLiteral("quiet"),         QStringLiteral("-print_format"),
                              QStringLiteral("json"), QStringLiteral("-show_streams"), QStringLiteral("dummy.mkv")};
    QVERIFY(fake.executeAndWait(QStringLiteral("ffprobe.exe"), args, output));
    QVERIFY(output.contains("\"streams\""));
}

void ManualRendererTest::fake_startProcess_emitsFinished()
{
    FakeProcessRunner fake;
    QSignalSpy spy(&fake, &IProcessRunner::processFinished);
    fake.startProcess(QStringLiteral("ffmpeg.exe"), QStringList({QStringLiteral("-version")}));
    QVERIFY(spy.wait(5000));
    QCOMPARE(spy.count(), 1);
}

void ManualRendererTest::testParsePresetCompositeVfWithoutHardsub()
{
    QVariantMap params;
    params["useHardsub"] = false;
    params["inputMkv"] = "sample.mkv";
    params["outputMp4"] = "sample.mp4";

    ManualRenderer renderer(params, nullptr);

    const QString presetTemplate = "ffmpeg -y -i %INPUT% -vf \"scale=1920:1080,subtitles=%SIGNS%,format=yuv420p\" -c:v "
                                   "libx265 -b:v 4000k %OUTPUT%";
    QStringList outVideoArgs;
    QStringList outAudioArgs;

    QVERIFY(renderer.parsePreset(presetTemplate, outVideoArgs, outAudioArgs));

    QVERIFY(outVideoArgs.contains("-vf"));
    int idxVf = outVideoArgs.indexOf("-vf");
    QCOMPARE(outVideoArgs.at(idxVf + 1), QStringLiteral("scale=1920:1080,format=yuv420p"));
    QVERIFY(!outVideoArgs.contains("subtitles=%SIGNS%"));
}

void ManualRendererTest::testParsePresetUnquotedVfSubtitlesSignsWithoutHardsub()
{
    QVariantMap params;
    params["useHardsub"] = false;
    params["inputMkv"] = "sample.mkv";
    params["outputMp4"] = "sample.mp4";

    ManualRenderer renderer(params, nullptr);

    const QString presetTemplate = "ffmpeg -y -i %INPUT% -vf subtitles=%SIGNS% -c:v libx265 -crf 20 %OUTPUT%";
    QStringList outVideoArgs;
    QStringList outAudioArgs;

    QVERIFY(renderer.parsePreset(presetTemplate, outVideoArgs, outAudioArgs));

    QVERIFY(!outVideoArgs.contains("-vf"));
    QVERIFY(outVideoArgs.contains("-c:v"));
    int idxCv = outVideoArgs.indexOf("-c:v");
    QCOMPARE(outVideoArgs.at(idxCv + 1), QStringLiteral("libx265"));
}

void ManualRendererTest::testParsePresetTransfersAudioOptionsAndBitrate()
{
    QVariantMap params;
    params["useHardsub"] = false;
    params["reencodeAudioAac"] = true;
    params["inputMkv"] = "sample.mkv";
    params["outputMp4"] = "sample.mp4";

    ManualRenderer renderer(params, nullptr);

    const QString presetTemplate = "ffmpeg -y -i %INPUT% -c:v libx265 -c:a aac -b:a 192k -ac 2 -ar 48000 -af "
                                   "volume=1.5 -profile:a aac_low %OUTPUT%";
    QStringList outVideoArgs;
    QStringList outAudioArgs;

    QVERIFY(renderer.parsePreset(presetTemplate, outVideoArgs, outAudioArgs));

    QVERIFY(outAudioArgs.contains("-ac"));
    int idxAc = outAudioArgs.indexOf("-ac");
    QCOMPARE(outAudioArgs.at(idxAc + 1), QStringLiteral("2"));

    QVERIFY(outAudioArgs.contains("-ar"));
    int idxAr = outAudioArgs.indexOf("-ar");
    QCOMPARE(outAudioArgs.at(idxAr + 1), QStringLiteral("48000"));

    QVERIFY(outAudioArgs.contains("-af"));
    int idxAf = outAudioArgs.indexOf("-af");
    QCOMPARE(outAudioArgs.at(idxAf + 1), QStringLiteral("volume=1.5"));

    QVERIFY(outAudioArgs.contains("-profile:a"));
    int idxProf = outAudioArgs.indexOf("-profile:a");
    QCOMPARE(outAudioArgs.at(idxProf + 1), QStringLiteral("aac_low"));

    QVERIFY(outAudioArgs.contains("-b:a"));
    int idxBa = outAudioArgs.indexOf("-b:a");
    QCOMPARE(outAudioArgs.at(idxBa + 1), QStringLiteral("320k"));
}

void ManualRendererTest::testInputSameAsOutputAborts()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString file = tempDir.filePath("video.mp4");
    QFile f(file);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy");
    f.close();

    QVariantMap params;
    params["inputMkv"] = file;
    params["outputMp4"] = file;

    FakeProcessRunner fake;
    ManualRenderer renderer(params, nullptr, &fake);

    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QVERIFY(fake.startInvocations().isEmpty());
}

void ManualRendererTest::testFullRenderPipeline()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath("input.mkv");
    QFile f(inputPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy video data");
    f.close();

    QVariantMap params;
    params["inputMkv"] = inputPath;
    params["outputMp4"] = tempDir.filePath("output.mp4");
    params["renderPresetName"] = "NVIDIA (hevc_nvenc, 1-проход)";
    params["useHardsub"] = false;
    params["reencodeAudioAac"] = true;

    FakeProcessRunner fake;
    ManualRenderer renderer(params, nullptr, &fake);

    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fake.startInvocations();
    QVERIFY(starts.size() >= 3); // VideoPass1, AudioPass, MP4Box mux
    QVERIFY(starts[0].arguments.contains(QStringLiteral("-an")));
    QVERIFY(starts[1].arguments.contains(QStringLiteral("-vn")));
    QVERIFY(starts[1].arguments.contains(QStringLiteral("320k")));
    QVERIFY(starts[2].arguments.join(QLatin1Char(' ')).contains(QLatin1String("#video")));
    QVERIFY(starts[2].arguments.join(QLatin1Char(' ')).contains(QLatin1String("#audio")));
}

void ManualRendererTest::testParsePresetEmptyTemplateReturnsFalse()
{
    QVariantMap params;
    params["useHardsub"] = false;
    params["inputMkv"] = "sample.mkv";
    params["outputMp4"] = "sample.mp4";

    ManualRenderer renderer(params, nullptr);
    QStringList outVideoArgs;
    QStringList outAudioArgs;

    QCOMPARE(renderer.parsePreset(QString(), outVideoArgs, outAudioArgs), false);
    QCOMPARE(renderer.parsePreset(QStringLiteral("ffmpeg"), outVideoArgs, outAudioArgs), false);
}

void ManualRendererTest::testParsePresetWithExternalWavAudio()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString wavPath = tempDir.filePath(QStringLiteral("voice_51.wav"));
    QFile fWav(wavPath);
    QVERIFY(fWav.open(QIODevice::WriteOnly));
    fWav.write("RIFF_DUMMY");
    fWav.close();

    QVariantMap params;
    params["useHardsub"] = false;
    params["reencodeAudioAac"] = false; // external WAV should still encode directly to AAC 2.0 320k
    params["inputMkv"] = tempDir.filePath(QStringLiteral("sample.mkv"));
    params["outputMp4"] = tempDir.filePath(QStringLiteral("sample.mp4"));
    params[QStringLiteral("externalAudioPath")] = wavPath;

    ManualRenderer renderer(params, nullptr);

    const QString presetTemplate =
        QStringLiteral("ffmpeg -y -i %INPUT% -map 0:v:0 -c:v hevc_nvenc -map 0:a:m:language:rus -c:a copy %OUTPUT%");
    QStringList outVideoArgs;
    QStringList outAudioArgs;

    QVERIFY(renderer.parsePreset(presetTemplate, outVideoArgs, outAudioArgs));

    // AudioPass must read from external WAV and map 0:a:0, not language:rus from MKV
    QVERIFY(outAudioArgs.contains(QFileInfo(wavPath).absoluteFilePath()));
    QVERIFY(!outAudioArgs.contains(QStringLiteral("0:a:m:language:rus")));
    QVERIFY(outAudioArgs.contains(QStringLiteral("-map")));
    QCOMPARE(outAudioArgs.at(outAudioArgs.indexOf(QStringLiteral("-map")) + 1), QStringLiteral("0:a:0"));

    // Must enforce AAC 2.0 320 kbps
    QVERIFY(outAudioArgs.contains(QStringLiteral("-c:a")));
    const QString codec = outAudioArgs.at(outAudioArgs.indexOf(QStringLiteral("-c:a")) + 1);
    QVERIFY(codec == QStringLiteral("aac") || codec == QStringLiteral("aac_at"));
    QVERIFY(outAudioArgs.contains(QStringLiteral("-b:a")));
    QCOMPARE(outAudioArgs.at(outAudioArgs.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("320k"));
    QVERIFY(outAudioArgs.contains(QStringLiteral("-ac")));
    QCOMPARE(outAudioArgs.at(outAudioArgs.indexOf(QStringLiteral("-ac")) + 1), QStringLiteral("2"));
    QVERIFY(outAudioArgs.contains(QStringLiteral("-ar")));
    QCOMPARE(outAudioArgs.at(outAudioArgs.indexOf(QStringLiteral("-ar")) + 1), QStringLiteral("48000"));
}

void ManualRendererTest::testCreatesMissingOutputDirAndUsesCompleteBaseName()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath(QStringLiteral("input.mkv"));
    QFile f(inputPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy video data");
    f.close();

    const QString nestedDir = tempDir.filePath(QStringLiteral("nested_out"));
    const QString outputPath = QDir(nestedDir).filePath(QStringLiteral("Re.Zero.01.mp4"));
    QVERIFY(!QDir(nestedDir).exists());

    QVariantMap params;
    params[QStringLiteral("inputMkv")] = inputPath;
    params[QStringLiteral("outputMp4")] = outputPath;
    params[QStringLiteral("renderPresetName")] = QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)");
    params[QStringLiteral("useHardsub")] = false;
    params[QStringLiteral("reencodeAudioAac")] = true;

    FakeProcessRunner fake;
    ManualRenderer renderer(params, nullptr, &fake);

    QSignalSpy spyLog(&renderer, &ManualRenderer::logMessage);
    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    QVERIFY(QDir(nestedDir).exists());

    const auto starts = fake.startInvocations();
    QVERIFY(starts.size() >= 3);
    const QString videoArgsJoined = starts[0].arguments.join(QLatin1Char(' '));
    QVERIFY(videoArgsJoined.contains(QStringLiteral("Re.Zero.01_temp_video.mp4")));
    QVERIFY(!videoArgsJoined.contains(QStringLiteral("Re_temp_video.mp4")));

    bool foundSuccessLog = false;
    for (const auto& entry : spyLog)
    {
        if (entry.size() >= 3 && entry.at(2).value<LogLevel>() == LogLevel::Success &&
            entry.at(0).toString().contains(QStringLiteral("Re.Zero.01.mp4")))
        {
            foundSuccessLog = true;
            break;
        }
    }
    QVERIFY(foundSuccessLog);
}

void ManualRendererTest::testExternalHardsubWithApostropheAndHashInPath()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath(QStringLiteral("input.mkv"));
    QFile fIn(inputPath);
    QVERIFY(fIn.open(QIODevice::WriteOnly));
    fIn.write("dummy video data");
    fIn.close();

    const QString subsPath = tempDir.filePath(QStringLiteral("JoJo's [DUB].ass"));
    QFile fSub(subsPath);
    QVERIFY(fSub.open(QIODevice::WriteOnly));
    fSub.write("[Script Info]\n");
    fSub.close();

    const QString hashDir = tempDir.filePath(QStringLiteral("Episode #01"));
    const QString outputPath = QDir(hashDir).filePath(QStringLiteral("Ep #01.mp4"));

    QVariantMap params;
    params[QStringLiteral("inputMkv")] = inputPath;
    params[QStringLiteral("outputMp4")] = outputPath;
    params[QStringLiteral("renderPresetName")] = QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)");
    params[QStringLiteral("useHardsub")] = true;
    params[QStringLiteral("hardsubMode")] = QStringLiteral("external");
    params[QStringLiteral("externalSubsPath")] = subsPath;
    params[QStringLiteral("reencodeAudioAac")] = true;

    FakeProcessRunner fake;
    ManualRenderer renderer(params, nullptr, &fake);

    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fake.startInvocations();
    QVERIFY(starts.size() >= 3);
    const QString videoArgsJoined = starts[0].arguments.join(QLatin1Char(' '));
    QVERIFY(videoArgsJoined.contains(QStringLiteral("filename='dt_temp_ext_subs.ass'")));
    QVERIFY(!videoArgsJoined.contains(QStringLiteral("JoJo's")));

    const QString mp4boxArgsJoined = starts[2].arguments.join(QLatin1Char(' '));
    QVERIFY(mp4boxArgsJoined.contains(QStringLiteral("Ep _01_temp_video.mp4#video")));
    QVERIFY(mp4boxArgsJoined.contains(QStringLiteral("Ep _01_temp_audio.m4a#audio")));
}

void ManualRendererTest::testForcedAacOverridesSeparatedBitrate()
{
    QVariantMap params;
    params[QStringLiteral("useHardsub")] = false;
    params[QStringLiteral("reencodeAudioAac")] = true;
    params[QStringLiteral("inputMkv")] = QStringLiteral("sample.mkv");
    params[QStringLiteral("outputMp4")] = QStringLiteral("sample.mp4");

    ManualRenderer renderer(params, nullptr);
    QStringList outVideoArgs;
    QStringList outAudioArgs;

    const QString presetTemplate =
        QStringLiteral("ffmpeg -y -i %INPUT% -c:v libx265 -c:a aac -ac 6 -b:a 192k %OUTPUT%");
    QVERIFY(renderer.parsePreset(presetTemplate, outVideoArgs, outAudioArgs));

    QVERIFY(outAudioArgs.contains(QStringLiteral("320k")));
    QVERIFY(!outAudioArgs.contains(QStringLiteral("192k")));
}

void ManualRendererTest::testMp4BoxWorkingDirPreservedWithEmbeddedChapters()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath(QStringLiteral("input.mkv"));
    QFile f(inputPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy video data");
    f.close();

    const QString outputDir = tempDir.filePath(QStringLiteral("Ep #02"));
    const QString outputPath = QDir(outputDir).filePath(QStringLiteral("Release #02.mp4"));

    QVariantMap params;
    params[QStringLiteral("inputMkv")] = inputPath;
    params[QStringLiteral("outputMp4")] = outputPath;
    params[QStringLiteral("renderPresetName")] = QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)");
    params[QStringLiteral("useHardsub")] = false;
    params[QStringLiteral("reencodeAudioAac")] = true;
    params[QStringLiteral("transferEmbeddedChapters")] = true;

    FakeProcessRunner fake;
    fake.setCustomExecuteResponse(
        QStringLiteral("mkvmerge"), true,
        QByteArrayLiteral(
            R"({"container":{"properties":{"duration":100000000000}},"tracks":[{"id":0,"type":"video","codec":"h264"}],"chapters":[{"num_entries":1}]})"));
    ManualRenderer renderer(params, nullptr, &fake);

    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fake.startInvocations();
    QVERIFY(starts.size() >= 3);
    QCOMPARE(QDir::cleanPath(starts[2].workingDir), QDir::cleanPath(QFileInfo(outputPath).absolutePath()));
}

void ManualRendererTest::testCancelEmitsFinishedOnce()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath(QStringLiteral("input.mkv"));
    QFile f(inputPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy video data");
    f.close();

    QVariantMap params;
    params[QStringLiteral("inputMkv")] = inputPath;
    params[QStringLiteral("outputMp4")] = tempDir.filePath(QStringLiteral("cancelled.mp4"));
    params[QStringLiteral("renderPresetName")] = QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)");
    params[QStringLiteral("useHardsub")] = false;
    params[QStringLiteral("reencodeAudioAac")] = true;

    FakeProcessRunner fake;
    ManualRenderer renderer(params, nullptr, &fake);

    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();
    renderer.cancelOperation();
    renderer.cancelOperation();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);
    QTest::qWait(50);
    QCOMPARE(spyFinished.count(), 1);
    QVERIFY(fake.wasKilled());
}

void ManualRendererTest::testDefaultStereoAacMkvUsesStreamCopyWithoutDoubleEncoding()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath(QStringLiteral("dub_aac.mkv"));
    QFile f(inputPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy mkv");
    f.close();

    QVariantMap params;
    params[QStringLiteral("inputMkv")] = inputPath;
    params[QStringLiteral("outputMp4")] = tempDir.filePath(QStringLiteral("out_copy.mp4"));
    params[QStringLiteral("renderPresetName")] = QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)");
    params[QStringLiteral("useHardsub")] = false;
    // Note: reencodeAudioAac omitted (defaults to false -> smart stream copy for stereo AAC!)

    FakeProcessRunner fake;
    fake.setCustomExecuteResponse(
        QStringLiteral("mkvmerge"), true,
        QByteArrayLiteral(
            R"({"container":{"properties":{"duration":100000000000}},"tracks":[)"
            R"({"id":0,"type":"video","codec":"HEVC"},)"
            R"({"id":1,"type":"audio","codec":"AAC","properties":{"codec_id":"A_AAC","language":"rus","audio_channels":2,"codec_delay":44000000}})"
            R"(]})"));

    ManualRenderer renderer(params, nullptr, &fake);
    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fake.startInvocations();
    QVERIFY(starts.size() >= 3);
    const QStringList audioArgs = starts[1].arguments;
    QVERIFY(audioArgs.contains(QStringLiteral("-c:a")));
    QCOMPARE(audioArgs.at(audioArgs.indexOf(QStringLiteral("-c:a")) + 1), QStringLiteral("copy"));
    QVERIFY(!audioArgs.contains(QStringLiteral("-b:a")));
}

void ManualRendererTest::testDefaultEac3MkvAutoEncodesToStereoAac320k()
{
    QTemporaryDir tempDir;
    QVERIFY(tempDir.isValid());

    const QString inputPath = tempDir.filePath(QStringLiteral("dub_51.mkv"));
    QFile f(inputPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("dummy mkv");
    f.close();

    QVariantMap params;
    params[QStringLiteral("inputMkv")] = inputPath;
    params[QStringLiteral("outputMp4")] = tempDir.filePath(QStringLiteral("out_51_to_20.mp4"));
    params[QStringLiteral("renderPresetName")] = QStringLiteral("NVIDIA (hevc_nvenc, 1-проход)");
    params[QStringLiteral("useHardsub")] = false;
    params[QStringLiteral("reencodeAudioAac")] = false;

    FakeProcessRunner fake;
    fake.setCustomExecuteResponse(
        QStringLiteral("mkvmerge"), true,
        QByteArrayLiteral(
            R"({"container":{"properties":{"duration":100000000000}},"tracks":[)"
            R"({"id":0,"type":"video","codec":"HEVC"},)"
            R"({"id":1,"type":"audio","codec":"E-AC-3","properties":{"codec_id":"A_EAC3","language":"rus","audio_channels":6}})"
            R"(]})"));

    ManualRenderer renderer(params, nullptr, &fake);
    QSignalSpy spyFinished(&renderer, &ManualRenderer::finished);
    renderer.start();

    QTRY_COMPARE_WITH_TIMEOUT(spyFinished.count(), 1, 5000);

    const auto starts = fake.startInvocations();
    QVERIFY(starts.size() >= 3);
    const QStringList audioArgs = starts[1].arguments;
    QVERIFY(audioArgs.contains(QStringLiteral("-b:a")));
    QCOMPARE(audioArgs.at(audioArgs.indexOf(QStringLiteral("-b:a")) + 1), QStringLiteral("320k"));
    QVERIFY(audioArgs.contains(QStringLiteral("-ac")));
    QCOMPARE(audioArgs.at(audioArgs.indexOf(QStringLiteral("-ac")) + 1), QStringLiteral("2"));
}

int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    ManualRendererTest tc;
    return QTest::qExec(&tc, argc, argv);
}

#include "manualrenderer_test.moc"
