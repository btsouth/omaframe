#include "pointer-telemetry.hpp"

#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <poll.h>
#include <string>
#include <sys/eventfd.h>
#include <unistd.h>
#include <vector>
#include <wayland-client.h>

namespace PointerTelemetry {
namespace {

constexpr int kMaxSamples = 100000;
constexpr qint64 kMinIntervalMs = 50;
constexpr qint64 kHeartbeatMs = 250;
constexpr double kMinDelta = 0.004;
constexpr double kMaxValidTimestampMs = 7.0 * 24.0 * 3600.0 * 1000.0;

struct OutputEntry {
  wl_output *output = nullptr;
  uint32_t version = 0;
  std::string name;
  int32_t modeW = 0;
  int32_t modeH = 0;
  int32_t transform = 0;

  QSize transformedPhysicalSize() const {
    if (modeW <= 0 || modeH <= 0)
      return {};
    return (transform & 1) ? QSize(modeH, modeW) : QSize(modeW, modeH);
  }
};

struct CursorState {
  wl_display *display = nullptr;
  wl_registry *registry = nullptr;
  wl_seat *seat = nullptr;
  uint32_t seatVersion = 0;
  wl_pointer *pointer = nullptr;
  ext_output_image_capture_source_manager_v1 *sourceManager = nullptr;
  ext_image_copy_capture_manager_v1 *captureManager = nullptr;
  ext_image_capture_source_v1 *source = nullptr;
  ext_image_copy_capture_cursor_session_v1 *cursorSession = nullptr;
  std::vector<std::unique_ptr<OutputEntry>> outputs;

  QRectF region{0, 0, 1, 1};
  QSize monitorSize;
  std::function<qint64()> clockMs;
  bool inside = false;
  bool inRegion = false;
  bool hasPos = false;
  int segment = 0;
  qint64 lastMs = -1000;
  double lastX = -1.0;
  double lastY = -1.0;
  Track track;

  void breakSegment() {
    if (inRegion) {
      inRegion = false;
      ++segment;
    }
  }

  void recordPoint(qint64 tMs, double rx, double ry, bool force) {
    if (track.samples.size() >= kMaxSamples)
      return;
    if (!force && tMs - lastMs < kMinIntervalMs &&
        std::hypot(rx - lastX, ry - lastY) < kMinDelta)
      return;
    if (tMs < lastMs)
      return;
    inRegion = true;
    hasPos = true;
    lastMs = tMs;
    lastX = rx;
    lastY = ry;
    track.samples.append({tMs, rx, ry, segment});
  }

  void maybeHeartbeat() {
    if (!inside || !inRegion || !hasPos || !clockMs ||
        track.samples.size() >= kMaxSamples)
      return;
    const qint64 tMs = clockMs();
    if (tMs < 0) {
      breakSegment();
      return;
    }
    if (tMs - lastMs >= kHeartbeatMs)
      recordPoint(tMs, lastX, lastY, true);
  }

