#include "history.hpp"
#include "mark-constraints.hpp"
#include "video.hpp"
#include "studio.hpp"
#include <QDataStream>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QUuid>
#include <QtConcurrent>
#include <QVector>
#include <algorithm>
#include <cmath>
#include <csignal>
#include <functional>
#include <vector>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>

static bool decodesVideoFrame(const QString &path, const QStringList &seek = {}) {
  QProcess decode;
  QStringList args{"-hide_banner", "-loglevel", "error", "-xerror"};
  args << seek << "-i" << path << "-map" << "0:v:0" << "-frames:v" << "1"
       << "-f" << "framecrc" << "pipe:1";
  decode.start("ffmpeg", args);
  if (!decode.waitForFinished(10000)) {
    decode.kill();
    decode.waitForFinished();
    return false;
  }
  bool frame = false;
  for (const auto &line : decode.readAllStandardOutput().split('\n'))
    frame |= !line.trimmed().isEmpty() && !line.startsWith('#');
  return decode.exitStatus() == QProcess::NormalExit &&
         decode.exitCode() == 0 && frame;
}

static QString seconds(double value) { return QString::number(value, 'f', 3); }

bool hidesVideo(const Frame::Edit &edit) {
  return edit.type == "blur" || edit.type == "redact";
}
bool pointsInVideo(const Frame::Edit &edit) {
  return !hidesVideo(edit) && edit.type != "crop" && edit.type != "zoom" &&
         edit.type != "spotlight";
}

struct SpotlightSlice {
  double start = 0;
  double end = 0;
  QVector<Frame::Edit> edits;
  QByteArray key;
};

QVector<SpotlightSlice> buildSpotlightSlices(const QVector<Frame::Edit> &edits,
                                             QSize size, double duration,
                                             int hiddenIndex) {
  QVector<const Frame::Edit *> spots;
  QVector<double> cuts;
  for (int i = 0; i < edits.size(); ++i) {
    if (i == hiddenIndex || edits[i].type != "spotlight")
      continue;
    const double s = std::clamp(edits[i].start, 0.0, duration);
    const double e =
        edits[i].end < 0 ? duration : std::clamp(edits[i].end, 0.0, duration);
    if (e - s <= 1e-4)
      continue;
    spots.append(&edits[i]);
    cuts.append(s);
    cuts.append(e);
  }
  if (spots.isEmpty() || size.isEmpty())
    return {};
  std::sort(cuts.begin(), cuts.end());
  QVector<double> uniq;
  for (double t : cuts)
    if (uniq.isEmpty() || t - uniq.last() > 1e-4)
      uniq.append(t);
  QVector<SpotlightSlice> slices;
  for (int k = 0; k + 1 < uniq.size(); ++k) {
    const double a = uniq[k], b = uniq[k + 1];
    const double mid = (a + b) * 0.5;
    QVector<Frame::Edit> active;
    for (const Frame::Edit *sp : spots) {
      const double e = sp->end < 0 ? duration : sp->end;
      if (mid >= sp->start && mid <= e)
        active.append(*sp);
    }
    if (active.isEmpty())
      continue;
    QByteArray key;
    QDataStream out(&key, QIODevice::WriteOnly);
    out << size << int(active.size());
    for (const Frame::Edit &sp : active)
      out << sp.from << sp.to << sp.opacity;
    if (!slices.isEmpty() && slices.last().key == key &&
        std::abs(slices.last().end - a) < 1e-3) {
      slices.last().end = b;
    } else {
      slices.append({a, b, std::move(active), key});
    }
  }
  return slices;
}

QImage renderSpotlightSlice(const SpotlightSlice &slice, QSize size) {
  QImage clear(size, QImage::Format_ARGB32_Premultiplied);
  clear.fill(Qt::transparent);
  return Frame::applyEdits(clear, slice.edits, false);
}

QImage renderVideoMark(const QVector<Frame::Edit> &edits, int index, QSize size,
                       QRect *area) {
  if (index < 0 || index >= edits.size() || size.isEmpty() ||
      !pointsInVideo(edits[index]))
    return {};
  Frame::Edit edit = edits[index];
  if (edit.type == "step") {
    edit.number = 0;
    for (int i = 0; i <= index; ++i)
      edit.number += edits[i].type == "step";
  }
  QImage clear(size, QImage::Format_ARGB32_Premultiplied);
  clear.fill(Qt::transparent);
  const QImage drawn = Frame::applyEdits(clear, {edit}, false);
  const QRectF bounds = Frame::annotationBounds(edit, clear);
  const double unit =
      std::max(1.0, std::min(size.width(), size.height()) / 200.0);
  const int sizeMargin =
      int(std::ceil(unit * 12.0 * std::clamp(edit.size, 0.5, 8.0)));
  const int margin = std::max(std::max(size.width(), size.height()) / 16 + 24,
                              sizeMargin + 16);
  const QRect search =
      QRect(QPoint(int(bounds.left() * size.width()), int(bounds.top() * size.height())),
            QPoint(int(bounds.right() * size.width()), int(bounds.bottom() * size.height())))
          .adjusted(-margin, -margin, margin, margin)
          .intersected(drawn.rect());
  int left = search.right() + 1, right = -1, top = search.bottom() + 1, bottom = -1;
  for (int y = search.top(); y <= search.bottom(); ++y) {
    const QRgb *row = reinterpret_cast<const QRgb *>(drawn.constScanLine(y));
    for (int x = search.left(); x <= search.right(); ++x)
      if (qAlpha(row[x])) {
        left = std::min(left, x);
        right = std::max(right, x);
        top = std::min(top, y);
        bottom = std::max(bottom, y);
      }
  }
  if (right < 0)
    return {};
  *area = QRect(QPoint(left, top), QPoint(right, bottom));
  return drawn.copy(*area);
}

// The part of a filter that turns it on while a mark shows, with its times
// moved back by `offset`. False when the mark ends before the input starts.
static bool markTiming(double start, double end, double offset, QString *enable) {
  const bool untilEnd = end < 0;
  start = std::max(0., start - offset);
  end -= offset;
  if (!untilEnd && end <= start)
    return false;
  *enable = untilEnd ? QString(":enable='gte(t,%1)'").arg(seconds(start))
                     : QString(":enable='between(t,%1,%2)'").arg(seconds(start), seconds(end));
  return true;
}

QStringList videoMarkFilters(const QVector<Frame::Edit> &edits, QSize size,
                             double offset, const QString &input,
                             const QString &output,
                             const QVector<VideoOverlay> &overlays) {
  if (size.isEmpty())
    return {};
  QStringList chains;
  QString current = input;
  int index = 0;
  for (const auto &edit : edits) {
    QString enable;
    if (!hidesVideo(edit) || !markTiming(edit.start, edit.end, offset, &enable))
      continue;
    // Even edges line up with the half-size colour planes of yuv420p, so the
    // covered area never leaves a fringe of the original colour.
    const QRectF area =
        QRectF(QPointF(edit.from.x() * size.width(), edit.from.y() * size.height()),
               QPointF(edit.to.x() * size.width(), edit.to.y() * size.height()))
            .normalized();
    const int left = std::clamp(int(std::floor(area.left() / 2)) * 2, 0, size.width());
    const int top = std::clamp(int(std::floor(area.top() / 2)) * 2, 0, size.height());
    const int right = std::clamp(int(std::ceil(area.right() / 2)) * 2, 0, size.width());
    const int bottom = std::clamp(int(std::ceil(area.bottom() / 2)) * 2, 0, size.height());
    const int width = right - left, height = bottom - top;
    if (width < 2 || height < 2)
      continue;
    const QString next = QString("[mark%1]").arg(index);
    const QString rect = QString("%1:%2:%3:%4").arg(width).arg(height).arg(left).arg(top);
    if (edit.type == "redact") {
      // The same solid colour as a redacted screenshot.
      chains << QString("%1drawbox=x=%2:y=%3:w=%4:h=%5:color=0x151a20@1:t=fill%6%7")
                    .arg(current).arg(left).arg(top).arg(width).arg(height)
                    .arg(enable, next);
    } else {
      // Three times the screenshot's radius: at that strength text in a
      // recording is gone, not just soft, and the saved video is never easier
      // to read than the preview in review.
      const int sigma = 3 * Frame::blurRadius(edit, size);
      chains << QString("%1split[mark%2base][mark%2area]").arg(current).arg(index)
             << QString("[mark%1area]crop=%2,gblur=sigma=%3[mark%1soft]")
                    .arg(index).arg(rect).arg(sigma)
             << QString("[mark%1base][mark%1soft]overlay=%2:%3%4%5")
                    .arg(index).arg(left).arg(top).arg(enable, next);
    }
    current = next;
    ++index;
  }
  for (const auto &overlay : overlays) {
    QString enable;
    if (!markTiming(overlay.start, overlay.end, offset, &enable))
      continue;
    const QString next = QString("[mark%1]").arg(index);
    chains << QString("%1[%2:v]overlay=%3:%4%5%6")
                  .arg(current).arg(overlay.input).arg(overlay.area.x())
                  .arg(overlay.area.y()).arg(enable, next);
    current = next;
    ++index;
  }
  if (chains.isEmpty())
    return {};
  chains.last().chop(current.size());
  chains.last() += output;
  return chains;
}

static void removeAbandonedExports(const QString &directory) {
  static const QRegularExpression pattern(
      R"(^\..+-edited(?:-(?:[2-9]|[1-9][0-9]+))?-[0-9a-f]{6}\.part\.(mp4|gif)$)");
  const auto cutoff = QDateTime::currentDateTimeUtc().addSecs(-3600);
  for (const auto &file : QDir(directory).entryInfoList(
           QDir::Files | QDir::Hidden | QDir::NoSymLinks)) {
    if (pattern.match(file.fileName()).hasMatch() &&
        file.lastModified() < cutoff)
      QFile::remove(file.absoluteFilePath());
  }
  for (const auto &entry : QDir(directory).entryInfoList(
           QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot |
           QDir::NoSymLinks)) {
    if (entry.fileName().startsWith(".omaframe-arec-part-") &&
        entry.lastModified() < cutoff)
      QDir(entry.absoluteFilePath()).removeRecursively();
  }
}

void Video::ensureStartupMetadata() {
  if (m_startupScanned)
    return;
  m_startupScanned = true;
  refreshDrafts();
  removeAbandonedExports(m_directory);
}

