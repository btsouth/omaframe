#include "arec-export.hpp"
#include "video.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUrl>
#include <atomic>

namespace {

bool makeFixtureVideo(const QString &path, int width, int height,
                      double durationSec, bool withAudio = true) {
  QStringList args{
      "-hide_banner", "-loglevel", "error", "-y",
      "-f", "lavfi", "-i",
      QString("color=c=#204080:s=%1x%2:d=%3:r=24")
          .arg(width)
          .arg(height)
          .arg(durationSec, 0, 'f', 2),
  };
  if (withAudio) {
    args << "-f" << "lavfi" << "-i"
         << QString("sine=frequency=440:sample_rate=48000:duration=%1")
                .arg(durationSec, 0, 'f', 2);
  }
  args << "-c:v" << "libx264" << "-pix_fmt" << "yuv420p" << "-preset"
       << "ultrafast";
  if (withAudio)
    args << "-c:a" << "aac" << "-b:a" << "96k";
  args << path;
  QProcess p;
  p.start("ffmpeg", args);
  return p.waitForFinished(20000) && p.exitStatus() == QProcess::NormalExit &&
         p.exitCode() == 0 && QFileInfo(path).size() > 0;
}

// Creates a 6-second video with 3 distinct color bands:
// [0..2s) red, [2..4s) bright green (cut-out test), [4..6s) blue,
// plus a spoofed `title="pts_time:0"` metadata tag to test showinfo parsing.
bool makeThreeBandSpoofedVideo(const QString &path) {
  QProcess p;
  p.start("ffmpeg",
          {"-hide_banner", "-loglevel", "error", "-y",
           "-f", "lavfi", "-i", "color=c=#d02020:s=320x200:d=2:r=20",
           "-f", "lavfi", "-i", "color=c=#20e020:s=320x200:d=2:r=20",
           "-f", "lavfi", "-i", "color=c=#2040e0:s=320x200:d=2:r=20",
           "-filter_complex", "[0:v][1:v][2:v]concat=n=3:v=1:a=0[v]",
           "-map", "[v]", "-metadata", "title=pts_time:0",
           "-c:v", "libx264", "-pix_fmt", "yuv420p", "-preset", "ultrafast",
           path});
  return p.waitForFinished(20000) && p.exitStatus() == QProcess::NormalExit &&
         p.exitCode() == 0 && QFileInfo(path).size() > 0;
}

} // namespace

class ArecExportTest : public QObject {
  Q_OBJECT
private slots:
  void initTestCase() {
    // Isolate clipboard so tests never touch the developer's Wayland clipboard.
    qunsetenv("WAYLAND_DISPLAY");
  }

  void timelineAndCropMapping() {
    const QVector<QPair<double, double>> kept{{1.0, 3.0}, {5.0, 8.0}};
    QCOMPARE(ArecExport::outputDurationMs(kept), qint64(5000));
    QCOMPARE(ArecExport::sourceToOutputMs(0.5, kept), qint64(-1));
    QCOMPARE(ArecExport::sourceToOutputMs(1.0, kept), qint64(0));
    QCOMPARE(ArecExport::sourceToOutputMs(2.5, kept), qint64(1500));
    // Half-open [1.0, 3.0): 3.0 is the first removed frame, so excluded.
    QCOMPARE(ArecExport::sourceToOutputMs(3.0, kept), qint64(-1));
    QCOMPARE(ArecExport::sourceToOutputMs(4.0, kept), qint64(-1));
    QCOMPARE(ArecExport::sourceToOutputMs(6.0, kept), qint64(3000));

    // Cut join (output 2000 ms) must map to the start of the NEXT kept interval
    // (5.0 s), never to the first removed frame (3.0 s).
    QPair<double, double> range;
    const double joinSrc = ArecExport::outputToSourceSec(2000, kept, &range);
    QVERIFY2(qAbs(joinSrc - 5.0) < 0.02,
             qPrintable(QString("Expected ~5.0, got %1").arg(joinSrc)));
    QCOMPARE(range.first, 5.0);
    QCOMPARE(range.second, 8.0);

    const QRectF crop(0.25, 0.25, 0.5, 0.5);
    QVERIFY(!ArecExport::mapPointToCrop(QPointF(0.1, 0.5), crop).has_value());
    const auto mid = ArecExport::mapPointToCrop(QPointF(0.5, 0.5), crop);
    QVERIFY(mid.has_value());
    QVERIFY(qAbs(mid->x() - 0.5) < 0.001);
    QVERIFY(qAbs(mid->y() - 0.5) < 0.001);
    QVERIFY(ArecExport::mapRectToCrop(QRectF(0.0, 0.0, 0.2, 0.2), crop).isEmpty());
  }