  ~CursorState() {
    if (cursorSession)
      ext_image_copy_capture_cursor_session_v1_destroy(cursorSession);
    if (source)
      ext_image_capture_source_v1_destroy(source);
    if (pointer) {
      if (seatVersion >= WL_POINTER_RELEASE_SINCE_VERSION)
        wl_pointer_release(pointer);
      else
        wl_pointer_destroy(pointer);
    }
    if (seat) {
      if (seatVersion >= WL_SEAT_RELEASE_SINCE_VERSION)
        wl_seat_release(seat);
      else
        wl_seat_destroy(seat);
    }
    for (auto &o : outputs) {
      if (o->output) {
        if (o->version >= WL_OUTPUT_RELEASE_SINCE_VERSION)
          wl_output_release(o->output);
        else
          wl_output_destroy(o->output);
      }
    }
    if (sourceManager)
      ext_output_image_capture_source_manager_v1_destroy(sourceManager);
    if (captureManager)
      ext_image_copy_capture_manager_v1_destroy(captureManager);
    if (registry)
      wl_registry_destroy(registry);
    if (display)
      wl_display_disconnect(display);
  }
};

void onOutGeom(void *data, wl_output *, int32_t, int32_t, int32_t, int32_t,
               int32_t, const char *, const char *, int32_t transform) {
  static_cast<OutputEntry *>(data)->transform = transform;
}
void onOutMode(void *data, wl_output *, uint32_t flags, int32_t w, int32_t h,
               int32_t) {
  if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0) {
    auto *e = static_cast<OutputEntry *>(data);
    e->modeW = w;
    e->modeH = h;
  }
}
void onOutDone(void *, wl_output *) {}
void onOutScale(void *, wl_output *, int32_t) {}
void onOutName(void *data, wl_output *, const char *name) {
  static_cast<OutputEntry *>(data)->name = name ? name : "";
}
void onOutDesc(void *, wl_output *, const char *) {}

constexpr wl_output_listener kOutListener{
    onOutGeom, onOutMode, onOutDone, onOutScale, onOutName, onOutDesc};

void onSeatCaps(void *data, wl_seat *seat, uint32_t caps) {
  auto *s = static_cast<CursorState *>(data);
  if ((caps & WL_SEAT_CAPABILITY_POINTER) && !s->pointer)
    s->pointer = wl_seat_get_pointer(seat);
}
void onSeatName(void *, wl_seat *, const char *) {}
constexpr wl_seat_listener kSeatListener{onSeatCaps, onSeatName};

void onRegistryGlobal(void *data, wl_registry *reg, uint32_t name,
                      const char *iface, uint32_t version) {
  auto *s = static_cast<CursorState *>(data);
  if (std::strcmp(iface, wl_seat_interface.name) == 0 && !s->seat) {
    const uint32_t boundVer = std::min(version, 5u);
    s->seat = static_cast<wl_seat *>(
        wl_registry_bind(reg, name, &wl_seat_interface, boundVer));
    s->seatVersion = boundVer;
    wl_seat_add_listener(s->seat, &kSeatListener, s);
  } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
    auto entry = std::make_unique<OutputEntry>();
    const uint32_t boundVer = std::min(version, 4u);
    entry->output = static_cast<wl_output *>(
        wl_registry_bind(reg, name, &wl_output_interface, boundVer));
    entry->version = boundVer;
    wl_output_add_listener(entry->output, &kOutListener, entry.get());
    s->outputs.push_back(std::move(entry));
  } else if (std::strcmp(iface,
                         ext_output_image_capture_source_manager_v1_interface.name) == 0 &&
             !s->sourceManager) {
    s->sourceManager =
        static_cast<ext_output_image_capture_source_manager_v1 *>(
            wl_registry_bind(reg, name,
                             &ext_output_image_capture_source_manager_v1_interface,
                             1));
  } else if (std::strcmp(iface,
                         ext_image_copy_capture_manager_v1_interface.name) == 0 &&
             !s->captureManager) {
    s->captureManager = static_cast<ext_image_copy_capture_manager_v1 *>(
        wl_registry_bind(reg, name,
                         &ext_image_copy_capture_manager_v1_interface, 1));
  }
}
void onRegistryRemove(void *, wl_registry *, uint32_t) {}
constexpr wl_registry_listener kRegListener{onRegistryGlobal, onRegistryRemove};

void onCursorEnter(void *data, ext_image_copy_capture_cursor_session_v1 *) {
  static_cast<CursorState *>(data)->inside = true;
}
void onCursorLeave(void *data, ext_image_copy_capture_cursor_session_v1 *) {
  auto *s = static_cast<CursorState *>(data);
  s->inside = false;
  s->breakSegment();
}
void onCursorPosition(void *data, ext_image_copy_capture_cursor_session_v1 *,
                      int32_t x, int32_t y) {
  auto *s = static_cast<CursorState *>(data);
  if (!s->clockMs || s->track.samples.size() >= kMaxSamples)
    return;
  const qint64 tMs = s->clockMs();
  if (tMs < 0) {
    s->breakSegment();
    return;
  }
  const double monW = std::max(1, s->monitorSize.width());
  const double monH = std::max(1, s->monitorSize.height());
  const double monNx = double(x) / monW;
  const double monNy = double(y) / monH;
  const double rx = (monNx - s->region.x()) / std::max(1e-6, s->region.width());
  const double ry = (monNy - s->region.y()) / std::max(1e-6, s->region.height());
  if (rx < 0.0 || rx > 1.0 || ry < 0.0 || ry > 1.0) {
    s->breakSegment();
    return;
  }
  s->inside = true;
  s->recordPoint(tMs, rx, ry, !s->inRegion);
}
void onCursorHotspot(void *, ext_image_copy_capture_cursor_session_v1 *, int32_t,
                     int32_t) {}
constexpr ext_image_copy_capture_cursor_session_v1_listener kCursorListener{
    onCursorEnter, onCursorLeave, onCursorPosition, onCursorHotspot};

