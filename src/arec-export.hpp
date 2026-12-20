#pragma once
#include "pointer-telemetry.hpp"
#include "renderer.hpp"
#include <QPair>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <optional>

namespace ArecExport {

struct TranscriptSegment {
  qint64 startMs = 0;
  qint64 endMs = 0;
  QString text;
  bool operator==(const TranscriptSegment &) const = default;
};

struct LocalSttInfo {
  bool available = false;
  /** "whisper-cli", "voxtype", or empty when unavailable. */
  QString backend;
  QString executable;
  QString modelPath;
};

struct Moment {
  /** Timestamp in the exported (post-trim, post-cut) timeline, in ms. */
  qint64 outputMs = 0;
  /** Corresponding timestamp in the source video (0-based playback time). */
  double sourceSec = 0.0;
  QString caption;
  /** AREC 1.4 pointer source: "hover", "draw", "flare", "narration", or empty. */
  QString source;
  double confidence = 0.0;
  bool hasPoint = false;
  /** Frame-relative focus coordinate (0..1) inside the cropped output frame. */
  QPointF point;
  /** Optional frame-relative focus box (0..1) inside the cropped output frame. */
  QRectF focusBox;
  /** True when the focus coordinate came from recorded cursor telemetry (draws
   *  a subtle pointer ring on the exported frame). */
  bool drawPointerMarker = false;
  /** Relative paths filled after frame extraction. */
  QString frameRelPath;
  QString cropRelPath;
  int secretCount = 0;
};

struct Request {
  QString sourcePath;
  QString title;
  QString outputDirectory;
  double duration = 0.0;
  double videoStartTime = 0.0;
  /** Sorted, disjoint kept source-time intervals in seconds (post-trim/cuts). */
  QVector<QPair<double, double>> keptRanges;
  QVector<Frame::Edit> edits;
  PointerTelemetry::Track pointerTrack;
  int audioTracks = 0;
  bool hasDualAudio = false;
  bool muted = false;
  double voiceBalance = 0.0;
  bool includeTranscript = true;
  bool scanSecrets = true;
  int maxMoments = 16;
  QString omaframeVersion;
  /** Optional test hook to inject local transcription without spawning external
   *  STT tools. Receives the extracted 16 kHz mono WAV path and returns
   *  segments plus backend label. */
  std::function<QVector<TranscriptSegment>(const QString &wavPath,
                                           QString &backendOut,
                                           QString &gapOut)>
      transcribeOverride;
};

struct Result {
  bool ok = false;
  bool cancelled = false;
  QString error;
  QString bundleDir;
  QString arecPath;
  int frameCount = 0;
  int transcriptCount = 0;
  int secretFrameCount = 0;
  int totalSecretCount = 0;
  QString sttBackend;
  QString transcriptStatus;
  QString summary;
};

/** Maps a source-video timestamp (seconds) into the post-trim/post-cut output
 *  timeline (milliseconds). Returns -1 if `sourceSec` falls outside `kept`. */
qint64 sourceToOutputMs(double sourceSec,
                        const QVector<QPair<double, double>> &kept);

/** Maps an output-timeline timestamp (ms) back to source seconds. */
double outputToSourceSec(qint64 outputMs,
                         const QVector<QPair<double, double>> &kept);

/** Total duration of `kept` ranges in milliseconds. */
qint64 outputDurationMs(const QVector<QPair<double, double>> &kept);

/** Maps a normalized source point (0..1) into normalized cropped output space
 *  (0..1). Returns nullopt if the point lies outside `cropBounds`. */
std::optional<QPointF> mapPointToCrop(const QPointF &srcPoint,
                                      const QRectF &cropBounds);

/** Intersects `srcRect` with `cropBounds` and maps it into cropped output space
 *  (0..1). Returns an empty rect if there is no intersection. */
QRectF mapRectToCrop(const QRectF &srcRect, const QRectF &cropBounds);

/** Detects an installed local speech-to-text backend (`whisper-cli` with a
 *  local model file, or `voxtype` on PATH). Never uses cloud backends. */
LocalSttInfo detectLocalStt();

/** Parses stdout from `voxtype transcribe <wav>`, stripping diagnostic preamble
 *  lines and returning empty when no speech was detected. */
QString parseVoxtypeStdout(const QString &stdoutText);

/** Parses `whisper-cli -oj` JSON output into millisecond-aligned segments. */
QVector<TranscriptSegment> parseWhisperJson(const QByteArray &jsonBytes);

/** Deterministically selects up to `maxMoments` key moments from user marks,
 *  pointer dwell telemetry, transcript/speech utterances, and clip anchors. */
QVector<Moment> selectMoments(const Request &req,
                              const QVector<TranscriptSegment> &transcript);

/** Renders a strictly conformant AREC 1.4 Markdown document (`profile:
 *  recording`, local access). Passes `arec-validate.mjs --strict` with 0 errors
 *  and 0 warnings. */
QString formatArecMarkdown(const Request &req, const QVector<Moment> &moments,
                           const QVector<TranscriptSegment> &transcript,
                           const QSize &outputResolution,
                           const QString &createdUtcIso,
                           const QString &sttBackend,
                           const QString &transcriptGap,
                           bool ocrScanRan,
                           int secretFrameCount,
                           int totalSecretCount);

/** Executes the full AREC 1.4 export pipeline (blocking; call on a worker
 *  thread). Atomically stages and renames `<title>.arec/` on success and cleans
 *  up any partial staging directory on error or cancellation. */
Result exportBundle(const Request &req,
                    const std::atomic_bool *cancel = nullptr,
                    const std::function<void(double, const QString &)> &progress = {});

} // namespace ArecExport