  void sttParsersAndIsolatedVoxtypeConfig() {
    const QString silentOut =
        "Loading audio file: \"/tmp/s.wav\"\n"
        "Audio format: 16000 Hz, 1 channel(s), Int\n"
        "Processing 16000 samples (1.00s)...\n"
        "VAD backend: Whisper\n"
        "VAD: 0.00s speech (0.0% of audio)\n"
        "No speech detected, skipping transcription.\n";
    QCOMPARE(ArecExport::parseVoxtypeStdout(silentOut), QString());

    // Genuine spoken text starting with "Processing " after the blank separator
    // must be preserved.
    const QString speechOut =
        "Loading audio file: \"/tmp/u.wav\"\n"
        "Audio format: 16000 Hz, 1 channel(s), Int\n"
        "Processing 32000 samples (2.00s)...\n"
        "VAD backend: Whisper\n"
        "VAD: 1.40s speech (70.0% of audio)\n"
        "\n"
        "Processing orders takes too long here.\n";
    QCOMPARE(ArecExport::parseVoxtypeStdout(speechOut),
             QString("Processing orders takes too long here."));

    bool ok = false;
    const QByteArray whisperJson = R"({
      "transcription": [
        {"offsets": {"from": 400, "to": 1200}, "text": " [BLANK_AUDIO] "},
        {"offsets": {"from": 1300, "to": 2100}, "text": "  First line <!-- comment --> "},
        {"offsets": {"from": 2500, "to": 4200}, "text": "Second ```line [MUSIC]"}
      ]
    })";
    const auto segs = ArecExport::parseWhisperJson(whisperJson, &ok);
    QVERIFY(ok);
    QCOMPARE(segs.size(), 2);
    QCOMPARE(segs[0].startMs, qint64(1300));
    QVERIFY(!segs[0].text.contains("<!--"));
    QCOMPARE(segs[1].text, QString("Second '''line"));

    bool badOk = true;
    QVERIFY(ArecExport::parseWhisperJson("{not json", &badOk).isEmpty());
    QVERIFY(!badOk);

    // Verify isolated local Voxtype config pins local Whisper mode and model.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString modelPath = dir.filePath("ggml-base.en.bin");
    QFile mf(modelPath);
    QVERIFY(mf.open(QIODevice::WriteOnly));
    mf.write("stub");
    mf.close();

    ArecExport::LocalSttInfo info{true, "voxtype", "/usr/bin/voxtype", modelPath, {}};
    const QString cfgPath = dir.filePath("local.toml");
    QVERIFY(ArecExport::writeIsolatedVoxtypeConfig(info, cfgPath));
    QFile cf(cfgPath);
    QVERIFY(cf.open(QIODevice::ReadOnly));
    const QString cfg = QString::fromUtf8(cf.readAll());
    QVERIFY(cfg.contains("engine = \"whisper\""));
    QVERIFY(cfg.contains("mode = \"local\""));
    QVERIFY(cfg.contains(modelPath));
    QVERIFY(!cfg.contains("remote"));
  }

  void stubVoxtypeReceivesIsolatedConfigAndTranscribes() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("talk.mp4");
    QVERIFY(makeFixtureVideo(videoPath, 320, 200, 2.5, true));

    const QString modelPath = dir.filePath("ggml-base.en.bin");
    QFile mf(modelPath);
    QVERIFY(mf.open(QIODevice::WriteOnly));
    mf.write("stub");
    mf.close();

    const QString argsLog = dir.filePath("voxtype-args.txt");
    const QString stubPath = dir.filePath("stub-voxtype.sh");
    QFile sf(stubPath);
    QVERIFY(sf.open(QIODevice::WriteOnly));
    sf.write(QString("#!/usr/bin/env bash\n"
                     "printf '%s\\n' \"$@\" > \"%1\"\n"
                     "echo 'Loading audio file: test.wav'\n"
                     "echo 'Processing 16000 samples (1.00s)...'\n"
                     "echo ''\n"
                     "echo 'Stub local transcript line.'\n")
                 .arg(argsLog)
                 .toUtf8());
    sf.close();
    QVERIFY(QFile::setPermissions(stubPath, QFile::ReadOwner | QFile::WriteOwner |
                                                QFile::ExeOwner));

    ArecExport::Request req;
    req.sourcePath = videoPath;
    req.title = "Stub Voxtype";
    req.outputDirectory = dir.path();
    req.duration = 2.5;
    req.keptRanges = {{0.0, 2.5}};
    req.audioTracks = 1;
    req.includeTranscript = true;
    req.scanSecrets = false;
    req.sttOverride = ArecExport::LocalSttInfo{true, "voxtype", stubPath, modelPath, {}};

    const auto res = ArecExport::exportBundle(req);
    QVERIFY2(res.ok, qPrintable(res.error));
    QVERIFY(res.transcriptCount >= 1);
    QCOMPARE(res.sttBackend, QString("voxtype"));

    QFile af(argsLog);
    QVERIFY(af.open(QIODevice::ReadOnly));
    const QString logged = QString::fromUtf8(af.readAll());
    QVERIFY2(logged.contains("-c\n"), qPrintable(logged));
    QVERIFY2(logged.contains("voxtype-local.toml"), qPrintable(logged));
  }

  void momentSelectionHandlesRealZeroAreaMarksAndShortClips() {
    ArecExport::Request req;
    req.duration = 12.0;
    req.frameSize = QSize(1280, 720);
    req.keptRanges = {{0.0, 12.0}};

    // Real text mark (to == from), real step mark (only from set), and exact
    // horizontal arrow (zero height) must ALL become key moments.
    Frame::Edit labelEdit;
    labelEdit.type = "text";
    labelEdit.from = {0.3, 0.4};
    labelEdit.to = {0.3, 0.4};
    labelEdit.text = "Fix header\n<!-- ```evil";
    labelEdit.start = 2.0;
    labelEdit.end = 4.0;

    Frame::Edit stepEdit;
    stepEdit.type = "step";
    stepEdit.from = {0.7, 0.6};
    stepEdit.start = 5.0;
    stepEdit.end = 7.0;

    Frame::Edit horizArrow;
    horizArrow.type = "arrow";
    horizArrow.from = {0.2, 0.5};
    horizArrow.to = {0.6, 0.5};
    horizArrow.start = 8.0;
    horizArrow.end = 9.5;

    req.edits = {labelEdit, stepEdit, horizArrow};

    // Dwell near edge (0.04, 0.5): actual centroid must stay near 0.04, not
    // shifted to a clamped 0.22 zoom box center.
    for (int t = 10000; t <= 11400; t += 200)
      req.pointerTrack.samples.append({t, 0.04, 0.50, 0});

    const auto moments = ArecExport::selectMoments(req, {});
    bool foundLabel = false, foundStep = false, foundArrow = false, foundEdgeDwell = false;
    for (const auto &m : moments) {
      QVERIFY(!m.caption.contains('\n'));
      QVERIFY(!m.caption.contains("```"));
      QVERIFY(!m.caption.contains("<!--"));
      if (m.caption.contains("Fix header"))
        foundLabel = true;
      if (m.caption.contains("Annotated step 1")) {
        foundStep = true;
        QVERIFY2(qAbs(m.point.x() - 0.7) < 0.05 && qAbs(m.point.y() - 0.6) < 0.05,
                 "Step focus must be anchored at e.from, not midpoint to origin");
      }
      if (m.caption.contains("arrow")) {
        foundArrow = true;
        QVERIFY(qAbs(m.point.x() - 0.6) < 0.02);
      }
      if (m.source == "hover" && m.outputMs >= 9800) {
        foundEdgeDwell = true;
        QVERIFY2(m.point.x() < 0.08,
                 qPrintable(QString("Expected centroid ~0.04, got %1").arg(m.point.x())));
      }
    }
    QVERIFY(foundLabel);
    QVERIFY(foundStep);
    QVERIFY(foundArrow);
    QVERIFY(foundEdgeDwell);

    // A short 2.0s unmarked clip must produce BOTH opening and closing frames.
    ArecExport::Request shortReq;
    shortReq.duration = 2.0;
    shortReq.keptRanges = {{0.0, 2.0}};
    const auto shortMoments = ArecExport::selectMoments(shortReq, {});
    QVERIFY2(shortMoments.size() >= 2,
             qPrintable(QString("Expected >=2 moments for 2s clip, got %1")
                            .arg(shortMoments.size())));
  }

  void removedFootageNeverLeaksAndSpoofedMetadataCannotDefeatTimedRedaction() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("three-band.mp4");
    QVERIFY(makeThreeBandSpoofedVideo(videoPath));

    ArecExport::Request req;
    req.sourcePath = videoPath;
    req.title = "Cut And Redact";
    req.outputDirectory = dir.path();
    req.duration = 6.0;
    req.frameSize = QSize(320, 200);
    // Keep [0..2s) red and [4..6s) blue; remove [2..4s) bright green!
    req.keptRanges = {{0.0, 2.0}, {4.0, 6.0}};
    req.includeTranscript = false;
    req.scanSecrets = false;

    // Timed redaction ONLY covers [4.0..6.0] (the blue band). If metadata
    // `title=pts_time:0` fooled showinfo parsing, actualTime would be 0.0 and
    // this timed redaction would NOT apply to the blue frames!
    Frame::Edit timedCover;
    timedCover.type = "redact";
    timedCover.from = {0.0, 0.0};
    timedCover.to = {1.0, 1.0};
    timedCover.start = 4.0;
    timedCover.end = 6.0;
    req.edits = {timedCover};

    const auto res = ArecExport::exportBundle(req);
    QVERIFY2(res.ok, qPrintable(res.error));
    QVERIFY(res.frameCount >= 2);

    const QDir framesDir(res.bundleDir + "/frames");
    const auto jpgs = framesDir.entryInfoList({"*.jpg"}, QDir::Files);
    QVERIFY(!jpgs.isEmpty());
    for (const QFileInfo &fi : jpgs) {
      QImage img(fi.absoluteFilePath());
      QVERIFY(!img.isNull());
      const QColor px = img.pixelColor(16, 16);
      // Removed green band (#20e020) must NEVER appear in any exported JPEG.
      QVERIFY2(!(px.green() > 140 && px.red() < 80 && px.blue() < 80),
               qPrintable(QString("Cut green frame leaked in %1").arg(fi.fileName())));
      // Any frame from the second half (>= 2000ms output time) must be redacted
      // dark (not unredacted blue #2040e0).
      if (fi.fileName().contains("-3") || fi.fileName().contains("-2")) {
        QVERIFY2(px.blue() < 60,
                 qPrintable(QString("Timed redaction bypassed in %1 (blue=%2)")
                                .arg(fi.fileName())
                                .arg(px.blue())));
      }
    }
  }

  void ocrFailureAndSecretHitsAreReportedHonestly() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("secret-clip.mp4");
    QVERIFY(makeFixtureVideo(videoPath, 320, 200, 2.0, false));

    // Case 1: OCR fails -> ocrComplete must be false and gap stated.
    ArecExport::Request failReq;
    failReq.sourcePath = videoPath;
    failReq.title = "Ocr Fail";
    failReq.outputDirectory = dir.path();
    failReq.duration = 2.0;
    failReq.keptRanges = {{0.0, 2.0}};
    failReq.includeTranscript = false;
    failReq.scanSecrets = true;
    failReq.secretScanOverride = [](const QImage &) -> std::optional<int> {
      return std::nullopt;
    };
    const auto failRes = ArecExport::exportBundle(failReq);
    QVERIFY(failRes.ok);
    QVERIFY(!failRes.ocrComplete);
    QVERIFY(failRes.ocrFailedFrames > 0);

    // Case 2: OCR spots secrets -> secretHits populated with timestamps.
    ArecExport::Request hitReq = failReq;
    hitReq.title = "Ocr Hit";
    hitReq.secretScanOverride = [](const QImage &) -> std::optional<int> {
      return 2;
    };
    const auto hitRes = ArecExport::exportBundle(hitReq);
    QVERIFY(hitRes.ok);
    QVERIFY(hitRes.ocrComplete);
    QVERIFY(hitRes.secretFrameCount >= 1);
    QVERIFY(hitRes.totalSecretCount >= 2);
    QVERIFY(!hitRes.secretHits.isEmpty());
  }

  void cancellationCleansUpStagingDirectory() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("cancel-clip.mp4");
    QVERIFY(makeFixtureVideo(videoPath, 320, 200, 2.0, false));

    ArecExport::Request req;
    req.sourcePath = videoPath;
    req.title = "Cancelled";
    req.outputDirectory = dir.path();
    req.duration = 2.0;
    req.keptRanges = {{0.0, 2.0}};
    req.includeTranscript = false;
    req.scanSecrets = false;

    std::atomic_bool cancel{true};
    const auto res = ArecExport::exportBundle(req, &cancel);
    QVERIFY(!res.ok);
    QVERIFY(res.cancelled);
    QVERIFY(!QFileInfo::exists(dir.filePath("Cancelled.arec")));
    const auto leftovers = QDir(dir.path()).entryList(
        QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    QVERIFY(leftovers.isEmpty());
  }

  void videoExportArecEndToEnd() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("studio-demo.mp4");
    QVERIFY(makeFixtureVideo(videoPath, 800, 500, 3.0, false));

    Video video(nullptr, true);
    video.setOutputDirectory(QUrl::fromLocalFile(dir.path()));
    QSignalSpy loadedSpy(&video, &Video::loaded);
    video.open(QUrl::fromLocalFile(videoPath));
    QVERIFY(loadedSpy.wait(10000));

    QSignalSpy exportedSpy(&video, &Video::arecExported);
    video.exportArec(0.0, video.duration(), true, {}, false, "sig-1");
    QVERIFY(exportedSpy.wait(20000));

    QCOMPARE(exportedSpy.first().at(1).toString(), QString("sig-1"));
    QVERIFY(!video.arecPath().isEmpty());
    QVERIFY(QFileInfo::exists(video.arecPath()));
    QVERIFY(!video.arecDir().isEmpty());
    QVERIFY(video.arecSummary().contains("frame"));
    QCOMPARE(video.arecSecretCount(), 0);
  }

  void nonzeroTimelineOriginDoesNotDoubleShiftSeek() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("offset.mp4");
    QProcess p;
    p.start("ffmpeg",
            {"-hide_banner", "-loglevel", "error", "-y",
             "-f", "lavfi", "-i", "color=c=#d02020:s=160x120:d=1.5:r=25",
             "-f", "lavfi", "-i", "color=c=#2040e0:s=160x120:d=1.5:r=25",
             "-filter_complex", "[0:v][1:v]concat=n=2:v=1:a=0,setpts=PTS+1.0/TB[v]",
             "-map", "[v]", "-c:v", "libx264", "-pix_fmt", "yuv420p",
             "-preset", "ultrafast", videoPath});
    QVERIFY(p.waitForFinished(20000) && p.exitCode() == 0);

    ArecExport::Request req;
    req.sourcePath = videoPath;
    req.title = "Offset";
    req.outputDirectory = dir.path();
    req.duration = 3.0;
    req.timelineOrigin = 1.0;
    req.keptRanges = {{0.0, 1.0}}; // Only the red first second!
    req.includeTranscript = false;
    req.scanSecrets = false;

    const auto res = ArecExport::exportBundle(req);
    QVERIFY2(res.ok, qPrintable(res.error));
    QVERIFY(res.frameCount >= 1);
    const QDir framesDir(res.bundleDir + "/frames");
    for (const QFileInfo &fi : framesDir.entryInfoList({"*.jpg"}, QDir::Files)) {
      QImage img(fi.absoluteFilePath());
      QVERIFY(!img.isNull());
      const QColor px = img.pixelColor(16, 16);
      // If timelineOrigin were double-applied, 0.25s would seek to 1.25s+ and
      // either fail kept-range check or hit blue. Must be red!
      QVERIFY2(px.red() > 140 && px.blue() < 80,
               qPrintable(QString("Expected red in %1, got rgb(%2,%3,%4)")
                              .arg(fi.fileName())
                              .arg(px.red())
                              .arg(px.green())
                              .arg(px.blue())));
    }
  }
};

QTEST_MAIN(ArecExportTest)
#include "arec-export-test.moc"
