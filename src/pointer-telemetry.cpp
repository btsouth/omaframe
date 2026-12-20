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
#include <cmath>
#include <cstring>
#include <poll.h>
#include <string>
#include <vector>
#include <wayland-client.h>

namespace PointerTelemetry {
namespace {

constexpr int kMaxSamples = 100000;
constexpr qint64 kMinIntervalMs = 50;
constexpr double kMinDelta = 0.004;

struct OutputEntry {
  wl_output *output = nullptr;
  std::string name;
  int32_t logicalW = 0;
  int32_t logicalH = 0;
};

struct CursorState {
  wl_display *display = nullptr;
  wl_registry *registry = nullptr;
  wl_seat *seat = nullptr;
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
  qint64 lastMs = -1000;
  double lastX = -1.0;
  double lastY = -1.0;
  Track track;

  ~CursorState() {
    if (cursorSession)
      ext_image_copy_capture_cursor_session_v1_destroy(cursorSession);
    if (source)
      ext_image_capture_source_v1_destroy(source);
    if (pointer)
      wl_pointer_release(pointer);
    if (seat)
      wl_seat_release(seat);
    for (auto &o : outputs)
      if (o->output)
        wl_output_release(o->output);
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

void onOutGeom(void *, wl_output *, int32_t, int32_t, int32_t, int32_t,
               int32_t, const char *, const char *, int32_t) {}
void onOutMode(void *data, wl_output *, uint32_t flags, int32_t w, int32_t h,
               int32_t) {
  if (flags & WL_OUTPUT_MODE_CURRENT) {
    auto *e = static_cast<OutputEntry *>(data);
    if (e->logicalW <= 0 && w > 0)
      e->logicalW = w;
    if (e->logicalH <= 0 && h > 0)
      e->logicalH = h;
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
    s->seat = static_cast<wl_seat *>(
        wl_registry_bind(reg, name, &wl_seat_interface, std::min(version, 5u)));
    wl_seat_add_listener(s->seat, &kSeatListener, s);
  } else if (std::strcmp(iface, wl_output_interface.name) == 0) {
    auto entry = std::make_unique<OutputEntry>();
    entry->output = static_cast<wl_output *>(wl_registry_bind(
        reg, name, &wl_output_interface, std::min(version, 4u)));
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
  static_cast<CursorState *>(data)->inside = false;
}
void onCursorPosition(void *data, ext_image_copy_capture_cursor_session_v1 *,
                      int32_t x, int32_t y) {
  auto *s = static_cast<CursorState *>(data);
  if (!s->clockMs || s->track.samples.size() >= kMaxSamples)
    return;
  const qint64 tMs = s->clockMs();
  if (tMs < 0)
    return;
  const double monW = std::max(1, s->monitorSize.width());
  const double monH = std::max(1, s->monitorSize.height());
  const double monNx = double(x) / monW;
  const double monNy = double(y) / monH;
  const double rx = (monNx - s->region.x()) / std::max(1e-6, s->region.width());
  const double ry = (monNy - s->region.y()) / std::max(1e-6, s->region.height());
  if (rx < 0.0 || rx > 1.0 || ry < 0.0 || ry > 1.0)
    return;
  if (tMs - s->lastMs < kMinIntervalMs &&
      std::hypot(rx - s->lastX, ry - s->lastY) < kMinDelta)
    return;
  s->lastMs = tMs;
  s->lastX = rx;
  s->lastY = ry;
  s->track.samples.append({tMs, rx, ry});
}
void onCursorHotspot(void *, ext_image_copy_capture_cursor_session_v1 *, int32_t,
                     int32_t) {}
constexpr ext_image_copy_capture_cursor_session_v1_listener kCursorListener{
    onCursorEnter, onCursorLeave, onCursorPosition, onCursorHotspot};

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
    if (item.size() != 3)
      continue;
    const qint64 tMs = qint64(item[0].toDouble(-1));
    const double x = item[1].toDouble(-1) / 10000.0;
    const double y = item[2].toDouble(-1) / 10000.0;
    if (tMs < 0 || tMs < prevT || x < 0.0 || x > 1.0 || y < 0.0 || y > 1.0)
      continue;
    prevT = tMs;
    track.samples.append({tMs, x, y});
  }
  return track;
}

bool save(const QString &path, const Track &track) {
  if (path.isEmpty() || track.samples.isEmpty())
    return false;
  QJsonArray arr;
  for (const Sample &s : track.samples) {
    arr.append(QJsonArray{double(s.tMs),
                          qRound(std::clamp(s.x, 0.0, 1.0) * 10000.0),
                          qRound(std::clamp(s.y, 0.0, 1.0) * 10000.0)});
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

QVector<Frame::Edit> suggestZooms(const Track &track, double durationSeconds) {
  QVector<Frame::Edit> suggestions;
  if (track.samples.size() < 4 || durationSeconds < 1.0)
    return suggestions;

  // Detect localized dwell / active focus windows where the pointer stays
  // inside a tight radius (~14% of the frame) for at least 1.0 second.
  struct Cluster {
    double start = 0;
    double end = 0;
    double sumX = 0;
    double sumY = 0;
    int count = 0;
    double cx() const { return count > 0 ? sumX / count : 0.5; }
    double cy() const { return count > 0 ? sumY / count : 0.5; }
  };

  constexpr double kMaxRadius = 0.14;
  constexpr double kMinDwellSec = 1.0;
  constexpr double kMergeGapSec = 0.9;
  constexpr double kBoxHalf = 0.22; // ~2.27x zoom box

  QVector<Cluster> raw;
  int i = 0;
  while (i < track.samples.size()) {
    Cluster c;
    c.start = track.samples[i].tMs / 1000.0;
    c.end = c.start;
    c.sumX = track.samples[i].x;
    c.sumY = track.samples[i].y;
    c.count = 1;
    int j = i + 1;
    while (j < track.samples.size()) {
      const Sample &s = track.samples[j];
      const double t = s.tMs / 1000.0;
      if (t - c.end > 1.2)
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
      if (!raw.isEmpty() && c.start - raw.last().end <= kMergeGapSec &&
          std::hypot(c.cx() - raw.last().cx(), c.cy() - raw.last().cy()) <=
              kMaxRadius) {
        raw.last().end = c.end;
        raw.last().sumX += c.sumX;
        raw.last().sumY += c.sumY;
        raw.last().count += c.count;
      } else {
        raw.append(c);
      }
      i = j;
    } else {
      ++i;
    }
  }

  for (const Cluster &c : raw) {
    if (suggestions.size() >= 12)
      break;
    const double start = std::max(0.0, c.start - 0.25);
    const double end = std::min(durationSeconds, c.end + 0.35);
    if (end - start < 0.8)
      continue;
    if (!suggestions.isEmpty() && start < suggestions.last().end + 0.3)
      continue;
    const double cx = std::clamp(c.cx(), kBoxHalf, 1.0 - kBoxHalf);
    const double cy = std::clamp(c.cy(), kBoxHalf, 1.0 - kBoxHalf);
    Frame::Edit zoom{"zoom", {cx - kBoxHalf, cy - kBoxHalf},
                     {cx + kBoxHalf, cy + kBoxHalf}};
    zoom.start = start;
    zoom.end = end;
    suggestions.append(zoom);
  }
  return suggestions;
}

Session::~Session() { stop(); }

void Session::start(const QString &outputPath, const QString &monitorName,
                    const QRectF &region, const QSize &monitorLogicalSize,
                    std::function<qint64()> clockMs) {
  stop();
  if (outputPath.isEmpty() || monitorName.isEmpty() || !clockMs)
    return;
  m_stop.store(false);
  m_thread = std::thread(&Session::run, this, outputPath, monitorName,
                         region.isEmpty() ? QRectF(0, 0, 1, 1) : region,
                         monitorLogicalSize, std::move(clockMs));
}

void Session::stop() {
  m_stop.store(true);
  if (m_thread.joinable())
    m_thread.join();
}

void Session::run(QString outputPath, QString monitorName, QRectF region,
                  QSize monitorLogicalSize, std::function<qint64()> clockMs) {
  CursorState s;
  s.region = region;
  s.monitorSize = monitorLogicalSize;
  s.clockMs = std::move(clockMs);
  s.display = wl_display_connect(nullptr);
  if (!s.display)
    return;
  s.registry = wl_display_get_registry(s.display);
  if (!s.registry)
    return;
  wl_registry_add_listener(s.registry, &kRegListener, &s);
  wl_display_roundtrip(s.display);
  wl_display_roundtrip(s.display);

  if (!s.sourceManager || !s.captureManager || !s.pointer)
    return;

  OutputEntry *target = nullptr;
  const std::string want = monitorName.toStdString();
  for (auto &entry : s.outputs) {
    if (entry->name == want) {
      target = entry.get();
      break;
    }
  }
  if (!target && !s.outputs.empty())
    target = s.outputs.front().get();
  if (!target || !target->output)
    return;
  if (s.monitorSize.isEmpty() && target->logicalW > 0 && target->logicalH > 0)
    s.monitorSize = QSize(target->logicalW, target->logicalH);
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

  const int fd = wl_display_get_fd(s.display);
  while (!m_stop.load()) {
    while (wl_display_prepare_read(s.display) != 0)
      if (wl_display_dispatch_pending(s.display) < 0)
        break;
    if (wl_display_flush(s.display) < 0) {
      wl_display_cancel_read(s.display);
      break;
    }
    pollfd pfd{fd, POLLIN, 0};
    const int ready = ::poll(&pfd, 1, 50);
    if (ready > 0) {
      if (wl_display_read_events(s.display) < 0)
        break;
      if (wl_display_dispatch_pending(s.display) < 0)
        break;
    } else {
      wl_display_cancel_read(s.display);
      if (ready < 0 && errno != EINTR)
        break;
    }
  }
  if (s.track.valid())
    save(outputPath, s.track);
}

} // namespace PointerTelemetry
