#include "quick-access.hpp"
#include <LayerShellQt/Window>
#include <QBuffer>
#include <QDir>
#include <QDrag>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QImageWriter>
#include <QMimeData>
#include <QPixmap>
#include <QQmlComponent>
#include <QScreen>
#include <QUrl>
#include <QtConcurrent>
#include <algorithm>

namespace {
QScreen *screenNamed(const QString &name) {
  for (QScreen *s : QGuiApplication::screens())
    if (s->name() == name)
      return s;
  return QGuiApplication::primaryScreen();
}
} // namespace

QuickAccessController::QuickAccessController(ImageStore *store, QObject *parent)
    : QObject(parent), m_store(store) {
  m_dismissTimer.setSingleShot(true);
  connect(&m_dismissTimer, &QTimer::timeout, this,
          &QuickAccessController::dismiss);
}

QuickAccessController::~QuickAccessController() {
  stopSecretScan();
  if (m_window) {
    m_window->hide();
    m_window->destroy();
    delete m_window;
  }
}

QString QuickAccessController::styleName() const {
  const QStringList names = Frame::styleNames();
  const int idx = std::clamp(m_snapshot.options.style, 0, int(names.size()) - 1);
  return names[idx];
}

QString QuickAccessController::summary() const {
  if (!m_active)
    return {};
  if (m_snapshot.saved && !m_snapshot.filePath.isEmpty()) {
    const QString folder =
        QFileInfo(m_snapshot.filePath).absolutePath().replace(QDir::homePath(), "~");
    return QString("Saved in %1 · %2").arg(folder, styleName());
  }
  return QString("Copied to clipboard · %1").arg(styleName());
}

QVector<QRectF> QuickAccessController::uncoveredSecrets() const {
  QVector<QRectF> open;
  if (m_snapshot.original.isNull())
    return open;
  const QPointF tolerance(1. / std::max(1, m_snapshot.original.width()),
                          1. / std::max(1, m_snapshot.original.height()));
  for (const QRectF &secret : m_snapshot.secrets) {
    const bool hidden = std::any_of(
        m_snapshot.edits.cbegin(), m_snapshot.edits.cend(),
        [&](const Frame::Edit &e) {
          if (e.type != "redact")
            return false;
          const QRectF cover = QRectF(e.from, e.to).normalized();
          return cover
              .adjusted(-tolerance.x(), -tolerance.y(), tolerance.x(),
                        tolerance.y())
              .contains(secret);
        });
    if (!hidden)
      open << secret;
  }
  return open;
}

int QuickAccessController::secretCount() const {
  return uncoveredSecrets().size();
}

void QuickAccessController::loadCurrentPng() {
  m_pngBytes.clear();
  m_preview = {};
  if (!m_snapshot.filePath.isEmpty()) {
    QFile f(m_snapshot.filePath);
    if (f.open(QIODevice::ReadOnly)) {
      m_pngBytes = f.readAll();
      QImage img;
      if (img.loadFromData(m_pngBytes, "PNG"))
        m_preview = img.scaled(480, 320, Qt::KeepAspectRatio,
                               Qt::SmoothTransformation);
    }
  }
  if (m_preview.isNull() && !m_snapshot.original.isNull()) {
    const QImage edited = Frame::applyEdits(m_snapshot.original, m_snapshot.edits);
    const QImage composed = Frame::compose(edited, m_snapshot.options);
    if (!composed.isNull()) {
      m_preview = composed.scaled(480, 320, Qt::KeepAspectRatio,
                                  Qt::SmoothTransformation);
      QBuffer buf(&m_pngBytes);
      buf.open(QIODevice::WriteOnly);
      QImageWriter writer(&buf, "png");
      writer.setCompression(6);
      writer.write(composed);
    }
  }
  // Clipboard-only captures get a unique immutable runtime PNG so drag-out
  // URIs never collide with a subsequent notification preview or copy.
  if (!m_snapshot.saved && !m_pngBytes.isEmpty()) {
    const QString unique = Studio::writeRuntimeCopyPng(m_pngBytes);
    if (!unique.isEmpty())
      m_snapshot.filePath = unique;
  }
  if (m_store && !m_preview.isNull()) {
    m_store->put("quickcard", m_preview);
    ++m_revision;
  }
}

