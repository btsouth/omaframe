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
      QString("color=c=#204080:s=%1x%2:d=%3:r=24").arg(width).arg(height).arg(durationSec, 0, 'f', 2),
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

} // namespace

class ArecExportTest : public QObject {
  Q_OBJECT
private slots:
  void timelineAndCropMapping() {
    const QVector<QPair<double, double>> kept{{1.0, 3.0}, {5.0, 8.0}};
    QCOMPARE(ArecExport::outputDurationMs(kept), qint64(5000));
    QCOMPARE(ArecExport::sourceToOutputMs(0.5, kept), qint64(-1));
    QCOMPARE(ArecExport::sourceToOutputMs(1.0, kept), qint64(0));
    QCOMPARE(ArecExport::sourceToOutputMs(2.5, kept), qint64(1500));
    QCOMPARE(ArecExport::sourceToOutputMs(4.0, kept), qint64(-1));
    QCOMPARE(ArecExport::sourceToOutputMs(6.0, kept), qint64(3000));
    QVERIFY(qAbs(ArecExport::outputToSourceSec(0, kept) - 1.0) < 0.01);
    QVERIFY(qAbs(ArecExport::outputToSourceSec(3000, kept) - 6.0) < 0.01);

    const QRectF crop(0.25, 0.25, 0.5, 0.5);
    QVERIFY(!ArecExport::mapPointToCrop(QPointF(0.1, 0.5), crop).has_value());
    const auto mid = ArecExport::mapPointToCrop(QPointF(0.5, 0.5), crop);
    QVERIFY(mid.has_value());
    QVERIFY(qAbs(mid->x() - 0.5) < 0.001);
    QVERIFY(qAbs(mid->y() - 0.5) < 0.001);
    QVERIFY(ArecExport::mapRectToCrop(QRectF(0.0, 0.0, 0.2, 0.2), crop).isEmpty());
  }