Video::Video(QObject *parent, bool deferStartupScan) : QObject(parent) {
  m_draftTimer.setSingleShot(true);
  m_draftTimer.setInterval(250);
  connect(&m_draftTimer, &QTimer::timeout, this, &Video::saveDraftNow);
  m_audioProxyTimer.setSingleShot(true);
  m_audioProxyTimer.setInterval(250);
  connect(&m_audioProxyTimer, &QTimer::timeout, this, &Video::rebuildAudioProxy);
  m_marks.setLockCheck([this] { return m_busy; });
  connect(&m_marks, &MarkDocument::message, this, [this](const QString &text) {
    m_status = text;
    emit changed();
  });
  connect(&m_marks, &MarkDocument::edited, this, [this](bool modified) {
    renderOverlays();
    renderFramePreview();
    emit changed();
    if (modified && !m_source.isEmpty()) {
      m_draftDeleted = false;
      m_draftTimer.start();
    }
  });
  m_directory =
      QSettings()
          .value("videoDirectory", QStandardPaths::writableLocation(
                                       QStandardPaths::MoviesLocation) +
                                       "/Omaframe")
          .toString();
  m_frameStyle = std::clamp(QSettings().value("video/frameStyle", 2).toInt(), 0, 8);
  m_frameAspect = std::clamp(QSettings().value("video/frameAspect", 0).toInt(), 0, 4);
  m_framePadding =
      std::clamp(QSettings().value("video/framePadding", 0.06).toDouble(), 0.02, 0.22);
  m_localStt = ArecExport::detectLocalStt();
  if (deferStartupScan) {
    QTimer::singleShot(250, this, &Video::ensureStartupMetadata);
  } else {
    ensureStartupMetadata();
  }
  // x264 uses every core; run it below normal priority so the desktop stays
  // responsive during an export.
  m_encoder.setChildProcessModifier([] {
    ::prctl(PR_SET_PDEATHSIG, SIGKILL);
    setpriority(PRIO_PROCESS, 0, 10);
  });
  connect(&m_encoder, &QProcess::readyReadStandardError, this, [this] {
    m_error = (m_error + QString::fromUtf8(m_encoder.readAllStandardError()))
                  .right(2400);
  });
  connect(&m_encoder, &QProcess::readyReadStandardOutput, this, [this] {
    m_progressBuffer += m_encoder.readAllStandardOutput();
    while (m_progressBuffer.contains('\n')) {
      int pos = m_progressBuffer.indexOf('\n');
      const QByteArray line = m_progressBuffer.left(pos);
      m_progressBuffer.remove(0, pos + 1);
      if (line.startsWith("out_time_us=")) {
        m_progress = std::clamp(
            line.mid(12).toDouble() / 1000000. / m_exportDuration, 0., 0.99);
        emit changed();
      }
    }
  });
  connect(&m_encoder, &QProcess::errorOccurred, this,
          [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) {
              m_busy = false;
              m_status =
                  "Could not start FFmpeg. Install ffmpeg and try again.";
              QFile::remove(m_temporary);
              emit changed();
              emit exportFailed();
            }
          });
  connect(&m_encoder, qOverload<int, QProcess::ExitStatus>(&QProcess::finished),
          this, [this](int code, QProcess::ExitStatus status) {
            if (m_cancelled) {
              m_busy = false;
              QFile::remove(m_temporary);
              m_status = "Export cancelled. Your recording is unchanged.";
            } else if (code != 0 || status != QProcess::NormalExit) {
              m_busy = false;
              QFile::remove(m_temporary);
              qWarning().noquote() << "Video export failed:" << m_error.simplified();
              m_status = "Couldn't save the video. Check the save folder and "
                         "free space, then try again.";
            } else {
              m_status = m_gifExport ? "Checking the exported GIF…"
                                     : "Checking the exported video…";
              emit changed();
              auto *watcher = new QFutureWatcher<bool>(this);
              connect(watcher, &QFutureWatcher<bool>::finished, this,
                      [this, watcher] {
                        const bool valid = watcher->result();
                        bool saved = false;
                        watcher->deleteLater();
                        m_busy = false;
                        if (m_cancelled) {
                          QFile::remove(m_temporary);
                          m_status = "Export cancelled. Your recording is unchanged.";
                        } else if (!valid) {
                          const qint64 limitBytes = qint64(m_targetSizeMb) * 1024 * 1024;
                          const qint64 actualBytes = QFileInfo(m_temporary).size();
                          if (!m_gifExport && m_targetSizeMb > 0 &&
                              m_exportBitrateScale > 0.8 && actualBytes > limitBytes) {
                            QFile::remove(m_temporary);
                            const double tighter = std::clamp(
                                double(limitBytes) / double(std::max<qint64>(1, actualBytes)) * 0.88,
                                0.45, 0.78);
                            exportEditedAs(m_exportStart, m_exportEnd, m_muteExport,
                                           m_exportRemovedRanges, false, tighter);
                            return;
                          }
                          QFile::remove(m_temporary);
                          if (!m_gifExport && m_targetSizeMb > 0 &&
                              actualBytes > limitBytes) {
                            m_status = QString("Could not fit the video under %1 MB. "
                                               "Try capping at 1080p or trimming the clip.")
                                           .arg(m_targetSizeMb);
                          } else {
                            m_status = "The exported video could not be played. "
                                       "Your original recording is unchanged.";
                          }
                        } else if (!QFile::rename(m_temporary, m_final)) {
                          QFile::remove(m_temporary);
                          m_status = "Could not finish saving the clip. "
                                     "Check the save folder.";
                        } else {
                          saved = true;
                          m_progress = 1;
                          const QString summary =
                              QString("%1 s · %2")
                                  .arg(m_exportDuration, 0, 'f', 1)
                                  .arg(QLocale().formattedDataSize(
                                      QFileInfo(m_final).size()));
                          if (m_gifExport) {
                            m_gifSaved = m_final;
                            m_gifSummary = summary;
                          } else {
                            m_saved = m_final;
                            m_savedSummary = summary;
                          }
                          m_status = "Saved " + QFileInfo(m_final).fileName() +
                                     " · " + summary +
                                     ". The original is unchanged.";
                        }
                        emit changed();
                        if (saved && m_gifExport)
                          emit gifExported(QUrl::fromLocalFile(m_gifSaved));
                        else if (saved)
                          emit exported(QUrl::fromLocalFile(m_saved));
                        else
                          emit exportFailed();
                      });
              watcher->setFuture(QtConcurrent::run(
                  [path = m_temporary, expected = m_exportDuration,
                   gif = m_gifExport,
                   expectedAudio = m_exportExpectedAudio,
                   maxBytes = (!m_gifExport && m_targetSizeMb > 0)
                                  ? qint64(m_targetSizeMb) * 1024 * 1024
                                  : qint64(0)] {
                    const qint64 fileSize = QFileInfo(path).size();
                    if (fileSize < (gif ? 16 : 1024))
                      return false;
                    if (maxBytes > 0 && fileSize > maxBytes)
                      return false;
                    QProcess probe;
                    probe.start("ffprobe", {"-v", "error", "-show_entries",
                                            "format=duration:stream=codec_type,width,height",
                                            "-of", "json", path});
                    if (!probe.waitForFinished(10000)) {
                      probe.kill();
                      probe.waitForFinished();
                      return false;
                    }
                    const auto doc = QJsonDocument::fromJson(
                                         probe.readAllStandardOutput())
                                         .object();
                    const double duration = doc.value("format")
                                                .toObject()
                                                .value("duration")
                                                .toString()
                                                .toDouble();
                    bool hasVideo = false;
                    int audioTracks = 0;
                    for (const auto &item : doc.value("streams").toArray()) {
                      const auto stream = item.toObject();
                      hasVideo |= stream.value("codec_type").toString() ==
                                      "video" &&
                                  stream.value("width").toInt() > 0 &&
                                  stream.value("height").toInt() > 0;
                      audioTracks += stream.value("codec_type").toString() == "audio";
                    }
                    if (probe.exitCode() != 0 || !hasVideo ||
                        audioTracks != expectedAudio ||
                        !std::isfinite(duration) ||
                        std::abs(duration - expected) >
                            std::max(0.35, expected * 0.02))
                      return false;
                    const double tail = std::min(1.0, duration);
                    return decodesVideoFrame(path) &&
                           decodesVideoFrame(
                               path, {"-sseof", QString::number(-tail, 'f', 3)});
                  }));
              return;
            }
            emit changed();
            emit exportFailed();
          });
}
Video::~Video() {
  if (m_thumbCancel)
    *m_thumbCancel = true;
  cancelAudioProxy();
  cancelWaveform();
  cancelSilenceDetect();
  cancelClipboardProcess();
  saveDraftNow();
  cancelClipboardProcess();
  if (m_arecCancel)
    m_arecCancel->store(true);
  m_arecFuture.waitForFinished();
  ++m_finishThumbGen;
  m_finishThumbFuture.waitForFinished();
  if (m_encoder.state() != QProcess::NotRunning) {
    m_encoder.kill();
    m_encoder.waitForFinished(3000);
  }
  if (!m_temporary.isEmpty())
    QFile::remove(m_temporary);
}
void Video::open(const QUrl &url) {
  if (m_busy || !url.isLocalFile())
    return;
  cancelAudioProxy();
  cancelWaveform();
  cancelSilenceDetect();
  cancelClipboardProcess();
  saveDraftNow();
  m_busy = true;
  m_exporting = false;
  m_status = "Reading recording…";
  emit opening();
  emit changed();
  struct Result {
    double duration = 0;
    double frameRate = 60.0;
    double videoStartTime = 0.0;
    double formatStartTime = 0.0;
    int videoStreamIndex = 0;
    QString dimensions, error;
    QSize frameSize;
    int audioTracks = 0;
    bool copyCompatible = false;
  };
  auto *watcher = new QFutureWatcher<Result>(this);
  connect(watcher, &QFutureWatcher<Result>::finished, this,
          [this, watcher, url] {
            const auto r = watcher->result();
            watcher->deleteLater();
            m_busy = false;
            if (!r.error.isEmpty()) {
              m_pendingDraft.clear();
              m_status = r.error;
              emit changed();
              return;
            }
            ++m_sourceGeneration;
            m_source = url;
            const QFileInfo sourceInfo(url.toLocalFile());
            m_sourceSize = sourceInfo.size();
            m_sourceModified = sourceInfo.lastModified().toMSecsSinceEpoch();
            m_name = QFileInfo(url.toLocalFile()).fileName();
            m_duration = r.duration;
            m_frameRate = r.frameRate;
            m_videoStartTime = r.videoStartTime;
            m_formatStartTime = r.formatStartTime;
            m_videoStreamIndex = r.videoStreamIndex;
            m_dimensions = r.dimensions;
            m_frameSize = r.frameSize;
            m_framePreviewKey.clear();
            m_finishSample = {};
            ++m_finishThumbGen;
            m_finishThumbRevision = 0;
            // The marks only need the frame's size, for placing labels.
            QImage frame(m_frameSize, QImage::Format_ARGB32_Premultiplied);
            frame.fill(Qt::transparent);
            m_marks.reset(frame);
            m_marks.setDuration(m_duration);
            m_marks.setPlayhead(0);
            renderOverlays();
            m_audioTracks = r.audioTracks;
            m_copyCompatible = r.copyCompatible;
            m_saved.clear();
            m_savedSummary.clear();
            m_gifSaved.clear();
            m_gifSummary.clear();
            m_arecPath.clear();
            m_arecDir.clear();
            m_arecSummary.clear();
            m_arecTranscriptStatus.clear();
            m_lastFlaggedArecDir.clear();
            m_lastFlaggedArecFiles.clear();
            m_lastFlaggedArecDev = 0;
            m_lastFlaggedArecIno = 0;
            m_lastFlaggedFramesDev = 0;
            m_lastFlaggedFramesIno = 0;
            m_arecSecretCount = 0;
            m_arecTotalSecrets = 0;
            m_arecSecretHits.clear();
            m_arecOcrComplete = false;
            m_arecAutoCopied = false;
            m_progress = 0;
            m_status = "Edits are saved as a new file. " + m_name +
                       " stays as it is.";
            m_draftId.clear();
            m_draftDeleted = false;
            m_draftOwned = false;
            m_draftSignature.clear();
            m_savedSignature.clear();
            m_editState = {{"clipStart", 0.},
                           {"clipEnd", m_duration},
                           {"muted", false},
                           {"cuts", QVariantList{}}};
            m_frameEnabled = false;
            m_maxOutputHeight = 0;
            m_targetSizeMb = 0;
            m_voiceBalance = 0.0;
            m_audioProxy.clear();
            m_audioProxyFile.clear();
            m_audioProxyDir.reset();
            m_audioProxySlot = 0;
            m_waveform.clear();
            m_detectingSilences = false;
            ++m_audioProxyGen;
            ++m_waveformGen;
            ++m_silenceGen;
            m_adaptiveHue = QColor();
            m_desktopBackdrop = Frame::desktopBackdrop();
            m_pointerTrack =
                PointerTelemetry::load(m_source.toLocalFile() + ".pointer.json");
            readAudioRoles();
            readCameraTrack();
            restorePendingDraft();
            renderFramePreview();
            makeThumbnails();
            makeWaveform();
            if (m_hasDualAudio)
              rebuildAudioProxy();
            emit changed();
            emit loaded();
          });
  watcher->setFuture(QtConcurrent::run([url] {
    Result r;
    QProcess probe;
    probe.start("ffprobe", {"-v", "error", "-show_format", "-show_streams",
                            "-of", "json", url.toLocalFile()});
    if (!probe.waitForFinished(10000)) {
      probe.kill();
      probe.waitForFinished();
      r.error = "Could not read the recording. Check that ffmpeg is installed.";
      return r;
    }
    const auto doc =
        QJsonDocument::fromJson(probe.readAllStandardOutput()).object();
    bool hasVideo = false;
    bool compatibleAudio = true;
    bool h264 = false;
    int videoStreamsSeen = 0;
    for (const auto &value : doc.value("streams").toArray()) {
      const auto stream = value.toObject();
      const QString type = stream.value("codec_type").toString();
      if (type == "audio") {
        ++r.audioTracks;
        compatibleAudio &= stream.value("codec_name").toString() == "aac";
      }
      if (type == "video") {
        if (!hasVideo) {
          hasVideo = true;
          r.videoStreamIndex = videoStreamsSeen;
          h264 = stream.value("codec_name").toString() == "h264";
          r.frameSize = QSize(stream.value("width").toInt(),
                              stream.value("height").toInt());
          // FFmpeg and the player turn frames upright, so marks are placed on
          // the upright picture. A quarter turn swaps its width and height.
          int rotation = stream.value("tags").toObject().value("rotate").toString().toInt();
          for (const auto &side : stream.value("side_data_list").toArray())
            if (side.toObject().contains("rotation"))
              rotation = side.toObject().value("rotation").toInt();
          if (qAbs(rotation) % 180 == 90)
            r.frameSize.transpose();
          r.dimensions = QString("%1 × %2")
                             .arg(r.frameSize.width())
                             .arg(r.frameSize.height());
          r.duration = stream.value("duration").toString().toDouble();
          const double st = stream.value("start_time").toString().toDouble();
          if (std::isfinite(st) && st > 0.0)
            r.videoStartTime = st;
          auto parseRate = [](const QString &rate) -> double {
            const auto parts = rate.split('/');
            if (parts.size() == 2) {
              const double num = parts[0].toDouble(), den = parts[1].toDouble();
              if (num > 0 && den > 0)
                return num / den;
            }
            return rate.toDouble();
          };
          double fps = parseRate(stream.value("avg_frame_rate").toString());
          if (!std::isfinite(fps) || fps < 1.0 || fps > 240.0)
            fps = parseRate(stream.value("r_frame_rate").toString());
          if (std::isfinite(fps) && fps >= 1.0 && fps <= 240.0)
            r.frameRate = fps;
        }
        ++videoStreamsSeen;
      }
    }
    const auto formatObj = doc.value("format").toObject();
    const double formatDuration = formatObj.value("duration").toString().toDouble();
    if (formatDuration > 0)
      r.duration = formatDuration;
    const double formatStart = formatObj.value("start_time").toString().toDouble();
    if (std::isfinite(formatStart) && formatStart > 0.0)
      r.formatStartTime = formatStart;
    if (probe.exitCode() != 0 || !hasVideo || !std::isfinite(r.duration) ||
        r.duration < 0.1)
      r.error =
          "This file does not contain a readable video with a known duration.";
    r.copyCompatible = h264 && compatibleAudio &&
                       QStringList{"mp4", "mov", "m4v"}.contains(
                           QFileInfo(url.toLocalFile()).suffix().toLower());
    return r;
  }));
}
void Video::makeThumbnails() {
  const int generation = ++m_generation;
  if (m_thumbCancel)
    *m_thumbCancel = true;
  const auto cancel = m_thumbCancel = std::make_shared<std::atomic_bool>(false);
  m_thumbnails.clear();
  m_thumbnailsLoading = false;
  m_thumbnailDir = std::make_unique<QTemporaryDir>();
  if (!m_thumbnailDir->isValid())
    return;
  m_thumbnailsLoading = true;
  auto *watcher = new QFutureWatcher<QStringList>(this);
  connect(watcher, &QFutureWatcher<QStringList>::finished, this,
          [this, watcher, generation] {
            watcher->deleteLater();
            if (generation != m_generation)
              return;
            m_thumbnails = watcher->result();
            m_thumbnailsLoading = false;
            if (!m_thumbnails.isEmpty()) {
              const QImage sample(QUrl(m_thumbnails.first()).toLocalFile());
              if (!sample.isNull()) {
                m_finishSample = sample;
                if (!m_adaptiveHue.isValid()) {
                  m_adaptiveHue = Frame::dominantHue(sample);
                  if (frameActive() && m_frameStyle == 4)
                    renderFramePreview();
                }
                renderFinishThumbnails();
              }
            }
            emit changed();
          });
  watcher->setFuture(QtConcurrent::run([dir = m_thumbnailDir->path(),
                                        file = m_source.toLocalFile(),
                                        duration = m_duration, cancel] {
    // Each frame is a short seek of its own. Keep a sliding pool of workers
    // full so a slow keyframe seek does not stall the remaining frames.
    const int limit = std::clamp(QThread::idealThreadCount() / 2, 2, 8);
    auto framePath = [&](int i) {
      return QString("%1/%2.jpg").arg(dir).arg(i, 2, 10, QChar('0'));
    };
    struct Slot {
      int index = -1;
      std::unique_ptr<QProcess> process;
      QDeadlineTimer deadline;
    };
    std::vector<Slot> active;
    active.reserve(size_t(limit));
    QStringList frames(ThumbnailCount);
    int next = 0;
    auto launchNext = [&] {
      while (!*cancel && int(active.size()) < limit && next < ThumbnailCount) {
        const int i = next++;
        auto ffmpeg = std::make_unique<QProcess>();
        ffmpeg->start(
            "ffmpeg",
            {"-hide_banner", "-loglevel", "error", "-nostdin", "-y", "-ss",
             QString::number(duration * (i + 0.5) / ThumbnailCount, 'f', 3),
             "-i", file, "-frames:v", "1", "-an", "-vf", "scale=-2:120",
             "-q:v", "5", framePath(i)});
        active.push_back({i, std::move(ffmpeg), QDeadlineTimer(10000)});
      }
    };
    launchNext();
    while (!active.empty()) {
      if (*cancel) {
        for (auto &slot : active) {
          if (slot.process->state() != QProcess::NotRunning) {
            slot.process->kill();
            slot.process->waitForFinished(500);
          }
        }
        return QStringList();
      }
      bool progressed = false;
      for (size_t k = 0; k < active.size();) {
        auto &slot = active[k];
        const bool finished =
            slot.process->state() == QProcess::NotRunning ||
            slot.process->waitForFinished(k == 0 ? 15 : 1);
        const bool timedOut = !finished && slot.deadline.hasExpired();
        if (!finished && !timedOut) {
          ++k;
          continue;
        }
        if (timedOut) {
          slot.process->kill();
          slot.process->waitForFinished(500);
        }
        const QString path = framePath(slot.index);
        if (!timedOut && slot.process->exitStatus() == QProcess::NormalExit &&
            slot.process->exitCode() == 0 && QFileInfo::exists(path))
          frames[slot.index] = QUrl::fromLocalFile(path).toString();
        active.erase(active.begin() + ptrdiff_t(k));
        progressed = true;
      }
      if (progressed)
        launchNext();
    }
    if (*cancel)
      return QStringList();
    // A frame past the last keyframe can come back empty. Each missing frame
    // repeats the one before it, or the first that worked.
    const auto found =
        std::find_if(frames.begin(), frames.end(),
                     [](const QString &frame) { return !frame.isEmpty(); });
    if (found == frames.end())
      return QStringList();
    QString last = *found;
    for (auto &frame : frames) {
      if (frame.isEmpty())
        frame = last;
      last = frame;
    }
    return frames;
  }));
}
// What a mark looks like on its own, leaving out when it shows.
static QByteArray markLook(const QVector<Frame::Edit> &edits, int index,
                           QSize size) {
  const Frame::Edit &edit = edits[index];
  int number = 0;
  if (edit.type == "step")
    for (int i = 0; i <= index; ++i)
      number += edits[i].type == "step";
  QByteArray key;
  QDataStream out(&key, QIODevice::WriteOnly);
  out << size << edit.type << edit.from << edit.to << edit.text << edit.color
      << edit.size << edit.textStyle << edit.textAlign << edit.background
      << edit.backgroundOpacity << edit.points << number << edit.textBox
      << edit.outline << edit.arrowHead << edit.curve << edit.doubleHead
      << edit.filled << edit.opacity << edit.numberColor;
  return key;
}
void Video::renderOverlays() {
  QVariantList list;
  QHash<QByteArray, DrawnMark> drawn;
  QSet<QString> keepMarks, keepSpots;
  const auto &edits = m_marks.edits();
  const double width = std::max(1, m_frameSize.width());
  const double height = std::max(1, m_frameSize.height());
  // Union overlapping spotlights per disjoint time interval so concurrent
  // spotlights never dim each other's focus cutouts.
  const QVector<SpotlightSlice> spotSlices =
      buildSpotlightSlices(edits, m_frameSize, m_duration, m_marks.hiddenIndex());
  for (int s = 0; s < spotSlices.size(); ++s) {
    const auto &slice = spotSlices[s];
    DrawnMark mark = drawn.value(slice.key, m_drawnMarks.value(slice.key));
    if (mark.image.isNull()) {
      mark.image = renderSpotlightSlice(slice, m_frameSize);
      mark.area = QRect(QPoint(0, 0), m_frameSize);
    }
    if (mark.image.isNull())
      continue;
    drawn.insert(slice.key, mark);
    const QString name = QString("spot%1").arg(s);
    keepSpots.insert(name);
    if (m_store)
      m_store->put(name, mark.image);
    list.append(QVariantMap{
        {"index", -1},
        {"start", slice.start},
        {"end", slice.end},
        {"x", 0.0},
        {"y", 0.0},
        {"w", 1.0},
        {"h", 1.0},
        {"source", QString("image://videomarks/%1?%2")
                       .arg(name)
                       .arg(qHash(slice.key), 0, 16)}});
  }
  for (int i = 0; i < edits.size(); ++i) {
    if (i == m_marks.hiddenIndex() || !pointsInVideo(edits[i]))
      continue;
    const QByteArray look = markLook(edits, i, m_frameSize);
    DrawnMark mark = drawn.value(look, m_drawnMarks.value(look));
    if (mark.image.isNull())
      mark.image = renderVideoMark(edits, i, m_frameSize, &mark.area);
    if (mark.image.isNull())
      continue;
    drawn.insert(look, mark);
    const QString name = QString("mark%1").arg(i);
    keepMarks.insert(name);
    if (m_store)
      m_store->put(name, mark.image);
    list.append(QVariantMap{
        {"index", i},
        {"start", edits[i].start},
        {"end", edits[i].end < 0 ? m_duration : edits[i].end},
        {"x", mark.area.x() / width},
        {"y", mark.area.y() / height},
        {"w", mark.area.width() / width},
        {"h", mark.area.height() / height},
        // The same picture keeps the same address, so QML only reloads
        // the marks that changed.
        {"source", QString("image://videomarks/%1?%2")
                       .arg(name)
                       .arg(qHash(look), 0, 16)}});
  }
  if (m_store) {
    m_store->removeExcept("mark", keepMarks);
    m_store->removeExcept("spot", keepSpots);
  }
  m_drawnMarks = drawn;
  m_overlays = list;
  emit overlaysChanged();
}
bool Video::writeOverlays(QStringList &inputs, QVector<VideoOverlay> &overlays) {
  m_overlayDir.reset();
  const auto &edits = m_marks.edits();
  const QVector<SpotlightSlice> spotSlices =
      buildSpotlightSlices(edits, m_frameSize, m_duration, -1);
  for (int s = 0; s < spotSlices.size(); ++s) {
    const QImage image = renderSpotlightSlice(spotSlices[s], m_frameSize);
    if (image.isNull())
      continue;
    if (!m_overlayDir)
      m_overlayDir = std::make_unique<QTemporaryDir>();
    const QString path = m_overlayDir->filePath(QString("spot%1.png").arg(s));
    if (!m_overlayDir->isValid() || !image.save(path, "PNG"))
      return false;
    inputs << "-i" << path;
    overlays.append({int(overlays.size()) + 1, QRect(QPoint(0, 0), m_frameSize),
                     spotSlices[s].start, spotSlices[s].end});
  }
  for (int i = 0; i < edits.size(); ++i) {
    QRect area;
    const QImage image = renderVideoMark(edits, i, m_frameSize, &area);
    if (image.isNull())
      continue;
    if (!m_overlayDir)
      m_overlayDir = std::make_unique<QTemporaryDir>();
    const QString path = m_overlayDir->filePath(QString("mark%1.png").arg(i));
    if (!m_overlayDir->isValid() || !image.save(path, "PNG"))
      return false;
    inputs << "-i" << path;
    overlays.append({int(overlays.size()) + 1, area, edits[i].start, edits[i].end});
  }
  return true;
}
namespace {
QImage renderCameraMask(QSize size, const QString &shape) {
  QImage img(size, QImage::Format_ARGB32_Premultiplied);
  if (img.isNull())
    return {};
  img.fill(Qt::transparent);
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(Qt::NoPen);
  p.setBrush(Qt::white);
  const QRectF r(0, 0, size.width(), size.height());
  if (shape == "circle") {
    p.drawEllipse(r);
  } else if (shape == "squircle") {
    const double rad = std::min(r.width(), r.height()) * 0.28;
    p.drawRoundedRect(r, rad, rad);
  } else if (shape == "rounded") {
    const double rad = std::min(r.width(), r.height()) * 0.14;
    p.drawRoundedRect(r, rad, rad);
  } else {
    p.fillRect(img.rect(), Qt::white);
  }
  return img;
}

QImage renderCameraBorder(QSize size, const QString &shape) {
  QImage img(size, QImage::Format_ARGB32_Premultiplied);
  if (img.isNull())
    return {};
  img.fill(Qt::transparent);
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing);
  const double stroke = std::max(1.5, std::min(size.width(), size.height()) * 0.012);
  const QRectF r(stroke / 2.0, stroke / 2.0, size.width() - stroke,
                 size.height() - stroke);
  p.setBrush(Qt::NoBrush);
  p.setPen(QPen(QColor(255, 255, 255, 140), stroke));
  if (shape == "circle") {
    p.drawEllipse(r);
  } else if (shape == "squircle") {
    const double rad = std::min(r.width(), r.height()) * 0.28;
    p.drawRoundedRect(r, rad, rad);
  } else if (shape == "rounded") {
    const double rad = std::min(r.width(), r.height()) * 0.14;
    p.drawRoundedRect(r, rad, rad);
  }
  return img;
}