bool QuickAccessController::ensureWindow(const QString &monitorName,
                                         const QRectF &sourceArea) {
  if (!m_engine)
    return false;
  if (!m_window) {
    QQmlComponent component(m_engine, QUrl("qrc:/qml/FinishCard.qml"));
    m_window = qobject_cast<QQuickWindow *>(component.create());
    if (!m_window) {
      qWarning("Could not create FinishCard window: %s",
               qPrintable(component.errorString()));
      return false;
    }
    auto *layer = LayerShellQt::Window::get(m_window);
    layer->setScope("omaframe-finish-card");
    layer->setLayer(LayerShellQt::Window::LayerTop);
    layer->setExclusiveZone(-1);
    layer->setKeyboardInteractivity(
        LayerShellQt::Window::KeyboardInteractivityNone);
  }
  auto *layer = LayerShellQt::Window::get(m_window);
  if (QScreen *screen = screenNamed(monitorName)) {
    m_window->setScreen(screen);
    layer->setScreen(screen);
  }
  // Place in the corner opposite the captured region so the card doesn't sit
  // on top of what the user just captured.
  const bool inBottomRight =
      !sourceArea.isEmpty() && sourceArea.center().x() > 0.55 &&
      sourceArea.center().y() > 0.55;
  const auto anchor = inBottomRight
                          ? (LayerShellQt::Window::AnchorTop |
                             LayerShellQt::Window::AnchorRight)
                          : (LayerShellQt::Window::AnchorBottom |
                             LayerShellQt::Window::AnchorRight);
  layer->setAnchors(LayerShellQt::Window::Anchors::fromInt(anchor));
  layer->setMargins(QMargins(18, 18, 18, 18));
  return true;
}

bool QuickAccessController::show(const Studio::Snapshot &snapshot) {
  if (snapshot.original.isNull())
    return false;
  stopSecretScan();
  ++m_renderGeneration;
  m_snapshot = snapshot;
  m_busy = false;
  m_hovered = false;
  m_dragging = false;
  m_statusNote.clear();
  loadCurrentPng();

  if (m_engine) {
    if (!ensureWindow(snapshot.monitor, snapshot.sourceArea))
      return false;
  }
  m_active = true;
  if (m_window)
    m_window->show();
  if (!m_snapshot.textRead)
    startSecretScan();
  updateTimer();
  emit changed();
  return true;
}

void QuickAccessController::dismiss() {
  stopSecretScan();
  ++m_renderGeneration;
  m_dismissTimer.stop();
  const bool wasActive = m_active;
  m_active = false;
  m_busy = false;
  m_hovered = false;
  m_dragging = false;
  m_statusNote.clear();
  m_pngBytes.clear();
  m_preview = {};
  m_snapshot = {};
  if (m_window)
    m_window->hide();
  if (wasActive) {
    emit changed();
    emit dismissed();
  }
}

void QuickAccessController::setHovered(bool hovered) {
  if (m_hovered == hovered)
    return;
  m_hovered = hovered;
  updateTimer();
  emit changed();
}

void QuickAccessController::updateTimer() {
  if (!m_active || m_hovered || m_dragging || m_busy) {
    m_dismissTimer.stop();
    return;
  }
  m_dismissTimer.start(secretCount() > 0 ? SecretDurationMs : DefaultDurationMs);
}

void QuickAccessController::selectStyle(int style) {
  if (!m_active || m_busy)
    return;
  const int clamped = std::clamp(style, 0, int(Frame::styleNames().size()) - 1);
  if (clamped == m_snapshot.options.style)
    return;
  m_snapshot.options.style = clamped;
  renderAndApply(true);
}

void QuickAccessController::cycleStyle(int delta) {
  if (!m_active || m_busy || delta == 0)
    return;
  const int count = int(Frame::styleNames().size());
  const int next = ((m_snapshot.options.style + delta) % count + count) % count;
  selectStyle(next);
}

void QuickAccessController::hideSecrets() {
  if (!m_active || m_busy)
    return;
  const QVector<QRectF> open = uncoveredSecrets();
  if (open.isEmpty())
    return;
  for (const QRectF &area : open) {
    const QRectF inside = area.normalized().intersected(QRectF(0, 0, 1, 1));
    m_snapshot.edits.append(
        Frame::Edit{"redact", inside.topLeft(), inside.bottomRight()});
  }
  m_statusNote = open.size() == 1 ? "Hid 1 possible secret."
                                  : QString("Hid %1 possible secrets.").arg(open.size());
  renderAndApply(true);
}

