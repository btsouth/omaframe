#pragma once
#include "renderer.hpp"
#include <QRectF>
#include <QString>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>
#include <thread>

namespace PointerTelemetry {

struct Sample {
  qint64 tMs = 0;
  double x = 0.5;
  double y = 0.5;
  bool operator==(const Sample &) const = default;
};

struct Track {
  QVector<Sample> samples;
  bool valid() const { return !samples.isEmpty(); }
};

/** Loads a version-1 compact pointer telemetry sidecar, returning an empty
 *  track if missing, symlinked, oversized (>4 MiB) or malformed. */
Track load(const QString &path);

/** Writes `track` atomically with owner-only permissions. */
bool save(const QString &path, const Track &track);

/** Analyzes recorded pointer dwell/work clusters and returns editable Zoom
 *  Region marks (normalized 0..1 boxes with start/end times in seconds). */
QVector<Frame::Edit> suggestZooms(const Track &track, double durationSeconds);

/** Wayland `ext-image-copy-capture` pointer cursor session recorder.
 *  Captures normalized pointer positions mapped to the recorded monitor/region
 *  on the recorder's pause-aware clock. Gracefully becomes a no-op if the
 *  compositor protocol or permission is unavailable. */
class Session {
public:
  Session() = default;
  ~Session();
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;

  /** Starts collecting cursor positions for `monitorName` (and normalized
   *  `region` within that monitor, defaulting to full monitor). `clockMs`
   *  returns current recorded-source time in milliseconds, or <0 while paused
   *  or before firstFrameUs. Writes `outputPath` on stop(). */
  void start(const QString &outputPath, const QString &monitorName,
             const QRectF &region, const QSize &monitorLogicalSize,
             std::function<qint64()> clockMs);
  void stop();

private:
  void run(QString outputPath, QString monitorName, QRectF region,
           QSize monitorLogicalSize, std::function<qint64()> clockMs);
  std::atomic_bool m_stop{false};
  std::thread m_thread;
};

} // namespace PointerTelemetry