struct ZoomSpec {
  double start = 0;
  double end = 0;
  double ramp = 0.35;
  double scale = 1.0;
  double cx = 0.5;
  double cy = 0.5;
};

double smoothstep(double u) {
  u = std::clamp(u, 0.0, 1.0);
  return u * u * (3.0 - 2.0 * u);
}

QVector<ZoomSpec> collectZoomSpecs(const QVector<Frame::Edit> &edits,
                                   const QRectF &crop, double duration) {
  QVector<ZoomSpec> specs;
  const double cw = std::max(1e-6, crop.width());
  const double ch = std::max(1e-6, crop.height());
  for (const Frame::Edit &e : edits) {
    if (e.type != "zoom")
      continue;
    const double end = e.end < 0 ? duration : std::min(duration, e.end);
    if (end - e.start < 0.099)
      continue;
    const QRectF src = QRectF(e.from, e.to).normalized();
    const QRectF visible = src.intersected(crop);
    if (visible.width() <= 1e-6 || visible.height() <= 1e-6)
      continue;
    const double x1 = std::clamp((visible.left() - crop.x()) / cw, 0.0, 1.0);
    const double y1 = std::clamp((visible.top() - crop.y()) / ch, 0.0, 1.0);
    const double x2 = std::clamp((visible.right() - crop.x()) / cw, 0.0, 1.0);
    const double y2 = std::clamp((visible.bottom() - crop.y()) / ch, 0.0, 1.0);
    const double w = std::max(0.05, x2 - x1);
    const double h = std::max(0.05, y2 - y1);
    const double scale = std::clamp(std::min(1.0 / w, 1.0 / h), 1.0, 4.0);
    if (scale <= 1.001)
      continue;
    const double ramp = std::min(0.35, (end - e.start) * 0.3);
    specs.append({e.start, end, ramp, scale,
                  std::clamp((x1 + x2) * 0.5, 0.0, 1.0),
                  std::clamp((y1 + y2) * 0.5, 0.0, 1.0)});
  }
  return specs;
}

QString zoomWeightExpr(const ZoomSpec &z, const QString &tVar) {
  const QString s = QString::number(z.start, 'f', 3);
  const QString e = QString::number(z.end, 'f', 3);
  const QString r = QString::number(std::max(0.02, z.ramp), 'f', 3);
  const QString sPlus = QString::number(z.start + std::max(0.02, z.ramp), 'f', 3);
  const QString eMinus = QString::number(z.end - std::max(0.02, z.ramp), 'f', 3);
  const QString uIn = QString("((%1-%2)/%3)").arg(tVar, s, r);
  const QString uOut = QString("((%1-%2)/%3)").arg(e, tVar, r);
  const QString easeIn = QString("(%1*%1*(3-2*%1))").arg(uIn);
  const QString easeOut = QString("(%1*%1*(3-2*%1))").arg(uOut);
  return QString("if(lt(%1,%2),%3,if(gt(%1,%4),%5,1))")
      .arg(tVar, sPlus, easeIn, eMinus, easeOut);
}