  void sttOutputParsers() {
    const QString silentOut =
        "Loading audio file: \"/tmp/s.wav\"\n"
        "Audio format: 16000 Hz, 1 channel(s), Int\n"
        "Processing 16000 samples (1.00s)...\n"
        "VAD backend: Whisper\n"
        "VAD: 0.00s speech (0.0% of audio)\n"
        "No speech detected, skipping transcription.\n";
    QCOMPARE(ArecExport::parseVoxtypeStdout(silentOut), QString());

    const QString speechOut =
        "Loading audio file: \"/tmp/u.wav\"\n"
        "Audio format: 16000 Hz, 1 channel(s), Int\n"
        "Processing 32000 samples (2.00s)...\n"
        "VAD backend: Whisper\n"
        "VAD: 1.40s speech (70.0% of audio)\n"
        "\n"
        "Click the Export button here.\n";
    QCOMPARE(ArecExport::parseVoxtypeStdout(speechOut),
             QString("Click the Export button here."));

    const QByteArray whisperJson = R"({
      "transcription": [
        {"offsets": {"from": 400, "to": 2100}, "text": "  First line "},
        {"offsets": {"from": 2500, "to": 4200}, "text": "Second ```line"}
      ]
    })";
    const auto segs = ArecExport::parseWhisperJson(whisperJson);
    QCOMPARE(segs.size(), 2);
    QCOMPARE(segs[0].startMs, qint64(400));
    QCOMPARE(segs[0].text, QString("First line"));
    QCOMPARE(segs[1].text, QString("Second '''line"));
  }

  void momentSelectionPrioritizesMarksDwellAndNarration() {
    ArecExport::Request req;
    req.duration = 12.0;
    req.keptRanges = {{0.0, 12.0}};
    Frame::Edit zoomEdit;
    zoomEdit.type = "zoom";
    zoomEdit.from = {0.2, 0.2};
    zoomEdit.to = {0.6, 0.6};
    zoomEdit.start = 2.0;
    zoomEdit.end = 4.0;
    Frame::Edit textEdit;
    textEdit.type = "text";
    textEdit.from = {0.1, 0.1};
    textEdit.to = {0.4, 0.2};
    textEdit.text = "Fix header\n```evil";
    textEdit.start = 6.0;
    textEdit.end = 8.0;
    req.edits = {zoomEdit, textEdit};
    for (int t = 9000; t <= 10500; t += 200)
      req.pointerTrack.samples.append({t, 0.72, 0.34, 0});

    const QVector<ArecExport::TranscriptSegment> transcript{
        {1000, 1800, "Look at the opening screen."}};
    const auto moments = ArecExport::selectMoments(req, transcript);
    QVERIFY(moments.size() >= 4);
    bool hasFlare = false, hasDraw = false, hasHover = false, hasNarration = false;
    for (const auto &m : moments) {
      QVERIFY(!m.caption.contains('\n'));
      QVERIFY(!m.caption.contains("```"));
      if (m.source == "flare")
        hasFlare = true;
      if (m.source == "draw")
        hasDraw = true;
      if (m.source == "hover")
        hasHover = true;
      if (m.source == "narration")
        hasNarration = true;
    }
    QVERIFY(hasFlare);
    QVERIFY(hasDraw);
    QVERIFY(hasHover);
    QVERIFY(hasNarration);
  }

  void exportBundleWritesValidArec14HonoringRedactionsAndCuts() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString videoPath = dir.filePath("demo-clip.mp4");
    QVERIFY(makeFixtureVideo(videoPath, 960, 600, 6.0, true));

    ArecExport::Request req;
    req.sourcePath = videoPath;
    req.title = "Demo Recording";
    req.outputDirectory = dir.path();
    req.duration = 6.0;
    req.keptRanges = {{0.5, 2.5}, {3.5, 5.5}}; // 4.0s output duration
    req.audioTracks = 1;
    req.scanSecrets = false; // deterministic without tesseract font variance
    req.omaframeVersion = "0.13.0";
    // Full-frame solid redaction cover across the whole clip so every exported
    // JPEG must be black (verifying redactions burn into both full frames and
    // detail crops).
    Frame::Edit redactEdit;
    redactEdit.type = "redact";
    redactEdit.from = {0.0, 0.0};
    redactEdit.to = {1.0, 1.0};
    redactEdit.start = 0.0;
    redactEdit.end = -1.0;
    Frame::Edit zoomEdit;
    zoomEdit.type = "zoom";
    zoomEdit.from = {0.25, 0.25};
    zoomEdit.to = {0.65, 0.65};
    zoomEdit.start = 0.8;
    zoomEdit.end = 2.0;
    req.edits = {redactEdit, zoomEdit};
    for (int t = 3700; t <= 5100; t += 200)
      req.pointerTrack.samples.append({t, 0.5, 0.5, 0});

    req.transcribeOverride = [](const QString &wavPath, QString &backendOut,
                                QString &gapOut) {
      Q_UNUSED(gapOut);
      QVector<ArecExport::TranscriptSegment> segs;
      if (QFileInfo(wavPath).size() > 44) {
        backendOut = "test-stt";
        segs.append({300, 1900, "Opening the export settings."});
        segs.append({2200, 3600, "Hovering over the save button."});
      }
      return segs;
    };

    const auto res = ArecExport::exportBundle(req);
    QVERIFY2(res.ok, qPrintable(res.error));
    QVERIFY(QFileInfo::exists(res.arecPath));
    QVERIFY(QFileInfo::exists(res.bundleDir + "/recording.md"));
    QVERIFY(QFileInfo::exists(res.bundleDir + "/recording.cursor.json"));
    QVERIFY(QFileInfo::exists(res.bundleDir + "/transcript.json"));
    QVERIFY(QFileInfo::exists(res.bundleDir + "/metadata.json"));
    QVERIFY(QFileInfo::exists(res.bundleDir + "/status.json"));
    QCOMPARE(res.transcriptCount, 2);
    QVERIFY(res.frameCount >= 2);

    // recording.arec and recording.md must be byte-identical (AREC 1.4 sec 3.5).
    QFile arecFile(res.arecPath);
    QFile mdFile(res.bundleDir + "/recording.md");
    QVERIFY(arecFile.open(QIODevice::ReadOnly));
    QVERIFY(mdFile.open(QIODevice::ReadOnly));
    const QByteArray arecBytes = arecFile.readAll();
    QCOMPARE(arecBytes, mdFile.readAll());

    const QString md = QString::fromUtf8(arecBytes);
    QVERIFY(md.startsWith("<!-- arec\nspec_version: 1.4\nprofile: recording\n-->"));
    QVERIFY(md.contains("## Metadata"));
    QVERIFY(md.contains("## Intent"));
    QVERIFY(md.contains("## Summary"));
    QVERIFY(md.contains("## Key moments"));
    QVERIFY(md.contains("## Capture gaps"));
    QVERIFY(md.contains("## Transcript"));
    QVERIFY(md.contains("[00:00] Opening the export settings."));

    // Verify every exported frame (and crop) reflects the solid redaction cover
    // (original video is blue #204080; redacted frame must be dark, not blue).
    const QDir framesDir(res.bundleDir + "/frames");
    const auto jpgs = framesDir.entryInfoList({"*.jpg"}, QDir::Files);
    QVERIFY(jpgs.size() >= res.frameCount);
    for (const QFileInfo &fi : jpgs) {
      QImage img(fi.absoluteFilePath());
      QVERIFY(!img.isNull());
      // Sample top-left corner away from any center pointer marker.
      const QColor px = img.pixelColor(4, 4);
      QVERIFY2(px.blue() < 40,
               qPrintable(QString("Frame %1 leaked unredacted blue=%2")
                              .arg(fi.fileName())
                              .arg(px.blue())));
    }

    // Verify cursor sidecar only retained samples inside kept ranges.
    QFile cursorFile(res.bundleDir + "/recording.cursor.json");
    QVERIFY(cursorFile.open(QIODevice::ReadOnly));
    const auto cursorObj = QJsonDocument::fromJson(cursorFile.readAll()).object();
    const auto samples = cursorObj.value("samples").toArray();
    QVERIFY(!samples.isEmpty());
    for (const auto &v : samples) {
      const qint64 t = v.toObject().value("t_ms").toInteger(-1);
      QVERIFY(t >= 2000 && t <= 4000);
    }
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
    const auto leftovers =
        QDir(dir.path()).entryList(QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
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
    video.exportArec(0.0, video.duration(), true, {}, false);
    QVERIFY(exportedSpy.wait(20000));

    QVERIFY(!video.arecPath().isEmpty());
    QVERIFY(QFileInfo::exists(video.arecPath()));
    QVERIFY(!video.arecDir().isEmpty());
    QVERIFY(video.arecSummary().contains("frame"));
    QCOMPARE(video.arecSecretCount(), 0);
  }
};

QTEST_MAIN(ArecExportTest)
#include "arec-export-test.moc"
