#include "window-targets.hpp"
#include <QFile>
#include <QJsonObject>
#include <QProcess>
#include <QRectF>
#include <QVariantMap>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
bool queryHyprlandSocket(const QByteArray &request, int timeoutMs,
                         QByteArray &out) {
  const QByteArray sig = qgetenv("HYPRLAND_INSTANCE_SIGNATURE");
  const QByteArray runtime = qgetenv("XDG_RUNTIME_DIR");
  if (sig.isEmpty() || runtime.isEmpty())
    return false;
  const QByteArray path = runtime + "/hypr/" + sig + "/.socket.sock";
  sockaddr_un addr{};
  if (path.size() >= int(sizeof(addr.sun_path)))
    return false;
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return false;
  auto closeFd = [fd] { ::close(fd); };
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path.constData(), size_t(path.size()) + 1);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
  auto remainingMs = [&] {
    return int(std::chrono::duration_cast<std::chrono::milliseconds>(
                   deadline - std::chrono::steady_clock::now())
                   .count());
  };
  if (::connect(fd, reinterpret_cast<const sockaddr *>(&addr), sizeof(addr)) <
      0) {
    if (errno != EINPROGRESS) {
      closeFd();
      return false;
    }
    const int ms = remainingMs();
    pollfd pfd{fd, POLLOUT, 0};
    if (ms <= 0 || ::poll(&pfd, 1, ms) <= 0) {
      closeFd();
      return false;
    }
    int err = 0;
    socklen_t len = sizeof(err);
    if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
      closeFd();
      return false;
    }
  }
  qsizetype sent = 0;
  while (sent < request.size()) {
    const ssize_t n =
        ::send(fd, request.constData() + sent, size_t(request.size() - sent),
               MSG_NOSIGNAL);
    if (n > 0) {
      sent += n;
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      const int ms = remainingMs();
      pollfd pfd{fd, POLLOUT, 0};
      if (ms <= 0 || ::poll(&pfd, 1, ms) <= 0) {
        closeFd();
        return false;
      }
      continue;
    }
    closeFd();
    return false;
  }
  out.clear();
  char buf[16384];
  while (true) {
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n > 0) {
      out.append(buf, qsizetype(n));
      continue;
    }
    if (n == 0) {
      closeFd();
      return !out.isEmpty();
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      const int ms = remainingMs();
      pollfd pfd{fd, POLLIN, 0};
      if (ms <= 0 || ::poll(&pfd, 1, ms) <= 0) {
        closeFd();
        return false;
      }
      continue;
    }
    closeFd();
    return false;
  }
}

QRectF rect(const QJsonArray &point, const QJsonArray &size) {
  if (point.size() != 2 || size.size() != 2)
    return {};
  return {point[0].toDouble(), point[1].toDouble(), size[0].toDouble(),
          size[1].toDouble()};
}
}

QByteArray WindowTargets::hyprlandQuery(const QByteArray &socketRequest,
                                        const QStringList &hyprctlArgs,
                                        int timeoutMs) {
  QByteArray out;
  if (!socketRequest.isEmpty() &&
      queryHyprlandSocket(socketRequest, timeoutMs, out))
    return out;
  QProcess process;
  process.start("hyprctl", hyprctlArgs);
  if (!process.waitForFinished(timeoutMs)) {
    process.kill();
    process.waitForFinished(100);
    return {};
  }
  return process.exitCode() == 0 ? process.readAllStandardOutput()
                                 : QByteArray();
}

QVariantList WindowTargets::fromHyprland(const QJsonArray &monitors,
                                         const QJsonArray &clients,
                                         const QStringList &requested) {
  struct Monitor { QString name; int id; QRectF bounds; int workspace; };
  QList<Monitor> outputs;
  for (const auto &value : monitors) {
    const auto m = value.toObject();
    const QString name = m.value("name").toString();
    if (!requested.contains(name))
      continue;
    // Hyprland reports output width/height in physical pixels, while x/y and
    // client at/size use logical coordinates. Match the selection overlay.
    const double scale = m.value("scale").toDouble(1);
    int width = m.value("width").toInt();
    int height = m.value("height").toInt();
    if (m.value("transform").toInt() % 2)
      std::swap(width, height);
    if (scale <= 0)
      continue;
    const QRectF bounds(m.value("x").toDouble(), m.value("y").toDouble(),
                        qRound(width / scale), qRound(height / scale));
    if (bounds.width() > 0 && bounds.height() > 0)
      outputs << Monitor{name, m.value("id").toInt(-1), bounds,
                         m.value("activeWorkspace").toObject().value("id").toInt()};
  }
  struct Ranked { int focus; QVariantMap target; };
  QList<Ranked> ranked;
  for (const auto &value : clients) {
    const auto c = value.toObject();
    if (!c.value("mapped").toBool() || c.value("hidden").toBool() ||
        !c.value("visible").toBool())
      continue;
    const QRectF window = rect(c.value("at").toArray(), c.value("size").toArray());
    if (window.width() < 24 || window.height() < 24)
      continue;
    for (const auto &m : outputs) {
      if (c.value("monitor").toInt(-1) != m.id ||
          (!c.value("pinned").toBool() &&
           c.value("workspace").toObject().value("id").toInt() != m.workspace))
        continue;
      const QRectF shown = window.intersected(m.bounds);
      if (shown.width() < 24 || shown.height() < 24)
        continue;
      ranked << Ranked{c.value("focusHistoryID").toInt(1000000),
                       {{"monitor", m.name},
                        {"x", (shown.x() - m.bounds.x()) / m.bounds.width()},
                        {"y", (shown.y() - m.bounds.y()) / m.bounds.height()},
                        {"w", shown.width() / m.bounds.width()},
                        {"h", shown.height() / m.bounds.height()}}};
    }
  }
  std::stable_sort(ranked.begin(), ranked.end(),
                   [](const Ranked &a, const Ranked &b) { return a.focus < b.focus; });
  QVariantList targets;
  for (const auto &item : ranked)
    targets << item.target;
  return targets;
}

QStringList WindowTargets::dark(const QJsonArray &monitors) {
  QStringList dark;
  for (const auto &value : monitors) {
    const auto m = value.toObject();
    if (!m.value("dpmsStatus").toBool(true))
      dark << m.value("name").toString();
  }
  return dark;
}

QStringList WindowTargets::awake(const QJsonArray &monitors,
                                 const QStringList &requested) {
  const QStringList dark = WindowTargets::dark(monitors);
  QStringList result;
  for (const auto &name : requested)
    if (!dark.contains(name))
      result << name;
  return result.isEmpty() ? requested : result;
}