QString buildZoompanFilter(const QVector<ZoomSpec> &specs, QSize outSize,
                           double fps, double startTime) {
  if (specs.isEmpty() || outSize.isEmpty())
    return {};
  // Flatten into disjoint sorted intervals where later specs take priority,
  // then fold as a balanced binary tree so 100 zoom regions stay well within
  // FFmpeg's expression parser nesting limit (depth <= 11 instead of 100).
  QVector<double> cuts;
  cuts.reserve(specs.size() * 2);
  for (const ZoomSpec &z : specs) {
    cuts.append(z.start);
    cuts.append(z.end);
  }
  std::sort(cuts.begin(), cuts.end());
  QVector<double> uniq;
  for (double t : cuts)
    if (uniq.isEmpty() || t - uniq.last() > 1e-4)
      uniq.append(t);
  struct ZoomSeg {
    double start = 0;
    double end = 0;
    int specIndex = -1;
  };
  QVector<ZoomSeg> segs;
  for (int k = 0; k + 1 < uniq.size(); ++k) {
    const double a = uniq[k], b = uniq[k + 1];
    const double mid = (a + b) * 0.5;
    int winner = -1;
    for (int i = 0; i < specs.size(); ++i)
      if (mid >= specs[i].start && mid <= specs[i].end)
        winner = i;
    if (winner < 0)
      continue;
    if (!segs.isEmpty() && segs.last().specIndex == winner &&
        std::abs(segs.last().end - a) < 1e-3) {
      segs.last().end = b;
    } else {
      segs.append({a, b, winner});
    }
  }
  if (segs.isEmpty())
    return {};
  // Normalize input timestamps to playback-relative [0, duration] before
  // zoompan so `it` matches zoom mark timestamps even on nonzero start_time
  // recordings, then restore startTime afterward so later trim/cuts align.
  const QString tVar = QStringLiteral("it");
  auto buildTree = [&](const auto &leafFn, const QString &fallback) -> QString {
    std::function<QString(int, int)> rec = [&](int lo, int hi) -> QString {
      if (lo == hi) {
        const auto &seg = segs[lo];
        return QString("if(between(%1,%2,%3),%4,%5)")
            .arg(tVar, QString::number(seg.start, 'f', 3),
                 QString::number(seg.end, 'f', 3), leafFn(specs[seg.specIndex]),
                 fallback);
      }
      const int mid = (lo + hi) / 2;
      const double split = segs[mid + 1].start;
      return QString("if(lt(%1,%2),%3,%4)")
          .arg(tVar, QString::number(split, 'f', 3), rec(lo, mid),
               rec(mid + 1, hi));
    };
    return rec(0, int(segs.size()) - 1);
  };
  const QString zExpr = buildTree(
      [&](const ZoomSpec &z) {
        return QString("1+(%1-1)*(%2)")
            .arg(QString::number(z.scale, 'f', 4), zoomWeightExpr(z, tVar));
      },
      "1");
  const QString cxExpr = buildTree(
      [](const ZoomSpec &z) { return QString::number(z.cx, 'f', 5); }, "0.5");
  const QString cyExpr = buildTree(
      [](const ZoomSpec &z) { return QString::number(z.cy, 'f', 5); }, "0.5");
  const QString xExpr =
      QString("clip((%1)*iw-iw/zoom/2,0,iw-iw/zoom)").arg(cxExpr);
  const QString yExpr =
      QString("clip((%1)*ih-ih/zoom/2,0,ih-ih/zoom)").arg(cyExpr);
  QString chain =
      QString("setpts=PTS-STARTPTS,fps=%4,zoompan=z='%1':x='%2':y='%3':d=1:fps=%4:s=%5x%6")
          .arg(zExpr, xExpr, yExpr, QString::number(fps, 'f', 3))
          .arg(outSize.width())
          .arg(outSize.height());
  if (startTime > 0.001)
    chain += QString(",setpts=PTS+%1/TB").arg(QString::number(startTime, 'f', 4));
  return chain;
}
} // namespace

QRectF Video::zoomViewportAt(double atSeconds) const {
  const QVector<ZoomSpec> specs =
      collectZoomSpecs(m_marks.edits(), cropBounds(), m_duration);
  if (specs.isEmpty())
    return {0, 0, 1, 1};
  double z = 1.0, cx = 0.5, cy = 0.5;
  for (const ZoomSpec &spec : specs) {
    if (atSeconds < spec.start || atSeconds > spec.end)
      continue;
    double w = 1.0;
    const double r = std::max(0.02, spec.ramp);
    if (atSeconds < spec.start + r)
      w = smoothstep((atSeconds - spec.start) / r);
    else if (atSeconds > spec.end - r)
      w = smoothstep((spec.end - atSeconds) / r);
    z = 1.0 + (spec.scale - 1.0) * w;
    cx = spec.cx;
    cy = spec.cy;
  }
  if (z <= 1.0001)
    return {0, 0, 1, 1};
  const double vw = 1.0 / z;
  const double vh = 1.0 / z;
  const double vx = std::clamp(cx - vw * 0.5, 0.0, 1.0 - vw);
  const double vy = std::clamp(cy - vh * 0.5, 0.0, 1.0 - vh);
  return {vx, vy, vw, vh};
}

int Video::suggestZooms() {
  if (m_busy || m_source.isEmpty() || !m_pointerTrack.valid())
    return 0;
  PointerTelemetry::SuggestFilter filter;
  filter.clipStart = m_editState.value("clipStart", 0.0).toDouble();
  filter.clipEnd = m_editState.value("clipEnd", m_duration).toDouble();
  filter.crop = cropBounds();
  for (const QVariant &v : m_editState.value("cuts").toList()) {
    const QVariantMap m = v.toMap();
    filter.cuts.append({m.value("start").toDouble(), m.value("end").toDouble()});
  }
  for (const Frame::Edit &e : m_marks.edits()) {
    if (e.type == "zoom")
      filter.existingZooms.append(
          {e.start, e.end < 0 ? m_duration : e.end});
  }
  const QVector<Frame::Edit> suggestions =
      PointerTelemetry::suggestZooms(m_pointerTrack, m_duration, filter);
  if (suggestions.isEmpty()) {
    m_status = filter.existingZooms.isEmpty()
                   ? "No steady focus areas found in the recorded pointer path."
                   : "All suggested zoom areas are already on the timeline.";
    emit changed();
    return 0;
  }
  const int added = m_marks.addZoomRegions(suggestions);
  if (added <= 0)
    return 0;
  m_status = added == 1
                 ? "Added 1 suggested zoom region. Edit or press Ctrl+Z to undo."
                 : QString("Added %1 suggested zoom regions. Edit or press Ctrl+Z to undo.")
                       .arg(added);
  emit changed();
  return added;
}

static QString dualAudioMixFilter(double balance, const QString &inDesktop,
                                  const QString &inMic,
                                  const QString &outLabel) {
  const double rawD = balance <= 0.0 ? 1.0 : std::max(0.0, 1.0 - balance);
  const double rawM = balance >= 0.0 ? 1.0 : std::max(0.0, 1.0 + balance);
  // Keep combined gain <= 1.0 so loud simultaneous desktop + mic signals never
  // clip at center balance.
  const double norm = std::max(1.0, rawD + rawM);
  const double dGain = rawD / norm;
  const double mGain = rawM / norm;
  return QString("%1volume=%2[ad_mix];%3volume=%4[am_mix];"
                 "[ad_mix][am_mix]amix=inputs=2:duration=longest:normalize=0%5")
      .arg(inDesktop)
      .arg(dGain, 0, 'f', 3)
      .arg(inMic)
      .arg(mGain, 0, 'f', 3)
      .arg(outLabel);
}

Video::AudioPolicy Video::exportAudioPolicy(bool mute) const {
  if (mute || m_audioTracks == 0)
    return AudioPolicy::Muted;
  // Strictly require exactly 2 tracks for dual-track mix so 3+ track imports
  // never leave unconnected filtergraph outputs.
  if (m_hasDualAudio && m_audioTracks == 2)
    return AudioPolicy::MixToStereo;
  return AudioPolicy::PreserveTracks;
}

void Video::readAudioRoles() {
  m_hasDualAudio = false;
  if (m_audioTracks != 2)
    return;
  const QString path = m_source.toLocalFile() + ".audio.json";
  const QFileInfo info(path);
  if (!info.isFile() || info.isSymLink() || info.size() > 64 * 1024)
    return;
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly))
    return;
  const QJsonObject doc = QJsonDocument::fromJson(f.readAll()).object();
  if (doc.value("version").toInt() != 1)
    return;
  const QJsonArray tracks = doc.value("tracks").toArray();
  m_hasDualAudio = tracks.size() == 2 && tracks[0].toString() == "desktop" &&
                   tracks[1].toString() == "mic";
}

void Video::cancelAudioProxy() {
  m_audioProxyTimer.stop();
  ++m_audioProxyGen;
  if (m_audioProxyProcess) {
    QProcess *proc = m_audioProxyProcess;
    m_audioProxyProcess = nullptr;
    proc->disconnect(this);
    if (proc->state() != QProcess::NotRunning) {
      proc->kill();
      proc->waitForFinished(500);
    }
    proc->deleteLater();
  }
}

void Video::cancelWaveform() {
  ++m_waveformGen;
  if (m_waveformProcess) {
    QProcess *proc = m_waveformProcess;
    m_waveformProcess = nullptr;
    proc->disconnect(this);
    if (proc->state() != QProcess::NotRunning) {
      proc->kill();
      proc->waitForFinished(500);
    }
    proc->deleteLater();
  }
}

void Video::cancelSilenceDetect() {
  ++m_silenceGen;
  m_detectingSilences = false;
  if (m_silenceProcess) {
    QProcess *proc = m_silenceProcess;
    m_silenceProcess = nullptr;
    proc->disconnect(this);
    if (proc->state() != QProcess::NotRunning) {
      proc->kill();
      proc->waitForFinished(500);
    }
    proc->deleteLater();
  }
}

void Video::setVoiceBalance(double balance) {
  if (m_busy || !std::isfinite(balance))
    return;
  balance = std::clamp(balance, -1.0, 1.0);
  if (qFuzzyCompare(m_voiceBalance + 2.0, balance + 2.0))
    return;
  m_voiceBalance = balance;
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  if (m_hasDualAudio) {
    // Invalidate any in-flight proxy immediately so a stale completion during
    // debounce can never overwrite the newer balance.
    cancelAudioProxy();
    scheduleAudioProxy();
    makeWaveform();
  }
  emit changed();
}

void Video::scheduleAudioProxy() {
  m_audioProxyTimer.start();
}

void Video::rebuildAudioProxy() {
  if (!m_hasDualAudio || m_audioTracks != 2 || m_source.isEmpty())
    return;
  cancelAudioProxy();
  const int gen = m_audioProxyGen;
  if (!m_audioProxyDir)
    m_audioProxyDir = std::make_unique<QTemporaryDir>();
  if (!m_audioProxyDir->isValid())
    return;
  // Use a generation-unique path and delete the previous proxy on commit so
  // rapid slider changes never collide with a delayed delete and /tmp stays
  // bounded to at most two files.
  const QString outPath =
      m_audioProxyDir->filePath(QString("preview-mix-%1.mp4").arg(gen));
  QFile::remove(outPath);
  const QString filter =
      dualAudioMixFilter(m_voiceBalance, "[0:a:0]", "[0:a:1]", "[a]");
  auto *proc = new QProcess(this);
  m_audioProxyProcess = proc;
  connect(proc, &QProcess::finished, this,
          [this, proc, gen, outPath](int code,
                                     QProcess::ExitStatus status) {
            if (m_audioProxyProcess == proc)
              m_audioProxyProcess = nullptr;
            proc->deleteLater();
            if (gen != m_audioProxyGen) {
              QFile::remove(outPath);
              return;
            }
            if (status != QProcess::NormalExit || code != 0 ||
                !QFileInfo::exists(outPath)) {
              QFile::remove(outPath);
              m_status = "Could not build the mixed audio preview. Export "
                         "will still apply your voice balance.";
              emit changed();
              return;
            }
            const QString oldFile = m_audioProxyFile;
            m_audioProxyFile = outPath;
            m_audioProxy = QUrl::fromLocalFile(outPath);
            emit changed();
            if (!oldFile.isEmpty() && oldFile != outPath)
              QFile::remove(oldFile);
          });
  connect(proc, &QProcess::errorOccurred, this,
          [this, proc, gen, outPath](QProcess::ProcessError err) {
            if (err != QProcess::FailedToStart)
              return;
            if (m_audioProxyProcess == proc)
              m_audioProxyProcess = nullptr;
            proc->deleteLater();
            QFile::remove(outPath);
            if (gen == m_audioProxyGen) {
              m_status = "Could not start FFmpeg for audio preview.";
              emit changed();
            }
          });
  proc->start("ffmpeg", {"-hide_banner", "-loglevel", "error", "-nostdin", "-y",
                         "-i", m_source.toLocalFile(), "-filter_complex",
                         filter, "-map", "0:v:0", "-map", "[a]", "-c:v", "copy",
                         "-c:a", "aac", "-b:a", "128k", "-movflags",
                         "+faststart", outPath});
  QTimer::singleShot(60000, proc, [proc] {
    if (proc->state() != QProcess::NotRunning)
      proc->kill();
  });
}

void Video::makeWaveform() {
  cancelWaveform();
  const int gen = m_waveformGen;
  m_waveform.clear();
  if (m_audioTracks <= 0 || m_source.isEmpty() || m_duration <= 0.05)
    return;
  constexpr int kBuckets = 160;
  constexpr int kSampleRate = 2000;
  const qint64 expectedSamples =
      std::max<qint64>(1, qint64(std::llround(m_duration * kSampleRate)));
  auto buckets = std::make_shared<QVector<double>>(kBuckets, 0.0);
  auto totalSamples = std::make_shared<qint64>(0);
  auto carry = std::make_shared<QByteArray>();

  auto *proc = new QProcess(this);
  m_waveformProcess = proc;
  connect(proc, &QProcess::readyReadStandardOutput, this,
          [proc, buckets, totalSamples, carry, expectedSamples] {
            carry->append(proc->readAllStandardOutput());
            const qsizetype usable = carry->size() & ~qsizetype(1);
            if (usable <= 0)
              return;
            const auto *samples =
                reinterpret_cast<const int16_t *>(carry->constData());
            const qsizetype count = usable / 2;
            for (qsizetype i = 0; i < count; ++i) {
              const qint64 idx = (*totalSamples)++;
              const int b = int(std::min<qint64>(
                  kBuckets - 1, (idx * kBuckets) / expectedSamples));
              const double v = std::abs(int(samples[i])) / 32768.0;
              if (v > (*buckets)[b])
                (*buckets)[b] = v;
            }
            carry->remove(0, usable);
          });
  connect(proc, &QProcess::finished, this,
          [this, proc, gen, buckets, totalSamples](
              int code, QProcess::ExitStatus status) {
            if (m_waveformProcess == proc)
              m_waveformProcess = nullptr;
            proc->deleteLater();
            if (gen != m_waveformGen || status != QProcess::NormalExit ||
                code != 0 || *totalSamples < 4)
              return;
            double maxPeak = 0.001;
            for (double v : *buckets)
              maxPeak = std::max(maxPeak, v);
            const double scale = maxPeak > 0.05 ? (1.0 / maxPeak) : 1.0;
            QVariantList result;
            result.reserve(buckets->size());
            for (double v : *buckets)
              result.append(std::clamp(v * scale, 0.0, 1.0));
            m_waveform = result;
            emit changed();
          });
  connect(proc, &QProcess::errorOccurred, this,
          [this, proc](QProcess::ProcessError err) {
            if (err != QProcess::FailedToStart)
              return;
            if (m_waveformProcess == proc)
              m_waveformProcess = nullptr;
            proc->deleteLater();
          });
  QStringList args{"-hide_banner", "-loglevel", "error", "-nostdin", "-i",
                   m_source.toLocalFile()};
  if (m_hasDualAudio && m_audioTracks == 2) {
    args << "-filter_complex"
         << dualAudioMixFilter(m_voiceBalance, "[0:a:0]", "[0:a:1]", "[wa]")
         << "-map" << "[wa]";
  } else {
    args << "-map" << "0:a:0";
  }
  args << "-ac" << "1" << "-ar" << QString::number(kSampleRate) << "-f"
       << "s16le" << "pipe:1";
  proc->start("ffmpeg", args);
  QTimer::singleShot(30000, proc, [proc] {
    if (proc->state() != QProcess::NotRunning)
      proc->kill();
  });
}

