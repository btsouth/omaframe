#pragma once
#include "renderer.hpp"
#include <QPair>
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
  int segment = 0;
  bool operator==(const Sample &) const = default;
};

struct Track {
  QVector<Sample> samples;
  bool valid() const { return !samples.isEmpty(); }
};

struct SuggestFilter {
  double clipStart = 0.0;
  double clipEnd = -1.0;
  QVector<QPair<double, double>> cuts;
  QRectF crop{0.0, 0.0, 1.0, 1.0};
  QVector<QPair<double, double>> existingZooms;
};

/** Loads a version-1 compact pointer telemetry sidecar, returning an empty
 *  track if missing, symlinked, oversized (>4 MiB) or malformed. */
Track load(const QString &path);

/** Writes `track` atomically with owner-only permissions. */
bool save(const QString &path, const Track &track);

/** Analyzes recorded pointer dwell/work clusters and returns editable Zoom
 *  Region marks (normalized 0..1 boxes with start/end times in seconds). */
QVector<Frame::Edit> suggestZooms(const Track &track, double durationSeconds,
                                  const SuggestFilter &filter = {});

/** Wayland `ext-image-copy-capture` pointer cursor session recorder.
 *  Captures normalized pointer positions mapped to the recorded monitor/region
 *  on a thread-safe pause-aware clock. Gracefully becomes a no-op if the
 *  compositor protocol or permission is unavailable. */
class Session {
public:
  Session() = default;
  ~Session();
  Session(const Session &) = delete;
  Session &operator=(const Session &) = delete;

  /** Starts collecting cursor positions for `monitorName` (and normalized
   *  `region` within that monitor, defaulting to full monitor).
   *  `monitorPhysicalSize` is the transformed physical buffer size used as a
   *  fallback if `wl_output` does not advertise a mode. `clockMs` must be
   *  thread-safe and return current recorded-source time in ms, or <0 while
   *  paused or before firstFrameUs. Writes `outputPath` on stop(). */
  void start(const QString &outputPath, const QString &monitorName,
             const QRectF &region, const QSize &monitorPhysicalSize,
             std::function<qint64()> clockMs);
  /** Requests background shutdown without blocking the caller; call
   *  `waitFinished()` before publishing the sidecar file. */
  void requestStop();
  void stop();

private:
  void run(QString outputPath, QString monitorName, QRectF region,
           QSize monitorPhysicalSize, std::function<qint64()> clockMs,
           int wakeupFd);
  void closeWakeupFd();
  std::atomic_bool m_stop{false};
  int m_wakeupFd = -1;
  std::thread m_thread;
};

} // namespace PointerTelemetry