bool interruptibleRoundtrip(wl_display *display, int wakeupFd,
                            const std::atomic_bool &stopFlag) {
  bool done = false;
  auto *cb = wl_display_sync(display);
  if (!cb)
    return false;
  static const wl_callback_listener listener{
      [](void *data, wl_callback *c, uint32_t) {
        *static_cast<bool *>(data) = true;
        wl_callback_destroy(c);
      }};
  wl_callback_add_listener(cb, &listener, &done);
  const int wlFd = wl_display_get_fd(display);
  while (!done && !stopFlag.load()) {
    while (wl_display_prepare_read(display) != 0) {
      if (wl_display_dispatch_pending(display) < 0) {
        if (!done)
          wl_callback_destroy(cb);
        return false;
      }
      if (done)
        return true;
    }
    bool needWrite = false;
    while (wl_display_flush(display) < 0) {
      if (errno == EAGAIN) {
        needWrite = true;
        break;
      }
      wl_display_cancel_read(display);
      if (!done)
        wl_callback_destroy(cb);
      return false;
    }
    pollfd pfds[2]{{wlFd, short(POLLIN | (needWrite ? POLLOUT : 0)), 0},
                   {wakeupFd, POLLIN, 0}};
    const int n = wakeupFd >= 0 ? 2 : 1;
    const int ready = ::poll(pfds, n, 100);
    if (ready > 0) {
      if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        wl_display_cancel_read(display);
        if (!done)
          wl_callback_destroy(cb);
        return false;
      }
      if (pfds[0].revents & POLLIN) {
        if (wl_display_read_events(display) < 0 ||
            wl_display_dispatch_pending(display) < 0) {
          if (!done)
            wl_callback_destroy(cb);
          return false;
        }
      } else {
        wl_display_cancel_read(display);
      }
    } else {
      wl_display_cancel_read(display);
      if (ready < 0 && errno != EINTR) {
        if (!done)
          wl_callback_destroy(cb);
        return false;
      }
    }
  }
  if (!done)
    wl_callback_destroy(cb);
  return done && !stopFlag.load();
}

} // namespace

Track load(const QString &path) {
  Track track;
  const QFileInfo info(path);
  if (!info.isFile() || info.isSymLink() || info.size() > 4 * 1024 * 1024)
    return track;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    return track;
  const QJsonObject doc = QJsonDocument::fromJson(file.readAll()).object();
  if (doc.value("version").toInt() != 1)
    return track;
  const QJsonArray arr = doc.value("samples").toArray();
  if (arr.size() > kMaxSamples)
    return track;
  track.samples.reserve(arr.size());
  qint64 prevT = -1;
  for (const QJsonValue &v : arr) {
    const QJsonArray item = v.toArray();
    if (item.size() != 3 && item.size() != 4)
      continue;
    if (!item[0].isDouble() || !item[1].isDouble() || !item[2].isDouble())
      continue;
    const double rawT = item[0].toDouble(-1.0);
    if (!std::isfinite(rawT) || rawT < 0.0 || rawT > kMaxValidTimestampMs)
      continue;
    const qint64 tMs = qint64(std::llround(rawT));
    const double x = item[1].toDouble(-1.0) / 10000.0;
    const double y = item[2].toDouble(-1.0) / 10000.0;
    int seg = 0;
    if (item.size() == 4) {
      const double rawSeg = item[3].toDouble(0.0);
      if (!std::isfinite(rawSeg) || rawSeg < 0.0 || rawSeg > 1e7)
        continue;
      seg = int(rawSeg);
    }
    if (tMs < prevT || !std::isfinite(x) || !std::isfinite(y) ||
        x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0)
      continue;
    prevT = tMs;
    track.samples.append({tMs, x, y, seg});
  }
  return track;
}

bool save(const QString &path, const Track &track) {
  if (path.isEmpty() || track.samples.isEmpty())
    return false;
  QJsonArray arr;
  for (const Sample &s : track.samples) {
    if (s.segment > 0) {
      arr.append(QJsonArray{double(s.tMs),
                            qRound(std::clamp(s.x, 0.0, 1.0) * 10000.0),
                            qRound(std::clamp(s.y, 0.0, 1.0) * 10000.0),
                            s.segment});
    } else {
      arr.append(QJsonArray{double(s.tMs),
                            qRound(std::clamp(s.x, 0.0, 1.0) * 10000.0),
                            qRound(std::clamp(s.y, 0.0, 1.0) * 10000.0)});
    }
  }
  const QByteArray bytes =
      QJsonDocument(QJsonObject{{"version", 1}, {"samples", arr}})
          .toJson(QJsonDocument::Compact);
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly) ||
      !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
      file.write(bytes) != bytes.size())
    return false;
  return file.commit();
}