void Video::detectSilences() {
  if (m_busy || m_source.isEmpty() || m_audioTracks <= 0 || m_detectingSilences)
    return;
  cancelSilenceDetect();
  const int gen = m_silenceGen;
  m_detectingSilences = true;
  emit changed();
  const double dur = m_duration;
  auto stderrBuf = std::make_shared<QByteArray>();
  auto timedOut = std::make_shared<bool>(false);
  auto *proc = new QProcess(this);
  m_silenceProcess = proc;
  connect(proc, &QProcess::readyReadStandardError, this, [proc, stderrBuf] {
    stderrBuf->append(proc->readAllStandardError());
  });
  connect(proc, &QProcess::finished, this,
          [this, proc, gen, dur, stderrBuf, timedOut](
              int code, QProcess::ExitStatus status) {
            if (m_silenceProcess == proc)
              m_silenceProcess = nullptr;
            proc->deleteLater();
            if (gen != m_silenceGen)
              return;
            m_detectingSilences = false;
            if (*timedOut) {
              m_status = "Silence scan timed out on this recording.";
              emit changed();
              return;
            }
            if (status != QProcess::NormalExit || code != 0) {
              m_status = "Could not scan audio for silences.";
              emit changed();
              return;
            }
            // Match ONLY genuine FFmpeg silencedetect filter log lines (both
            // -af `[silencedetect @ 0x...]` and -filter_complex
            // `[Parsed_silencedetect_N @ 0x...]`) so media metadata tags
            // cannot inject fake silence ranges.
            static const QRegularExpression startRe(
                R"(^\[(?:Parsed_)?silencedetect(?:_\d+)?\s+@\s+0x[0-9a-fA-F]+\]\s*silence_start:\s*([+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?))");
            static const QRegularExpression endRe(
                R"(^\[(?:Parsed_)?silencedetect(?:_\d+)?\s+@\s+0x[0-9a-fA-F]+\]\s*silence_end:\s*([+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?))");
            QVariantList cuts;
            double currentStart = -1.0;
            const QString log = QString::fromUtf8(*stderrBuf);
            for (const QString &rawLine : log.split('\n')) {
              const QString line = rawLine.trimmed();
              if (const auto m = startRe.match(line); m.hasMatch()) {
                bool ok = false;
                const double val = m.captured(1).toDouble(&ok);
                if (ok && std::isfinite(val) && val >= 0.0)
                  currentStart = val;
              } else if (const auto m = endRe.match(line);
                         m.hasMatch() && currentStart >= 0.0) {
                bool ok = false;
                const double rawEnd = m.captured(1).toDouble(&ok);
                if (ok && std::isfinite(rawEnd) && rawEnd > currentStart) {
                  // Keep 0.2s padding around speech edges so words are never clipped.
                  const double s = std::clamp(currentStart + 0.20, 0.0, dur);
                  const double e = std::clamp(rawEnd - 0.20, 0.0, dur);
                  if (e - s >= 0.40)
                    cuts.append(QVariantMap{{"start", s}, {"end", e}});
                }
                currentStart = -1.0;
              }
            }
            if (cuts.isEmpty()) {
              m_status = "No long silences found to cut.";
              emit changed();
              return;
            }
            m_status = cuts.size() == 1
                           ? "Suggested 1 silence cut. Press Ctrl+Z to undo."
                           : QString("Suggested %1 silence cuts. Press Ctrl+Z to undo.")
                                 .arg(cuts.size());
            emit changed();
            emit silencesSuggested(cuts);
          });
  connect(proc, &QProcess::errorOccurred, this,
          [this, proc, gen](QProcess::ProcessError err) {
            if (err != QProcess::FailedToStart)
              return;
            if (m_silenceProcess == proc)
              m_silenceProcess = nullptr;
            proc->deleteLater();
            if (gen == m_silenceGen) {
              m_detectingSilences = false;
              m_status = "Could not start FFmpeg to scan for silences.";
              emit changed();
            }
          });
  QStringList args{"-hide_banner", "-nostdin", "-i", m_source.toLocalFile()};
  if (m_hasDualAudio && m_audioTracks == 2) {
    // Scan the mixed audio (not mic-only) so stretches where desktop audio is
    // playing are not falsely treated as silence.
    args << "-filter_complex"
         << (dualAudioMixFilter(m_voiceBalance, "[0:a:0]", "[0:a:1]", "[sa]") +
             ";[sa]silencedetect=n=-35dB:d=1.2[sout]")
         << "-map" << "[sout]";
  } else {
    args << "-map" << "0:a:0" << "-af" << "silencedetect=n=-35dB:d=1.2";
  }
  args << "-f" << "null" << "-";
  proc->start("ffmpeg", args);
  QTimer::singleShot(30000, proc, [proc, timedOut] {
    if (proc->state() != QProcess::NotRunning) {
      *timedOut = true;
      proc->kill();
    }
  });
}

Frame::Options Video::frameOptions() const {
  return {frameActive() ? m_frameStyle : 8, m_framePadding, m_frameAspect};
}

Frame::Layout Video::computeFrameLayout(int maxEdge) const {
  const QSize cropped = outputSize();
  if (cropped.isEmpty())
    return {};
  int effectiveMax = maxEdge;
  if (m_maxOutputHeight > 0) {
    const Frame::Layout unscaled =
        Frame::computeLayout(cropped, frameOptions(), 0, 0, true);
    const QSize full = unscaled.canvasSize;
    if (!full.isEmpty() && full.height() > m_maxOutputHeight) {
      // Compute the bounding max-edge that keeps vertical height <= 1080p
      // (while letting portrait 9:16 stay within 1920x1080).
      const int maxW = std::max(
          2, int(std::floor(double(full.width()) * m_maxOutputHeight /
                            full.height())));
      const int capEdge = std::max(m_maxOutputHeight, maxW);
      effectiveMax =
          effectiveMax > 0 ? std::min(effectiveMax, capEdge) : capEdge;
    }
  }
  return Frame::computeLayout(cropped, frameOptions(), effectiveMax, 0, true);
}

QString Video::backdropIdentity() const {
  if (!frameActive())
    return QStringLiteral("raw");
  if (m_frameStyle == 4)
    return QStringLiteral("adaptive:") +
           (m_adaptiveHue.isValid() ? m_adaptiveHue.name() : QStringLiteral("none"));
  if (m_frameStyle == 6) {
    const QFileInfo info(m_desktopBackdrop.wallpaperPath);
    return QStringLiteral("desktop:") + m_desktopBackdrop.wallpaperPath + ":" +
           QString::number(info.isFile() ? info.lastModified().toMSecsSinceEpoch() : 0) +
           ":" + QString::number(info.isFile() ? info.size() : 0) + ":" +
           m_desktopBackdrop.background.name() + ":" +
           m_desktopBackdrop.accent.name();
  }
  return QString::number(m_frameStyle);
}

QSize Video::framedCanvasSize() const {
  const Frame::Layout layout = computeFrameLayout();
  return layout.canvasSize.isEmpty() ? outputSize() : layout.canvasSize;
}

QRectF Video::framedCardRect() const {
  const Frame::Layout layout = computeFrameLayout();
  if (layout.canvasSize.isEmpty() || layout.raw)
    return {0, 0, 1, 1};
  return {layout.cardRect.x() / layout.canvasSize.width(),
          layout.cardRect.y() / layout.canvasSize.height(),
          layout.cardRect.width() / layout.canvasSize.width(),
          layout.cardRect.height() / layout.canvasSize.height()};
}

void Video::renderFramePreview() {
  if (!m_store)
    return;
  if (!frameActive() || m_frameSize.isEmpty()) {
    if (!m_framePreviewKey.isEmpty()) {
      m_framePreviewKey.clear();
      m_store->put("frame-overlay", {});
      ++m_frameRevision;
    }
    return;
  }
  const Frame::Layout layout = computeFrameLayout(1280);
  const QString key = QString("%1x%2|%3,%4,%5,%6|%7|%8|%9|%10")
                          .arg(layout.canvasSize.width())
                          .arg(layout.canvasSize.height())
                          .arg(layout.cardRect.x(), 0, 'f', 1)
                          .arg(layout.cardRect.y(), 0, 'f', 1)
                          .arg(layout.cardRect.width(), 0, 'f', 1)
                          .arg(layout.cardRect.height(), 0, 'f', 1)
                          .arg(m_frameStyle)
                          .arg(m_frameAspect)
                          .arg(m_framePadding, 0, 'f', 3)
                          .arg(backdropIdentity());
  if (key == m_framePreviewKey)
    return;
  m_framePreviewKey = key;
  const Frame::Assets assets =
      Frame::renderAssets(layout, frameOptions(), m_adaptiveHue, nullptr,
                          &m_desktopBackdrop);
  m_store->put("frame-overlay", assets.overlay);
  ++m_frameRevision;
}

void Video::renderFinishThumbnails() {
  if (!m_store || m_finishSample.isNull())
    return;
  const int gen = ++m_finishThumbGen;
  const QImage base =
      m_finishSample.width() > 220
          ? m_finishSample.scaledToWidth(220, Qt::SmoothTransformation)
          : m_finishSample;
  const QColor hue = m_adaptiveHue;
  const Frame::DesktopBackdrop desktop = m_desktopBackdrop;
  auto *watcher = new QFutureWatcher<QVector<QImage>>(this);
  connect(watcher, &QFutureWatcher<QVector<QImage>>::finished, this,
          [this, watcher, gen] {
            const QVector<QImage> thumbs = watcher->result();
            watcher->deleteLater();
            if (gen != m_finishThumbGen || !m_store)
              return;
            for (int i = 0; i < thumbs.size(); ++i) {
              if (!thumbs[i].isNull())
                m_store->put(QString("vfinish%1").arg(i), thumbs[i]);
            }
            ++m_finishThumbRevision;
            emit changed();
          });
  m_finishThumbFuture = QtConcurrent::run([base, hue, desktop] {
    Frame::Prepared prepared = Frame::prepare(base, QMargins{}, false);
    if (hue.isValid()) {
      prepared.adaptiveHue = hue;
      prepared.hasAdaptiveHue = true;
    }
    prepared.desktop = desktop;
    Frame::ShadowCache sharedShadow;
    QVector<QImage> out;
    out.reserve(8);
    for (int i = 0; i < 8; ++i) {
      Frame::Options opts;
      opts.style = i;
      opts.padding = 0.12;
      opts.aspect = 0;
      out.append(Frame::compose(prepared, opts, 220, 0, &sharedShadow));
    }
    return out;
  });
  watcher->setFuture(m_finishThumbFuture);
}

void Video::refreshDesktopBackdrop() {
  m_desktopBackdrop = Frame::desktopBackdrop();
  if (!m_finishSample.isNull())
    renderFinishThumbnails();
  if (frameActive() && m_frameStyle == 6) {
    renderFramePreview();
    emit changed();
  }
}

void Video::setFrameEnabled(bool enabled) {
  if (m_busy || m_frameEnabled == enabled)
    return;
  m_frameEnabled = enabled;
  if (enabled && m_frameStyle == 8)
    m_frameStyle = 2;
  renderFramePreview();
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  emit changed();
}

void Video::setFrameStyle(int style) {
  if (m_busy)
    return;
  style = std::clamp(style, 0, 8);
  const bool nextEnabled = style != 8;
  if (m_frameStyle == style && m_frameEnabled == nextEnabled)
    return;
  m_frameStyle = style;
  m_frameEnabled = nextEnabled;
  if (nextEnabled)
    QSettings().setValue("video/frameStyle", style);
  renderFramePreview();
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  emit changed();
}

void Video::setFrameAspect(int aspect) {
  if (m_busy)
    return;
  aspect = std::clamp(aspect, 0, 4);
  if (m_frameAspect == aspect)
    return;
  m_frameAspect = aspect;
  QSettings().setValue("video/frameAspect", aspect);
  renderFramePreview();
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  emit changed();
}

void Video::setFramePadding(double padding) {
  if (m_busy || !std::isfinite(padding))
    return;
  padding = std::clamp(padding, 0.02, 0.22);
  if (qFuzzyCompare(m_framePadding + 1.0, padding + 1.0))
    return;
  m_framePadding = padding;
  QSettings().setValue("video/framePadding", padding);
  renderFramePreview();
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  emit changed();
}

void Video::setMaxOutputHeight(int height) {
  if (m_busy)
    return;
  const int next = height == 1080 ? 1080 : 0;
  if (m_maxOutputHeight == next)
    return;
  m_maxOutputHeight = next;
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  emit changed();
}

void Video::setTargetSizeMb(int mb) {
  if (m_busy)
    return;
  const int next = (mb == 10 || mb == 25) ? mb : 0;
  if (m_targetSizeMb == next)
    return;
  m_targetSizeMb = next;
  if (!m_source.isEmpty()) {
    m_draftDeleted = false;
    m_draftTimer.start();
  }
  emit changed();
}

bool Video::hasOmacut() const {
  return !QStandardPaths::findExecutable("omacut").isEmpty();
}

bool Video::openInOmacut() {
  const QString currentSig = m_editState.value("signature").toString();
  const bool exportCurrent = !m_saved.isEmpty() && !m_savedSignature.isEmpty() &&
                             m_savedSignature == currentSig &&
                             QFileInfo::exists(m_saved);
  const QString target = exportCurrent ? m_saved : m_source.toLocalFile();
  if (target.isEmpty() || !hasOmacut()) {
    m_status = "Omacut is not installed or no video is open.";
    emit changed();
    return false;
  }
  if (!QProcess::startDetached("omacut", {target})) {
    m_status = "Could not launch Omacut.";
    emit changed();
    return false;
  }
  return true;
}

