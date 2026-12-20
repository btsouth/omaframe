#pragma once
#include "pointer-telemetry.hpp"
#include "renderer.hpp"
#include <QPair>
#include <QPointF>
#include <QRectF>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QVariantList>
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
  /** Verified local ggml Whisper model file on disk. */
  QString modelPath;
  /** Optional local Silero VAD model file beside `modelPath`. */
  QString vadModelPath;
};

struct Moment {
  /** Timestamp in the exported (post-trim, post-cut) timeline, in ms. */
  qint64 outputMs = 0;
  /** Corresponding timestamp in the source video (0-based playback time). */
  double sourceSec = 0.0;
  /** Bounds of the kept source-time interval this moment belongs to. */
  double keptStartSec = 0.0;
  double keptEndSec = 0.0;
  QString caption;
  /** AREC 1.4 pointer source: "hover", "draw", "flare", "deixis", or empty. */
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

struct SecretHit {
  qint64 outputMs = 0;
  double sourceSec = 0.0;
  QString label;
  int count = 0;
};

struct Request {
  QString sourcePath;
  QString title;
  QString outputDirectory;
  double duration = 0.0;
  /** Container playback origin (`format.start_time`, >= 0) used consistently
   *  across seeks, decoded `showinfo` PTS, and marks. */
  double timelineOrigin = 0.0;
  /** Explicit video stream index (0-based among video streams, `-map 0:v:<n>`). */
  int videoStreamIndex = 0;
  /** Upright probed video frame size for accurate crop and mark bounds. */
  QSize frameSize;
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
  /** Optional test hook to inject a custom local STT info (e.g., stub voxtype). */
  std::optional<LocalSttInfo> sttOverride;
  /** Optional test hook to inject local transcription directly. */
  std::function<QVector<TranscriptSegment>(const QString &wavPath,
                                           QString &backendOut,
                                           QString &gapOut)>
      transcribeOverride;
  /** Optional test hook to override OCR secret scanning per frame. Returns
   *  nullopt to simulate an OCR scan failure. */
  std::function<std::optional<int>(const QImage &frame)> secretScanOverride;
};

struct Result {
  bool ok = false;
  bool cancelled = false;
  QString error;
  QString bundleDir;
  QString arecPath;
  QStringList writtenRelFiles;
  int frameCount = 0;
  int transcriptCount = 0;
  int secretFrameCount = 0;
  int totalSecretCount = 0;
  QVector<SecretHit> secretHits;
  bool ocrScanRan = false;
  int ocrScannedFrames = 0;
  int ocrFailedFrames = 0;
  bool ocrComplete = false;
  int decodeFailedCount = 0;
  QString sttBackend;
  QString transcriptStatus;
  QString summary;
};

/** Maps a source-video timestamp (seconds) into the post-trim/post-cut output
 *  timeline (milliseconds) using half-open kept intervals [start, end).
 *  Returns -1 if `sourceSec` falls outside `kept`. */
qint64 sourceToOutputMs(double sourceSec,
                        const QVector<QPair<double, double>> &kept);

/** Maps an output-timeline timestamp (ms) back to source seconds, returning
 *  the matching kept interval in `keptRangeOut` when non-null. Cut-join
 *  timestamps map to the start of the following kept interval. */
double outputToSourceSec(qint64 outputMs,
                         const QVector<QPair<double, double>> &kept,
                         QPair<double, double> *keptRangeOut = nullptr);

/** Total duration of `kept` ranges in milliseconds. */
qint64 outputDurationMs(const QVector<QPair<double, double>> &kept);

/** Effective normalized crop bounds matching `MarkConstraints::videoCropPixels`
 *  when `frameSize` is valid, otherwise `Frame::cropBounds(edits)`. */
QRectF effectiveCropBounds(QSize frameSize, const QVector<Frame::Edit> &edits);

/** Maps a normalized source point (0..1) into normalized cropped output space
 *  (0..1). Returns nullopt if the point lies outside `cropBounds`. */
std::optional<QPointF> mapPointToCrop(const QPointF &srcPoint,
                                      const QRectF &cropBounds);

/** Intersects `srcRect` with `cropBounds` and maps it into cropped output space
 *  (0..1). Returns an empty rect if there is no intersection. */
QRectF mapRectToCrop(const QRectF &srcRect, const QRectF &cropBounds);

/** Detects an installed local speech-to-text backend (`whisper-cli` or
 *  `voxtype`) paired with a verified local ggml Whisper model file on disk.
 *  Never returns available without a local model, and never uses cloud APIs. */
LocalSttInfo detectLocalStt();

/** Writes an isolated, local-only Voxtype TOML configuration file pinning
 *  `engine = "whisper"`, `mode = "local"`, and `model = <local model path>`
 *  so `voxtype -c <path>` cannot read user cloud settings or upload audio. */
bool writeIsolatedVoxtypeConfig(const LocalSttInfo &stt, const QString &path);

/** Parses stdout from `voxtype transcribe <wav>`, stripping only the diagnostic
 *  preamble before the blank-line separator and returning empty when no speech
 *  was detected. */
QString parseVoxtypeStdout(const QString &stdoutText);

/** Parses `whisper-cli -oj` JSON output into millisecond-aligned segments,
 *  filtering blank/noise tokens. Sets `parseOk` to false on malformed JSON. */
QVector<TranscriptSegment> parseWhisperJson(const QByteArray &jsonBytes,
                                            bool *parseOk = nullptr);

/** Deterministically selects up to `maxMoments` key moments from user marks,
 *  pointer dwell telemetry, transcript utterances, and clip anchors. Sets
 *  `truncatedOut` when candidate count exceeded `maxMoments`. */
QVector<Moment> selectMoments(const Request &req,
                              const QVector<TranscriptSegment> &transcript,
                              bool *truncatedOut = nullptr);

/** Renders a strictly conformant AREC 1.4 Markdown document (`profile:
 *  recording`, local access). */
QString formatArecMarkdown(const Request &req, const QVector<Moment> &moments,
                           const QVector<TranscriptSegment> &transcript,
                           const QSize &exportedResolution,
                           const QSize &sourceCroppedResolution,
                           const QString &createdUtcIso,
                           const QString &sttBackend,
                           const QString &transcriptGap,
                           bool ocrScanRan,
                           int ocrScannedFrames,
                           int ocrFailedFrames,
                           int secretFrameCount,
                           int totalSecretCount,
                           int decodeFailedCount,
                           bool truncatedByCap);

/** Executes the full AREC 1.4 export pipeline (blocking; call on a worker
 *  thread). Atomically stages into an exclusive `0700` temporary directory and
 *  publishes with `RENAME_NOREPLACE`; cleans up staging on error or cancel. */
Result exportBundle(const Request &req,
                    const std::atomic_bool *cancel = nullptr,
                    const std::function<void(double, const QString &)> &progress = {});

} // namespace ArecExport