QVector<Frame::Edit> suggestZooms(const Track &track, double durationSeconds,
                                  const SuggestFilter &filter) {
  QVector<Frame::Edit> suggestions;
  if (track.samples.size() < 3 || durationSeconds < 1.0)
    return suggestions;

  const double clipStart = std::clamp(filter.clipStart, 0.0, durationSeconds);
  const double clipEnd =
      filter.clipEnd > clipStart
          ? std::min(durationSeconds, filter.clipEnd)
          : durationSeconds;
  const QRectF crop =
      filter.crop.isValid() && filter.crop.width() > 0.05 &&
              filter.crop.height() > 0.05
          ? filter.crop.intersected(QRectF(0, 0, 1, 1))
          : QRectF(0, 0, 1, 1);

  auto inCut = [&](double t) {
    for (const auto &c : filter.cuts)
      if (t >= c.first && t <= c.second)
        return true;
    return false;
  };
  auto overlapsExisting = [&](double start, double end) {
    for (const auto &ex : filter.existingZooms)
      if (std::min(end, ex.second) - std::max(start, ex.first) > 0.25)
        return true;
    return false;
  };

  struct Cluster {
    double start = 0;
    double end = 0;
    double sumX = 0;
    double sumY = 0;
    int count = 0;
    int segment = 0;
    double cx() const { return count > 0 ? sumX / count : 0.5; }
    double cy() const { return count > 0 ? sumY / count : 0.5; }
  };

  constexpr double kMaxRadius = 0.14;
  constexpr double kMinDwellSec = 1.0;
  constexpr double kMergeGapSec = 0.9;
  constexpr double kBoxHalf = 0.22; // ~2.27x zoom box

  // Linear O(N) scan: advance directly past each evaluated run so dense
  // identical timestamps can never trigger quadratic rescanning.
  QVector<Cluster> raw;
  int i = 0;
  while (i < track.samples.size()) {
    const Sample &first = track.samples[i];
    const double t0 = first.tMs / 1000.0;
    if (t0 < clipStart || t0 > clipEnd || inCut(t0) ||
        !crop.contains(QPointF(first.x, first.y))) {
      ++i;
      continue;
    }
    Cluster c;
    c.start = t0;
    c.end = t0;
    c.sumX = first.x;
    c.sumY = first.y;
    c.count = 1;
    c.segment = first.segment;
    int j = i + 1;
    while (j < track.samples.size()) {
      const Sample &s = track.samples[j];
      const double t = s.tMs / 1000.0;
      if (s.segment != c.segment || t > clipEnd || inCut(t) ||
          t - c.end > 1.2 || !crop.contains(QPointF(s.x, s.y)))
        break;
      if (std::hypot(s.x - c.cx(), s.y - c.cy()) > kMaxRadius)
        break;
      c.end = t;
      c.sumX += s.x;
      c.sumY += s.y;
      ++c.count;
      ++j;
    }
    if (c.end - c.start >= kMinDwellSec && c.count >= 3) {
      if (!raw.isEmpty() && raw.last().segment == c.segment &&
          c.start - raw.last().end <= kMergeGapSec &&
          std::hypot(c.cx() - raw.last().cx(), c.cy() - raw.last().cy()) <=
              kMaxRadius) {
        raw.last().end = c.end;
        raw.last().sumX += c.sumX;
        raw.last().sumY += c.sumY;
        raw.last().count += c.count;
      } else {
        raw.append(c);
      }
    }
    i = std::max(i + 1, j);
  }

  for (const Cluster &c : raw) {
    if (suggestions.size() >= 12)
      break;
    const double start = std::max(clipStart, c.start - 0.25);
    const double end = std::min(clipEnd, c.end + 0.35);
    if (end - start < 0.8)
      continue;
    if (!suggestions.isEmpty() && start < suggestions.last().end + 0.3)
      continue;
    if (overlapsExisting(start, end))
      continue;
    const double halfW = std::min(kBoxHalf, crop.width() * 0.45);
    const double halfH = std::min(kBoxHalf, crop.height() * 0.45);
    const double cx =
        std::clamp(c.cx(), crop.left() + halfW, crop.right() - halfW);
    const double cy =
        std::clamp(c.cy(), crop.top() + halfH, crop.bottom() - halfH);
    Frame::Edit zoom{"zoom", {cx - halfW, cy - halfH},
                     {cx + halfW, cy + halfH}};
    zoom.start = start;
    zoom.end = end;
    suggestions.append(zoom);
  }
  return suggestions;
}

Session::~Session() { stop(); }

void Session::closeWakeupFd() {
  if (m_wakeupFd >= 0) {
    ::close(m_wakeupFd);
    m_wakeupFd = -1;
  }
}