void Video::grabFrame(double atSeconds) {
  if (m_busy || m_source.isEmpty())
    return;
  const double clamped = std::clamp(atSeconds, 0.0, std::max(0.0, m_duration));
  const QString file = m_source.toLocalFile();
  const QVector<Frame::Edit> allEdits = m_marks.edits();
  const double dur = m_duration;
  const double startTime = m_videoStartTime;
  const int sourceGen = m_sourceGeneration;
  const QString baseName = QFileInfo(file).completeBaseName();
  auto *watcher = new QFutureWatcher<QImage>(this);
  connect(watcher, &QFutureWatcher<QImage>::finished, this,
          [this, watcher, baseName, sourceGen] {
            const QImage img = watcher->result();
            watcher->deleteLater();
            if (sourceGen != m_sourceGeneration)
              return;
            if (img.isNull()) {
              m_status = "Could not grab a screenshot of this frame.";
              emit changed();
              return;
            }
            emit frameGrabbed(img, baseName + " frame");
          });
  watcher->setFuture(QtConcurrent::run([file, clamped, allEdits, dur, startTime] {
    auto decodeAt = [&](const QStringList &seekArgs, double &ptsOut) -> QImage {
      QProcess ffmpeg;
      QStringList args{"-hide_banner", "-loglevel", "info", "-nostdin", "-copyts"};
      args << seekArgs << "-i" << file << "-vf" << "showinfo"
           << "-frames:v" << "1" << "-f" << "image2pipe" << "-vcodec" << "png"
           << "-";
      ffmpeg.start("ffmpeg", args);
      if (!ffmpeg.waitForFinished(10000) ||
          ffmpeg.exitStatus() != QProcess::NormalExit ||
          ffmpeg.exitCode() != 0) {
        ffmpeg.kill();
        ffmpeg.waitForFinished();
        return {};
      }
      QImage img;
      if (!img.loadFromData(ffmpeg.readAllStandardOutput(), "PNG"))
        return {};
      static const QRegularExpression ptsRe(R"(pts_time:([+-]?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?))");
      const QString err = QString::fromUtf8(ffmpeg.readAllStandardError());
      const auto match = ptsRe.match(err);
      if (match.hasMatch()) {
        bool ok = false;
        const double pts = match.captured(1).toDouble(&ok);
        if (ok && std::isfinite(pts))
          ptsOut = std::max(0.0, pts - startTime);
      }
      return img;
    };
    double actualTime = clamped;
    QImage frame =
        decodeAt({"-ss", QString::number(clamped, 'f', 3)}, actualTime);
    if (frame.isNull()) {
      // Near or at the exact end of the clip, fall back to the final decodable frame.
      actualTime = dur;
      frame = decodeAt({"-sseof", "-0.15"}, actualTime);
    }
    if (frame.isNull())
      return QImage{};
    // Assign step numbers before filtering by visibility, then apply covers
    // (blur/redact) BEFORE spotlights and pointing marks to match video export.
    QVector<Frame::Edit> covers;
    QVector<Frame::Edit> foreground;
    int stepCounter = 0;
    for (Frame::Edit e : allEdits) {
      if (e.type == "crop" || e.type == "zoom")
        continue;
      if (e.type == "step")
        e.number = ++stepCounter;
      const double end = e.end < 0 ? dur : e.end;
      const bool visible =
          actualTime >= e.start && (actualTime < end || end >= dur);
      if (!visible)
        continue;
      if (hidesVideo(e))
        covers.append(e);
      else
        foreground.append(e);
    }
    QImage out = frame;
    if (!covers.isEmpty())
      out = Frame::applyEdits(out, covers, false);
    if (!out.isNull() && !foreground.isEmpty())
      out = Frame::applyEdits(out, foreground, false);
    if (out.isNull())
      return QImage{};
    const QRect crop =
        MarkConstraints::videoCropPixels(out.size(), Frame::cropBounds(allEdits));
    return (!crop.isEmpty() && crop != out.rect()) ? out.copy(crop) : out;
  }));
}