void QuickAccessController::renderAndApply(bool reCopy) {
  m_busy = true;
  m_dismissTimer.stop();
  const int generation = ++m_renderGeneration;
  emit changed();

  struct UpdateResult {
    QImage preview;
    QByteArray png;
    QString filePath;
    QString error;
  };
  const Studio::Snapshot snap = m_snapshot;
  auto *watcher = new QFutureWatcher<UpdateResult>(this);
  connect(watcher, &QFutureWatcher<UpdateResult>::finished, this,
          [this, watcher, generation] {
            const UpdateResult r = watcher->result();
            watcher->deleteLater();
            if (generation != m_renderGeneration || !m_active)
              return;
            m_busy = false;
            if (!r.error.isEmpty()) {
              m_statusNote = r.error;
            } else {
              m_pngBytes = r.png;
              m_preview = r.preview;
              if (!r.filePath.isEmpty())
                m_snapshot.filePath = r.filePath;
              if (m_store && !m_preview.isNull()) {
                m_store->put("quickcard", m_preview);
                ++m_revision;
              }
              if (m_statusNote.isEmpty())
                m_statusNote = QString("Updated to %1.").arg(styleName());
            }
            updateTimer();
            emit changed();
          });
  watcher->setFuture(QtConcurrent::run([snap, reCopy] {
    UpdateResult r;
    QString renderError;
    const QImage edited =
        Frame::applyEdits(snap.original, snap.edits, true, &renderError);
    if (edited.isNull()) {
      r.error = renderError.isEmpty() ? "Could not render screenshot." : renderError;
      return r;
    }
    const QImage composed = Frame::compose(edited, snap.options);
    if (composed.isNull()) {
      r.error = "Could not compose screenshot.";
      return r;
    }
    r.preview =
        composed.scaled(480, 320, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QBuffer buffer(&r.png);
    buffer.open(QIODevice::WriteOnly);
    QImageWriter writer(&buffer, "png");
    writer.setCompression(6);
    if (!writer.write(composed)) {
      r.error = writer.errorString();
      return r;
    }
    if (reCopy) {
      QString copyErr;
      if (!copyPngBytes(r.png, copyErr)) {
        r.error = copyErr;
        return r;
      }
    }
    if (snap.saved && !snap.filePath.isEmpty()) {
      QString writeErr;
      if (!writePng(snap.filePath, composed, writeErr)) {
        r.error = writeErr;
        return r;
      }
      r.filePath = snap.filePath;
    } else {
      r.filePath = Studio::writeRuntimeCopyPng(r.png);
    }
    return r;
  }));
}

void QuickAccessController::stopSecretScan() {
  if (m_scanCancel)
    m_scanCancel->store(true);
  m_scanCancel.reset();
  ++m_scanGeneration;
}

void QuickAccessController::startSecretScan() {
  stopSecretScan();
  static const bool installed = Ocr::available();
  if (!installed || m_snapshot.original.isNull())
    return;
  m_scanCancel = std::make_shared<std::atomic_bool>(false);
  const int generation = m_scanGeneration;
  auto *watcher = new QFutureWatcher<QVector<QRectF>>(this);
  connect(watcher, &QFutureWatcher<QVector<QRectF>>::finished, this,
          [this, watcher, generation] {
            const QVector<QRectF> found = watcher->result();
            watcher->deleteLater();
            if (generation != m_scanGeneration || !m_active)
              return;
            m_snapshot.textRead = true;
            m_snapshot.secrets = found;
            updateTimer();
            emit changed();
          });
  watcher->setFuture(QtConcurrent::run(
      [image = m_snapshot.original, cancel = m_scanCancel] {
        QVector<QRectF> secrets;
        const auto words = Ocr::read(image, cancel.get());
        if (!words)
          return secrets;
        const QSizeF size = image.size();
        for (const QRect &found : Ocr::findSecrets(*words)) {
          const double grow = 3 + found.height() * 0.15;
          const QRectF area = QRectF(found).adjusted(-grow, -grow, grow, grow);
          secrets << QRectF(area.x() / size.width(), area.y() / size.height(),
                            area.width() / size.width(),
                            area.height() / size.height())
                         .intersected(QRectF(0, 0, 1, 1));
        }
        return secrets;
      }));
}

void QuickAccessController::edit() {
  if (!m_active || m_busy)
    return;
  const Studio::Snapshot snap = m_snapshot;
  dismiss();
  emit editRequested(snap);
}

void QuickAccessController::pin(bool withFinish) {
  if (!m_active || m_busy)
    return;
  const Studio::Snapshot snap = m_snapshot;
  dismiss();
  emit pinRequested(snap, withFinish);
}

void QuickAccessController::trash() {
  if (!m_active || m_busy)
    return;
  const QString path = m_snapshot.filePath;
  if (m_snapshot.saved && !path.isEmpty() && QFileInfo::exists(path)) {
    if (!QFile::moveToTrash(path)) {
      m_statusNote = "Could not move the saved screenshot to Trash.";
      updateTimer();
      emit changed();
      return;
    }
    emit trashed(path);
  }
  dismiss();
}

void QuickAccessController::startDrag(QQuickItem *sourceItem) {
  if (!m_active || m_busy || m_dragging || !sourceItem)
    return;
  if (m_pngBytes.isEmpty() && m_snapshot.filePath.isEmpty())
    return;
  m_dragging = true;
  m_dismissTimer.stop();
  emit changed();

  auto *mime = new QMimeData;
  if (!m_snapshot.filePath.isEmpty() && QFileInfo::exists(m_snapshot.filePath))
    mime->setUrls({QUrl::fromLocalFile(m_snapshot.filePath)});
  if (!m_pngBytes.isEmpty())
    mime->setData("image/png", m_pngBytes);

  auto *drag = new QDrag(sourceItem);
  drag->setMimeData(mime);
  if (!m_preview.isNull())
    drag->setPixmap(QPixmap::fromImage(
        m_preview.scaled(160, 120, Qt::KeepAspectRatio,
                         Qt::SmoothTransformation)));
  drag->exec(Qt::CopyAction);

  m_dragging = false;
  updateTimer();
  emit changed();
}