void Session::start(const QString &outputPath, const QString &monitorName,
                    const QRectF &region, const QSize &monitorPhysicalSize,
                    std::function<qint64()> clockMs) {
  stop();
  if (outputPath.isEmpty() || monitorName.isEmpty() || !clockMs)
    return;
  m_stop.store(false);
  m_wakeupFd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  m_thread = std::thread(&Session::run, this, outputPath, monitorName,
                         region.isEmpty() ? QRectF(0, 0, 1, 1) : region,
                         monitorPhysicalSize, std::move(clockMs), m_wakeupFd);
}

void Session::requestStop() {
  m_stop.store(true);
  if (m_wakeupFd >= 0) {
    const uint64_t one = 1;
    const ssize_t ignored = ::write(m_wakeupFd, &one, sizeof(one));
    Q_UNUSED(ignored);
  }
}

void Session::stop() {
  requestStop();
  if (m_thread.joinable())
    m_thread.join();
  closeWakeupFd();
}

void Session::run(QString outputPath, QString monitorName, QRectF region,
                  QSize monitorPhysicalSize, std::function<qint64()> clockMs,
                  int wakeupFd) {
  CursorState s;
  s.region = region;
  s.monitorSize = monitorPhysicalSize;
  s.clockMs = std::move(clockMs);
  s.display = wl_display_connect(nullptr);
  if (!s.display || m_stop.load())
    return;
  s.registry = wl_display_get_registry(s.display);
  if (!s.registry)
    return;
  wl_registry_add_listener(s.registry, &kRegListener, &s);
  if (!interruptibleRoundtrip(s.display, wakeupFd, m_stop) ||
      !interruptibleRoundtrip(s.display, wakeupFd, m_stop))
    return;

  if (!s.sourceManager || !s.captureManager || !s.pointer)
    return;

  // Match the exact recorded monitor; never silently record a different monitor.
  OutputEntry *target = nullptr;
  const std::string want = monitorName.toStdString();
  for (auto &entry : s.outputs) {
    if (entry->name == want) {
      target = entry.get();
      break;
    }
  }
  if (!target || !target->output)
    return;
  // ext-image-copy-capture-v1 reports cursor coordinates in transformed
  // physical buffer pixels. Prefer the bound wl_output mode+transform, falling
  // back to Hyprland's physical pixel dimensions.
  const QSize protocolSize = target->transformedPhysicalSize();
  if (!protocolSize.isEmpty())
    s.monitorSize = protocolSize;
  if (s.monitorSize.isEmpty())
    return;

  s.source = ext_output_image_capture_source_manager_v1_create_source(
      s.sourceManager, target->output);
  if (!s.source)
    return;
  s.cursorSession =
      ext_image_copy_capture_manager_v1_create_pointer_cursor_session(
          s.captureManager, s.source, s.pointer);
  if (!s.cursorSession)
    return;
  ext_image_copy_capture_cursor_session_v1_add_listener(
      s.cursorSession, &kCursorListener, &s);
  wl_display_flush(s.display);

  const int wlFd = wl_display_get_fd(s.display);
  while (!m_stop.load()) {
    bool dispatchFailed = false;
    while (wl_display_prepare_read(s.display) != 0) {
      if (wl_display_dispatch_pending(s.display) < 0) {
        dispatchFailed = true;
        break;
      }
    }
    if (dispatchFailed)
      break;
    bool needWrite = false;
    bool flushFailed = false;
    while (wl_display_flush(s.display) < 0) {
      if (errno == EAGAIN) {
        needWrite = true;
        break;
      }
      flushFailed = true;
      break;
    }
    if (flushFailed) {
      wl_display_cancel_read(s.display);
      break;
    }
    pollfd pfds[2]{{wlFd, short(POLLIN | (needWrite ? POLLOUT : 0)), 0},
                   {wakeupFd, POLLIN, 0}};
    const int n = wakeupFd >= 0 ? 2 : 1;
    const int ready = ::poll(pfds, n, 120);
    if (ready > 0) {
      if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        wl_display_cancel_read(s.display);
        break;
      }
      if (pfds[0].revents & POLLIN) {
        if (wl_display_read_events(s.display) < 0 ||
            wl_display_dispatch_pending(s.display) < 0)
          break;
      } else {
        wl_display_cancel_read(s.display);
      }
      if (n == 2 && (pfds[1].revents & POLLIN))
        break;
    } else {
      wl_display_cancel_read(s.display);
      if (ready < 0 && errno != EINTR)
        break;
    }
    s.maybeHeartbeat();
  }
  if (s.track.valid())
    save(outputPath, s.track);
}

} // namespace PointerTelemetry