void Video::exportClip(double start, double end, bool mute) {
  exportEdited(start, end, mute, {});
}
void Video::exportEdited(double start, double end, bool mute,
                         const QVariantList &removedRanges) {
  exportEditedAs(start, end, mute, removedRanges, false, 1.0);
}
void Video::exportGif(double start, double end,
                      const QVariantList &removedRanges) {
  exportEditedAs(start, end, true, removedRanges, true, 1.0);
}
void Video::exportEditedAs(double start, double end, bool mute,
                           const QVariantList &removedRanges, bool gif,
                           double bitrateScale) {
  if (m_busy || m_source.isEmpty())
    return;
  if (!std::isfinite(start) || !std::isfinite(end) || start < 0 ||
      end > m_duration + 0.05 || end - start < 0.1) {
    m_status = "Choose a clip at least a tenth of a second long.";
    emit changed();
    emit exportFailed();
    return;
  }
  QVector<QPair<double, double>> cuts;
  for (const auto &value : removedRanges) {
    const auto range = value.toMap();
    bool startOk = false, endOk = false;
    const double first = range.value("start").toDouble(&startOk);
    const double last = range.value("end").toDouble(&endOk);
    if (!startOk || !endOk || !std::isfinite(first) || !std::isfinite(last) ||
        first < 0 || last > m_duration + 0.05 || last - first + 0.000001 < 0.1) {
      m_status = "A removed section has invalid times.";
      emit changed();
      emit exportFailed();
      return;
    }
    if (last > start && first < end)
      cuts.append({std::max(first, start), std::min(last, end)});
  }
  std::sort(cuts.begin(), cuts.end(), [](const auto &a, const auto &b) {
    return a.first < b.first;
  });
  QVector<QPair<double, double>> kept;
  double cursor = start;
  for (const auto &cut : cuts) {
    if (cut.first > cursor + 0.001)
      kept.append({cursor, cut.first});
    cursor = std::max(cursor, cut.second);
  }
  if (end > cursor + 0.001)
    kept.append({cursor, end});
  double outputDuration = 0;
  for (const auto &range : kept)
    outputDuration += range.second - range.first;
  if (outputDuration + 0.000001 < 0.1) {
    m_status = "Keep at least a tenth of a second after removing sections.";
    emit changed();
    emit exportFailed();
    return;
  }
  if (gif && outputDuration > 30.000001) {
    m_status = "Keep GIFs to 30 seconds or less. Trim the ends or remove a "
               "part of the clip.";
    emit changed();
    emit exportFailed();
    return;
  }
  if (kept.size() == 1) {
    start = kept.first().first;
    end = kept.first().second;
  }
  if (!QDir().mkpath(m_directory)) {
    m_status = "Could not create the save folder.";
    emit changed();
    emit exportFailed();
    return;
  }
  // Arrows, boxes, labels and steps go in as pictures, one input each after
  // the recording.
  QStringList overlayInputs;
  QVector<VideoOverlay> overlays;
  if (!writeOverlays(overlayInputs, overlays)) {
    m_status = "Could not prepare the marks for the video. Check the free space "
               "in the temporary folder.";
    emit changed();
    emit exportFailed();
    return;
  }
  // Name the clip after its recording, so the two sit together.
  const QString base = QFileInfo(m_source.toLocalFile()).completeBaseName();
  const QString extension = gif ? ".gif" : ".mp4";
  m_final = m_directory + "/" + base + "-edited" + extension;
  for (int n = 2; QFileInfo::exists(m_final); ++n)
    m_final =
        m_directory + QString("/%1-edited-%2").arg(base).arg(n) + extension;
  m_temporary = m_directory + "/." + QFileInfo(m_final).completeBaseName() +
                "-" + QUuid::createUuid().toString(QUuid::Id128).left(6) +
                ".part" + extension;
  m_gifExport = gif;
  m_exportDuration = outputDuration;
  m_muteExport = mute;
  m_exportStart = start;
  m_exportEnd = end;
  m_exportRemovedRanges = removedRanges;
  m_exportBitrateScale = bitrateScale;
  m_cancelled = false;
  m_progress = 0;
  m_error.clear();
  m_progressBuffer.clear();
  m_busy = true;
  m_exporting = true;
  if (!gif) {
    m_saved.clear();
    m_savedSummary.clear();
  }
  m_status = gif ? "Exporting a looping GIF…" : "Exporting a clean MP4…";
  // Marks are drawn on the source before any trim or cut, so their times are
  // always times in the recording.
  const QVector<Frame::Edit> marks = m_marks.edits();
  const bool marked =
      !videoMarkFilters(marks, m_frameSize, 0, "[0:v:0]", "[marked]", overlays)
           .isEmpty();
  // A clip beginning at the first frame can be shortened at the end without
  // re-encoding. Start trims, middle cuts, framing, caps and marks need new frames.
  const bool cameraVisible =
      !m_cameraSource.isEmpty() && m_cameraLayout.value("visible").toBool();
  const bool framed = frameActive();
  const Frame::Layout layout = computeFrameLayout();
  const bool resized = !framed && !layout.canvasSize.isEmpty() &&
                       layout.canvasSize != outputSize();
  const bool sizeTargeted = !gif && m_targetSizeMb > 0;
  const QVector<ZoomSpec> zoomSpecs =
      collectZoomSpecs(marks, cropBounds(), m_duration);
  const bool zoomed = !zoomSpecs.isEmpty();
  const AudioPolicy audioPolicy = exportAudioPolicy(mute);
  m_exportExpectedAudio =
      audioPolicy == AudioPolicy::Muted
          ? 0
          : (audioPolicy == AudioPolicy::MixToStereo ? 1 : m_audioTracks);
  if (sizeTargeted) {
    const double limitBytes = double(m_targetSizeMb) * 1024.0 * 1024.0;
    const double minBps = 150000.0 + double(m_exportExpectedAudio) * 96000.0;
    const double minBytes =
        (minBps / 8.0) * std::max(0.25, m_exportDuration) * 1.03;
    if (minBytes > limitBytes) {
      m_busy = false;
      m_exporting = false;
      m_status = QString("This clip (%1 s) is too long to fit under %2 MB. "
                         "Trim it shorter or pick a larger target.")
                     .arg(m_exportDuration, 0, 'f', 1)
                     .arg(m_targetSizeMb);
      emit changed();
      emit exportFailed();
      return;
    }
  }
  const bool mixAudio = audioPolicy == AudioPolicy::MixToStereo;
  const bool videoComposed =
      m_marks.hasCrop() || cameraVisible || framed || resized || zoomed;
  const bool composed = videoComposed || mixAudio;
  const bool streamCopyVideo = !gif && !marked && !videoComposed &&
                               !sizeTargeted && kept.size() == 1 &&
                               m_copyCompatible && start <= 0.001;
  if (streamCopyVideo)
    m_status = mixAudio
                   ? "Copying video and mixing audio tracks…"
                   : "Saving the original quality without re-encoding…";
  emit changed();
  if (streamCopyVideo) {
    QStringList args{"-hide_banner", "-loglevel", "error", "-nostdin", "-n",
                     "-i", m_source.toLocalFile()};
    if (end < m_duration - 0.001)
      args << "-t" << QString::number(m_exportDuration, 'f', 3);
    if (mixAudio && m_audioTracks == 2) {
      args << "-filter_complex"
           << dualAudioMixFilter(m_voiceBalance, "[0:a:0]", "[0:a:1]", "[amix]")
           << "-map" << "0:v:0" << "-map" << "[amix]" << "-c:v" << "copy"
           << "-c:a" << "aac" << "-b:a" << "192k";
    } else {
      args << "-map" << "0:v:0";
      if (!mute)
        args << "-map" << "0:a?";
      args << "-c" << "copy";
    }
    args << "-map_metadata" << "-1" << "-movflags" << "+faststart"
         << "-progress" << "pipe:1" << m_temporary;
    m_encoder.start("ffmpeg", args);
    return;
  }

  auto appendVideoEncodeArgs = [&](QStringList &args, bool hasAudio) {
    if (gif) {
      args << "-c:v" << "gif" << "-loop" << "0";
      return;
    }
    args << "-c:v" << "libx264" << "-preset" << "veryfast";
    if (sizeTargeted) {
      const double targetBytes =
          double(m_targetSizeMb) * 1024.0 * 1024.0 * 0.88 * bitrateScale;
      const double audioBps =
          (hasAudio && !mute) ? double(m_exportExpectedAudio) * 96000.0 : 0.0;
      const double totalBps =
          (targetBytes * 8.0) / std::max(0.25, m_exportDuration);
      const int videoKbps =
          std::clamp(int((totalBps - audioBps) / 1000.0), 150, 25000);
      const int maxKbps = std::max(videoKbps + 64, int(videoKbps * 1.35));
      args << "-b:v" << QString("%1k").arg(videoKbps) << "-maxrate"
           << QString("%1k").arg(maxKbps) << "-bufsize"
           << QString("%1k").arg(videoKbps * 2);
    } else {
      args << "-crf" << "16";
    }
    args << "-pix_fmt" << "yuv420p" << "-movflags" << "+faststart";
  };

  if (gif || kept.size() > 1 || composed) {
    QStringList extraInputs;
    int nextInput = 1 + (marked ? int(overlays.size()) : 0);

    // Prepare static PNG assets (frame overlay, webcam mask/border) if needed.
    int frameOverlayInput = -1;
    if (framed) {
      if (!m_overlayDir)
        m_overlayDir = std::make_unique<QTemporaryDir>();
      const Frame::Assets assets =
          Frame::renderAssets(layout, frameOptions(), m_adaptiveHue, nullptr,
                              &m_desktopBackdrop);
      const QString framePath = m_overlayDir->filePath("frame-overlay.png");
      if (!m_overlayDir->isValid() || assets.overlay.isNull() ||
          !assets.overlay.save(framePath, "PNG")) {
        m_busy = false;
        m_status = "Could not prepare the video frame overlay.";
        emit changed();
        emit exportFailed();
        return;
      }
      frameOverlayInput = nextInput++;
      extraInputs << "-i" << framePath;
    }

    int cameraInput = -1, cameraMaskInput = -1, cameraBorderInput = -1;
    QString cameraShape = m_cameraLayout.value("shape", "rect").toString();
    const bool cameraMirror = m_cameraLayout.value("mirror", false).toBool();
    const QSize canvasSize = framedCanvasSize();
    int camW = 0, camH = 0, camX = 0, camY = 0;
    if (cameraVisible) {
      cameraInput = nextInput++;
      extraInputs << "-i" << m_cameraSource.toLocalFile();
      const QRectF bounds = cameraBounds();
      camW = std::max(2, qRound(bounds.width() * canvasSize.width()) / 2 * 2);
      camH = std::max(2, qRound(bounds.height() * canvasSize.height()) / 2 * 2);
      camX = std::clamp(qRound(bounds.x() * canvasSize.width()), 0,
                        std::max(0, canvasSize.width() - camW));
      camY = std::clamp(qRound(bounds.y() * canvasSize.height()), 0,
                        std::max(0, canvasSize.height() - camH));
      if (cameraShape != "rect") {
        if (!m_overlayDir)
          m_overlayDir = std::make_unique<QTemporaryDir>();
        const QImage maskImg = renderCameraMask({camW, camH}, cameraShape);
        const QImage borderImg = renderCameraBorder({camW, camH}, cameraShape);
        const QString maskPath = m_overlayDir->filePath("camera-mask.png");
        const QString borderPath = m_overlayDir->filePath("camera-border.png");
        if (m_overlayDir->isValid() && !maskImg.isNull() &&
            maskImg.save(maskPath, "PNG") && !borderImg.isNull() &&
            borderImg.save(borderPath, "PNG")) {
          cameraMaskInput = nextInput++;
          extraInputs << "-i" << maskPath;
          cameraBorderInput = nextInput++;
          extraInputs << "-i" << borderPath;
        } else {
          // Never silently drop a requested circular/squircle camera mask and
          // expose unmasked surroundings.
          m_busy = false;
          m_exporting = false;
          m_status = "Could not prepare the shaped camera mask. Export stopped.";
          emit changed();
          emit exportFailed();
          return;
        }
      }
    }

    QStringList filters = videoMarkFilters(marks, m_frameSize, 0, "[0:v:0]",
                                           "[marked]", overlays);
    QString base = marked ? "[marked]" : "[0:v:0]";
    if (m_marks.hasCrop()) {
      const QRect crop = cropPixels();
      filters << QString("%1crop=%2:%3:%4:%5[cropped]")
                     .arg(base)
                     .arg(crop.width())
                     .arg(crop.height())
                     .arg(crop.x())
                     .arg(crop.y());
      base = "[cropped]";
    }
    if (zoomed) {
      const QSize zoomOut =
          framed ? QSize(std::max(2, std::min(canvasSize.width(),
                                              qRound(layout.cardRect.width()))),
                         std::max(2, std::min(canvasSize.height(),
                                              qRound(layout.cardRect.height()))))
                 : (resized ? canvasSize : outputSize());
      filters << QString("%1%2[zoomed]")
                     .arg(base, buildZoompanFilter(zoomSpecs, zoomOut,
                                                   m_frameRate,
                                                   m_videoStartTime));
      base = "[zoomed]";
    }
    if (framed && frameOverlayInput >= 0) {
      const int cardW =
          std::max(2, std::min(canvasSize.width(), qRound(layout.cardRect.width())));
      const int cardH =
          std::max(2, std::min(canvasSize.height(), qRound(layout.cardRect.height())));
      const int cardX =
          std::clamp(qRound(layout.cardRect.x()), 0, canvasSize.width() - cardW);
      const int cardY =
          std::clamp(qRound(layout.cardRect.y()), 0, canvasSize.height() - cardH);
      filters << QString("%1scale=%2:%3:flags=lanczos,"
                         "pad=%4:%5:%6:%7:color=black[padded]")
                     .arg(base)
                     .arg(cardW)
                     .arg(cardH)
                     .arg(canvasSize.width())
                     .arg(canvasSize.height())
                     .arg(cardX)
                     .arg(cardY);
      filters << QString("[padded][%1:v]overlay=0:0:eof_action=repeat:"
                         "repeatlast=1[framed]")
                     .arg(frameOverlayInput);
      base = "[framed]";
    } else if (resized && !zoomed) {
      filters << QString("%1scale=%2:%3:flags=lanczos[scaled]")
                     .arg(base)
                     .arg(canvasSize.width())
                     .arg(canvasSize.height());
      base = "[scaled]";
    }
    if (cameraVisible && cameraInput >= 0) {
      QStringList camChain;
      if (cameraShape == "circle" || cameraShape == "squircle")
        camChain << "crop='min(iw,ih)':'min(iw,ih)':'(iw-min(iw,ih))/2':'(ih-min(iw,ih))/2'";
      if (cameraMirror)
        camChain << "hflip";
      camChain << QString("scale=%1:%2:flags=lanczos").arg(camW).arg(camH)
               << "format=rgba";
      filters << QString("[%1:v]%2[webcam_raw]")
                     .arg(cameraInput)
                     .arg(camChain.join(','));
      QString camLabel = "[webcam_raw]";
      if (cameraMaskInput >= 0) {
        // Extract the mask PNG's alpha channel so antialiased edges survive
        // alphamerge instead of being treated as opaque white luma.
        filters << QString("[%1:v]format=rgba,alphaextract[cam_mask]")
                       .arg(cameraMaskInput)
                << QString("[webcam_raw][cam_mask]alphamerge[webcam_shaped]");
        camLabel = "[webcam_shaped]";
      }
      filters << QString("%1%2overlay=%3:%4:eof_action=pass:repeatlast=0[with_cam]")
                     .arg(base, camLabel)
                     .arg(camX)
                     .arg(camY);
      base = "[with_cam]";
      if (cameraBorderInput >= 0) {
        filters << QString("%1[%2:v]overlay=%3:%4:eof_action=repeat:"
                           "repeatlast=1:enable='lt(t,%5)'[composed]")
                       .arg(base)
                       .arg(cameraBorderInput)
                       .arg(camX)
                       .arg(camY)
                       .arg(seconds(m_cameraDuration));
        base = "[composed]";
      }
    }
    QString videoInputs;
    if (kept.size() > 1) {
      QString copies;
      for (int i = 0; i < kept.size(); ++i)
        copies += QString("[part%1]").arg(i);
      filters << QString("%1split=%2%3").arg(base).arg(kept.size()).arg(copies);
    }
    for (int i = 0; i < kept.size(); ++i) {
      const auto &range = kept[i];
      const QString times = QString("start=%1:end=%2")
                                .arg(range.first, 0, 'f', 3)
                                .arg(range.second, 0, 'f', 3);
      filters << QString(
                     "%1trim=%2,setpts=PTS-STARTPTS,"
                     "scale=trunc(iw/2)*2:trunc(ih/2)*2,format=yuv420p[v%3]")
                     .arg(kept.size() > 1 ? QString("[part%1]").arg(i) : base)
                     .arg(times)
                     .arg(i);
      videoInputs += QString("[v%1]").arg(i);
      if (!mute) {
        const QString segStart = QString::number(range.first, 'f', 3);
        const QString segDur =
            QString::number(std::max(0.05, range.second - range.first), 'f', 3);
        for (int track = 0; track < m_audioTracks; ++track)
          // Preserve segment-relative leading delay (aresample inserts leading
          // silence for delayed streams) and pad tails to exact segment length
          // so speech never shifts across cuts.
          filters << QString("[0:a:%1]atrim=%2,asetpts=PTS-%3/TB,"
                             "aresample=async=1:first_pts=0,"
                             "apad=whole_dur=%4,atrim=0:%4,"
                             "asetpts=PTS-STARTPTS[a%1_%5]")
                         .arg(track)
                         .arg(times, segStart, segDur)
                         .arg(i);
      }
    }
    filters << QString("%1concat=n=%2:v=1:a=0[v]")
                   .arg(videoInputs).arg(kept.size());
    if (!mute) {
      for (int track = 0; track < m_audioTracks; ++track) {
        QString inputs;
        for (int i = 0; i < kept.size(); ++i)
          inputs += QString("[a%1_%2]").arg(track).arg(i);
        filters << QString("%1concat=n=%2:v=0:a=1[a%3]")
                       .arg(inputs).arg(kept.size()).arg(track);
      }
      if (mixAudio && m_audioTracks == 2) {
        filters << dualAudioMixFilter(m_voiceBalance, "[a0]", "[a1]", "[amixed]");
      }
    }
    if (gif) {
      // A fresh palette per frame keeps encoding streaming, rather than
      // retaining the whole clip while a global palette is generated.
      filters << "[v]fps=15,scale=w='min(720,iw)':h='min(720,ih)':"
                 "force_original_aspect_ratio=decrease:flags=lanczos,"
                 "split[gifframes][gifcolors]"
              << "[gifcolors]palettegen=stats_mode=single[palette]"
              << "[gifframes][palette]paletteuse=new=1:dither=bayer:bayer_"
                 "scale=3[gif]";
    }
    QStringList args{"-hide_banner", "-loglevel", "error", "-nostdin", "-n",
                     "-i", m_source.toLocalFile()};
    if (marked)
      args << overlayInputs;
    args << extraInputs;
    args << "-filter_complex" << filters.join(';') << "-map"
         << (gif ? "[gif]" : "[v]");
    if (mute)
      args << "-an";
    else if (mixAudio && m_audioTracks >= 2) {
      args << "-map" << "[amixed]" << "-c:a" << "aac" << "-b:a"
           << (sizeTargeted ? "96k" : "192k");
    } else {
      for (int track = 0; track < m_audioTracks; ++track)
        args << "-map" << QString("[a%1]").arg(track);
      if (m_audioTracks)
        args << "-c:a" << "aac" << "-b:a"
             << (sizeTargeted ? "96k" : "192k");
    }
    appendVideoEncodeArgs(args, m_audioTracks > 0);
    args << "-map_metadata" << "-1" << "-progress" << "pipe:1" << m_temporary;
    m_encoder.start("ffmpeg", args);
    return;
  }
  QStringList args{"-hide_banner",
                   "-loglevel",
                   "error",
                   "-nostdin",
                   "-n",
                   "-ss",
                   QString::number(start, 'f', 3),
                   "-i",
                   m_source.toLocalFile()};
  // Seeking the input makes its first frame time zero, so the marks move
  // back by the same amount.
  QStringList markFilters = videoMarkFilters(marks, m_frameSize, start,
                                             "[0:v:0]", "[marked]", overlays);
  // The pictures come after the recording and its seek, and before -t, which
  // limits the output to the clip.
  if (!markFilters.isEmpty())
    args << overlayInputs;
  args << "-t" << QString::number(m_exportDuration, 'f', 3);
  if (markFilters.isEmpty()) {
    args << "-map" << "0:v:0";
  } else {
    markFilters << "[marked]scale=trunc(iw/2)*2:trunc(ih/2)*2[v]";
    args << "-filter_complex" << markFilters.join(';') << "-map" << "[v]";
  }
  if (mute)
    args << "-an";
  else
    args << "-map" << "0:a?" << "-c:a" << "aac" << "-b:a"
         << (sizeTargeted ? "96k" : "192k");
  if (markFilters.isEmpty())
    args << "-vf" << "scale=trunc(iw/2)*2:trunc(ih/2)*2";
  appendVideoEncodeArgs(args, m_audioTracks > 0);
  args << "-map_metadata" << "-1" << "-progress" << "pipe:1" << m_temporary;
  m_encoder.start("ffmpeg", args);
}
void Video::cancel() {
  if (m_busy && m_exporting)
    m_cancelled = true;
  if (m_arecCancel)
    m_arecCancel->store(true);
  if (m_encoder.state() != QProcess::NotRunning) {
    m_encoder.kill();
  }
}
void Video::keepOriginal() {
  if (m_busy || !m_source.isLocalFile() ||
      !QFileInfo::exists(m_source.toLocalFile()))
    return;
  m_saved = m_source.toLocalFile();
  m_status = "Recording saved as " + QFileInfo(m_saved).fileName() + ".";
  emit changed();
  emit originalAccepted(m_source);
}
QString Video::savedName() const {
  return m_saved.isEmpty() ? QString() : QFileInfo(m_saved).fileName();
}
bool Video::copyFile(bool original) {
  const QString path =
      original || m_saved.isEmpty() ? m_source.toLocalFile() : m_saved;
  return copyPath(path);
}
bool Video::copyGif() { return copyPath(m_gifSaved); }

bool Video::canTranscribeAudio() const {
  if (!m_localStt.available || m_audioTracks <= 0)
    return false;
  if (m_hasDualAudio && m_voiceBalance <= -0.99)
    return false;
  return true;
}

QString Video::transcribeAudioLabel() const {
  if (!m_localStt.available)
    return {};
  const QString kind = m_hasDualAudio ? QString("voice") : QString("audio");
  return QString("Transcribe %1 locally (%2)").arg(kind, m_localStt.backend);
}

void Video::refreshLocalStt() {
  const auto detected = ArecExport::detectLocalStt();
  if (detected.available != m_localStt.available ||
      detected.backend != m_localStt.backend ||
      detected.executable != m_localStt.executable ||
      detected.modelPath != m_localStt.modelPath ||
      detected.vadModelPath != m_localStt.vadModelPath) {
    m_localStt = detected;
    emit changed();
  }
}

void Video::checkArecExists() {
  if (!m_arecPath.isEmpty() && !QFileInfo::exists(m_arecPath)) {
    m_arecPath.clear();
    m_arecDir.clear();
    m_arecSummary.clear();
    m_arecTranscriptStatus.clear();
    m_arecSecretCount = 0;
    m_arecTotalSecrets = 0;
    m_arecSecretHits.clear();
    m_arecOcrComplete = false;
    m_arecAutoCopied = false;
    emit changed();
  }
}

void Video::cancelClipboardProcess() {
  if (!m_clipboardProcess)
    return;
  QProcess *proc = m_clipboardProcess;
  m_clipboardProcess = nullptr;
  proc->disconnect(this);
  if (proc->state() != QProcess::NotRunning) {
    proc->kill();
    proc->waitForFinished(500);
  }
  proc->deleteLater();
}

void Video::exportArec(double start, double end, bool mute,
                       const QVariantList &removedRanges,
                       bool includeTranscript, const QString &signature) {
  if (m_busy || m_source.isEmpty())
    return;
  refreshLocalStt();
  if (!std::isfinite(start) || !std::isfinite(end) || start < 0 ||
      end > m_duration + 0.05 || end - start < 0.1) {
    m_status = "Choose a clip at least a tenth of a second long.";
    emit changed();
    emit exportFailed();
    return;
  }
  QVector<QPair<double, double>> cuts;
  for (const auto &value : removedRanges) {
    const auto range = value.toMap();
    bool startOk = false, endOk = false;
    const double first = range.value("start").toDouble(&startOk);
    const double last = range.value("end").toDouble(&endOk);
    if (!startOk || !endOk || !std::isfinite(first) || !std::isfinite(last) ||
        first < 0 || last > m_duration + 0.05 || last - first + 0.000001 < 0.1) {
      m_status = "A removed section has invalid times.";
      emit changed();
      emit exportFailed();
      return;
    }
    if (last > start && first < end)
      cuts.append({std::max(first, start), std::min(last, end)});
  }
  std::sort(cuts.begin(), cuts.end(),
            [](const auto &a, const auto &b) { return a.first < b.first; });
  QVector<QPair<double, double>> kept;
  double cursor = start;
  for (const auto &cut : cuts) {
    if (cut.first > cursor + 0.001)
      kept.append({cursor, cut.first});
    cursor = std::max(cursor, cut.second);
  }
  if (end > cursor + 0.001)
    kept.append({cursor, end});
  double outputDuration = 0;
  for (const auto &range : kept)
    outputDuration += range.second - range.first;
  if (outputDuration + 0.000001 < 0.1) {
    m_status = "Keep at least a tenth of a second after removing sections.";
    emit changed();
    emit exportFailed();
    return;
  }

  ArecExport::Request req;
  req.sourcePath = m_source.toLocalFile();
  req.title = QFileInfo(req.sourcePath).completeBaseName();
  req.outputDirectory = m_directory;
  req.duration = m_duration;
  req.timelineOrigin = m_formatStartTime;
  req.videoStreamIndex = m_videoStreamIndex;
  req.frameSize = m_frameSize;
  req.keptRanges = kept;
  req.edits = m_marks.edits();
  req.pointerTrack = m_pointerTrack;
  req.audioTracks = m_audioTracks;
  req.hasDualAudio = m_hasDualAudio;
  req.muted = mute;
  req.voiceBalance = m_voiceBalance;
  req.includeTranscript = includeTranscript;
  req.scanSecrets = true;
#ifdef OMAFRAME_VERSION
  req.omaframeVersion = QStringLiteral(OMAFRAME_VERSION);
#endif

  m_busy = true;
  m_exporting = true;
  m_cancelled = false;
  m_progress = 0.0;
  m_arecAutoCopied = false;
  m_status = "Exporting for AI…";
  m_arecCancel = std::make_shared<std::atomic_bool>(false);
  const auto cancel = m_arecCancel;
  const int sourceGen = m_sourceGeneration;
  emit changed();

  auto *watcher = new QFutureWatcher<ArecExport::Result>(this);
  connect(watcher, &QFutureWatcher<ArecExport::Result>::finished, this,
          [this, watcher, cancel, sourceGen, signature] {
            const ArecExport::Result r = watcher->result();
            watcher->deleteLater();
            if (m_arecCancel == cancel)
              m_arecCancel.reset();
            m_busy = false;
            m_exporting = false;
            if (sourceGen != m_sourceGeneration) {
              emit changed();
              return;
            }
            // Once the worker atomically published the bundle (`r.ok`), honor
            // that commit rather than reporting cancelled while leaving files
            // behind on disk.
            if (!r.ok) {
              if (r.cancelled || m_cancelled) {
                m_status = "AI export cancelled. Your recording is unchanged.";
              } else {
                m_status = r.error.isEmpty()
                               ? "Could not export the AI recording bundle."
                               : r.error;
              }
              emit changed();
              emit exportFailed();
              return;
            }
            m_progress = 1.0;
            // If an earlier export of this recording had flagged secrets and
            // this new export is clean with full OCR coverage, remove ONLY the
            // exact files Omaframe wrote (verified by directory, frames/ dir,
            // and per-file dev/ino so replaced files or symlinks are never touched).
            if (r.secretFrameCount == 0 && r.ocrComplete &&
                !m_lastFlaggedArecDir.isEmpty() &&
                m_lastFlaggedArecDir != r.bundleDir) {
              struct stat st{};
              if (::lstat(QFile::encodeName(m_lastFlaggedArecDir).constData(),
                          &st) == 0 &&
                  S_ISDIR(st.st_mode) &&
                  quint64(st.st_dev) == m_lastFlaggedArecDev &&
                  quint64(st.st_ino) == m_lastFlaggedArecIno) {
                QDir oldDir(m_lastFlaggedArecDir);
                struct stat framesSt{};
                const bool framesDirMatches =
                    m_lastFlaggedFramesIno != 0 &&
                    ::lstat(QFile::encodeName(oldDir.filePath("frames"))
                                .constData(),
                            &framesSt) == 0 &&
                    S_ISDIR(framesSt.st_mode) &&
                    quint64(framesSt.st_dev) == m_lastFlaggedFramesDev &&
                    quint64(framesSt.st_ino) == m_lastFlaggedFramesIno;
                for (const TrackedArecFile &tf : m_lastFlaggedArecFiles) {
                  if (tf.relPath.startsWith("frames/") && !framesDirMatches)
                    continue;
                  const QString full = oldDir.filePath(tf.relPath);
                  struct stat fst{};
                  if (::lstat(QFile::encodeName(full).constData(), &fst) == 0 &&
                      S_ISREG(fst.st_mode) &&
                      quint64(fst.st_dev) == tf.dev &&
                      quint64(fst.st_ino) == tf.ino)
                    QFile::remove(full);
                }
                if (framesDirMatches)
                  oldDir.rmdir("frames");
                QDir().rmdir(m_lastFlaggedArecDir);
              }
              m_lastFlaggedArecDir.clear();
              m_lastFlaggedArecFiles.clear();
              m_lastFlaggedArecDev = 0;
              m_lastFlaggedArecIno = 0;
              m_lastFlaggedFramesDev = 0;
              m_lastFlaggedFramesIno = 0;
            }
            if (r.secretFrameCount > 0) {
              struct stat st{};
              if (::lstat(QFile::encodeName(r.bundleDir).constData(), &st) == 0 &&
                  S_ISDIR(st.st_mode)) {
                m_lastFlaggedArecDir = r.bundleDir;
                m_lastFlaggedArecDev = quint64(st.st_dev);
                m_lastFlaggedArecIno = quint64(st.st_ino);
                m_lastFlaggedArecFiles.clear();
                QDir bdir(r.bundleDir);
                struct stat framesSt{};
                if (::lstat(QFile::encodeName(bdir.filePath("frames"))
                                .constData(),
                            &framesSt) == 0 &&
                    S_ISDIR(framesSt.st_mode)) {
                  m_lastFlaggedFramesDev = quint64(framesSt.st_dev);
                  m_lastFlaggedFramesIno = quint64(framesSt.st_ino);
                } else {
                  m_lastFlaggedFramesDev = 0;
                  m_lastFlaggedFramesIno = 0;
                }
                for (const QString &rel : r.writtenRelFiles) {
                  struct stat fst{};
                  if (::lstat(QFile::encodeName(bdir.filePath(rel)).constData(),
                              &fst) == 0 &&
                      S_ISREG(fst.st_mode))
                    m_lastFlaggedArecFiles.append(
                        {rel, quint64(fst.st_dev), quint64(fst.st_ino)});
                }
              }
            }

            m_arecPath = r.arecPath;
            m_arecDir = r.bundleDir;
            m_arecSummary = r.summary;
            m_arecSecretCount = r.secretFrameCount;
            m_arecTotalSecrets = r.totalSecretCount;
            m_arecOcrComplete = r.ocrComplete;
            m_arecTranscriptStatus = r.transcriptStatus;
            m_arecSecretHits.clear();
            for (const auto &hit : r.secretHits) {
              m_arecSecretHits.append(QVariantMap{
                  {"label", hit.label},
                  {"sourceSec", hit.sourceSec},
                  {"count", hit.count},
              });
            }

            if (r.secretFrameCount > 0) {
              m_arecAutoCopied = false;
              m_status = QString("Exported %1, but OCR spotted %2 possible "
                                 "secret%3 in %4 frame%5. Review before sharing.")
                             .arg(QFileInfo(m_arecDir).fileName())
                             .arg(r.totalSecretCount)
                             .arg(r.totalSecretCount == 1 ? "" : "s")
                             .arg(r.secretFrameCount)
                             .arg(r.secretFrameCount == 1 ? "" : "s");
              emit changed();
            } else if (!r.ocrComplete) {
              m_arecAutoCopied = false;
              m_status = QString("Saved %1 · %2. Automatic secret check was "
                                 "incomplete; review before sharing.")
                             .arg(QFileInfo(m_arecDir).fileName(), r.summary);
              emit changed();
            } else {
              m_arecAutoCopied = false;
              m_status = QString("Saved %1 · %2.")
                             .arg(QFileInfo(m_arecDir).fileName(), r.summary);
              emit changed();
            }
            emit arecExported(QUrl::fromLocalFile(m_arecPath), signature);
          });

  m_arecFuture = QtConcurrent::run([this, req, cancel]() {
    return ArecExport::exportBundle(
        req, cancel.get(), [this, cancel](double p, const QString &step) {
          QMetaObject::invokeMethod(
              this,
              [this, cancel, p, step] {
                if (m_arecCancel != cancel || !m_busy)
                  return;
                m_progress = p;
                if (!step.isEmpty())
                  m_status = step;
                emit changed();
              },
              Qt::QueuedConnection);
        });
  });
  watcher->setFuture(m_arecFuture);
}

bool Video::copyPlainTextAsync(const QString &text,
                               const QString &successMessage) {
  cancelClipboardProcess();
  auto *proc = new QProcess(this);
  m_clipboardProcess = proc;
  auto *timer = new QTimer(proc);
  timer->setSingleShot(true);
  connect(timer, &QTimer::timeout, proc, [this, proc] {
    if (proc->state() != QProcess::NotRunning)
      proc->kill();
    if (m_clipboardProcess == proc) {
      m_clipboardProcess = nullptr;
      m_arecAutoCopied = false;
      m_status = "The AI bundle is saved, but updating the clipboard timed "
                 "out. Check that wl-clipboard is installed.";
      emit changed();
    }
  });
  connect(proc, &QProcess::errorOccurred, this,
          [this, proc](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart && m_clipboardProcess == proc) {
              m_clipboardProcess = nullptr;
              m_arecAutoCopied = false;
              m_status = "The AI bundle is saved, but wl-copy could not start. "
                         "Check that wl-clipboard is installed.";
              emit changed();
              proc->deleteLater();
            }
          });
  connect(proc, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
          [this, proc, timer, successMessage](int code,
                                              QProcess::ExitStatus status) {
            timer->stop();
            const bool active = (m_clipboardProcess == proc);
            if (active)
              m_clipboardProcess = nullptr;
            proc->deleteLater();
            if (!active)
              return;
            const bool ok = (status == QProcess::NormalExit && code == 0);
            m_arecAutoCopied = ok;
            m_status = ok ? successMessage
                          : "The AI bundle is saved, but the clipboard could "
                            "not be updated. Check that wl-clipboard is "
                            "installed.";
            emit changed();
          });
  proc->start("wl-copy", {"--type", "text/plain;charset=utf-8"});
  if (!proc->waitForStarted(1500)) {
    cancelClipboardProcess();
    m_arecAutoCopied = false;
    m_status = "The AI bundle is saved, but wl-copy could not start. Check "
               "that wl-clipboard is installed.";
    emit changed();
    return false;
  }
  proc->write(text.toUtf8());
  proc->closeWriteChannel();
  timer->start(4000);
  return true;
}

bool Video::copyArecPath() {
  if (m_arecPath.isEmpty() || !QFileInfo::exists(m_arecPath)) {
    checkArecExists();
    m_status = "The AI recording bundle is missing, so it could not be copied.";
    emit changed();
    return false;
  }
  return copyPlainTextAsync(
      m_arecPath,
      QFileInfo(m_arecDir).fileName() +
          "/recording.arec path is on the clipboard.");
}

bool Video::copyArecPrompt() {
  if (m_arecPath.isEmpty() || !QFileInfo::exists(m_arecPath)) {
    checkArecExists();
    m_status = "The AI recording bundle is missing, so it could not be copied.";
    emit changed();
    return false;
  }
  const QString prompt =
      QString("Read this screen recording bundle and inspect its key-moment "
              "frames before acting:\n%1")
          .arg(m_arecPath);
  return copyPlainTextAsync(
      prompt,
      "Copied agent prompt with " + QFileInfo(m_arecDir).fileName() +
          "/recording.arec.");
}

void Video::revealArec() {
  if (!m_arecDir.isEmpty() && QFileInfo::exists(m_arecDir))
    QDesktopServices::openUrl(QUrl::fromLocalFile(m_arecDir));
}
bool Video::copyPath(const QString &path) {
  if (path.isEmpty() || !QFileInfo::exists(path)) {
    m_status = "The file is missing, so it could not be copied.";
    emit changed();
    return false;
  }
  QProcess clipboard;
  clipboard.start("wl-copy", {"--type", "text/uri-list"});
  const bool started = clipboard.waitForStarted(3000);
  if (started) {
    clipboard.write(QUrl::fromLocalFile(path).toEncoded() + "\r\n");
    clipboard.closeWriteChannel();
  }
  const bool copied = started && clipboard.waitForFinished(5000) &&
                      clipboard.exitCode() == 0;
  if (clipboard.state() != QProcess::NotRunning) {
    clipboard.kill();
    clipboard.waitForFinished();
  }
  m_status = copied
                 ? QFileInfo(path).fileName() +
                       " is on the clipboard. Paste it into a chat or folder."
                 : "The file is saved, but it could not be copied. Check "
                   "that wl-clipboard is installed.";
  emit changed();
  return copied;
}
void Video::finish() {
  if (m_busy)
    return;
  emit originalAccepted(m_source);
}
void Video::revealSource() {
  if (m_source.isLocalFile())
    QDesktopServices::openUrl(
        QUrl::fromLocalFile(QFileInfo(m_source.toLocalFile()).absolutePath()));
}
void Video::revealSaved() {
  if (!m_saved.isEmpty())
    QDesktopServices::openUrl(
        QUrl::fromLocalFile(QFileInfo(m_saved).absolutePath()));
}
void Video::revealGif() {
  if (!m_gifSaved.isEmpty())
    QDesktopServices::openUrl(
        QUrl::fromLocalFile(QFileInfo(m_gifSaved).absolutePath()));
}
void Video::setOutputDirectory(const QUrl &url) {
  if (m_busy || !url.isLocalFile())
    return;
  const bool folderChanged = m_directory != url.toLocalFile();
  if (folderChanged) History::rememberFolder(m_directory);
  m_directory = url.toLocalFile();
  QSettings().setValue("videoDirectory", m_directory);
  emit changed();
  if (folderChanged) emit outputDirectoryChanged();
}
