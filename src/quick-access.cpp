#include "quick-access.hpp"
#include "marks.hpp"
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
#include <QSaveFile>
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

bool writePngBytesAtomically(const QString &path, const QByteArray &png,
                             QString &error) {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    error = file.errorString();
    return false;
  }
  if (file.write(png) != png.size() || !file.commit()) {
    error = file.errorString();
    return false;
  }
  return true;
}
} // namespace

QuickAccessController::QuickAccessController(ImageStore *store, QObject *parent)
    : QObject(parent), m_store(store) {
  m_dismissTimer.setSingleShot(true);
  connect(&m_dismissTimer, &QTimer::timeout, this,
          &QuickAccessController::dismiss);
}

QuickAccessController::~QuickAccessController() {
  cancelCopyProcess();
  stopSecretScan();
  cleanupOwnedRuntimeFile();
  if (m_window) {
    m_window->hide();
    m_window->destroy();
    delete m_window;
  }
}

void QuickAccessController::cancelCopyProcess() {
  if (!m_copyProcess)
    return;
  QProcess *proc = m_copyProcess;
  m_copyProcess = nullptr;
  proc->disconnect(this);
  if (proc->state() != QProcess::NotRunning) {
    proc->kill();
    proc->waitForFinished(500);
  }
  proc->deleteLater();
}

void QuickAccessController::cleanupOwnedRuntimeFile() {
  if (!m_ownedRuntimeFile.isEmpty()) {
    QFile::remove(m_ownedRuntimeFile);
    m_ownedRuntimeFile.clear();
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
  const QRectF crop = Frame::cropBounds(m_snapshot.edits);
  const QPointF tolerance(1. / std::max(1, m_snapshot.original.width()),
                          1. / std::max(1, m_snapshot.original.height()));
  for (const QRectF &secret : m_snapshot.secrets) {
    if (!crop.intersects(secret))
      continue;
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

void QuickAccessController::loadInitialAsync() {
  m_pngBytes.clear();
  m_preview = {};
  m_busy = true;
  const int generation = ++m_renderGeneration;

  struct InitResult {
    QImage preview;
    QByteArray png;
    QString error;
  };
  const Studio::Snapshot snap = m_snapshot;
  auto *watcher = new QFutureWatcher<InitResult>(this);
  connect(watcher, &QFutureWatcher<InitResult>::finished, this,
          [this, watcher, generation] {
            const InitResult r = watcher->result();
            watcher->deleteLater();
            if (generation != m_renderGeneration || !m_active)
              return;
            m_busy = false;
            if (!r.error.isEmpty()) {
              m_statusNote = r.error;
            } else {
              m_pngBytes = r.png;
              m_preview = r.preview;
              if (!m_snapshot.saved && !m_pngBytes.isEmpty()) {
                const QString unique = Studio::writeRuntimeCopyPng(m_pngBytes);
                if (!unique.isEmpty()) {
                  cleanupOwnedRuntimeFile();
                  m_ownedRuntimeFile = unique;
                  m_snapshot.filePath = unique;
                } else {
                  m_snapshot.filePath.clear();
                }
              }
              if (m_store && !m_preview.isNull()) {
                m_store->put("quickcard", m_preview);
                ++m_revision;
              }
            }
            updateTimer();
            emit changed();
          });
  watcher->setFuture(QtConcurrent::run([snap] {
    InitResult r;
    if (!snap.filePath.isEmpty()) {
      QFile f(snap.filePath);
      if (f.open(QIODevice::ReadOnly)) {
        r.png = f.readAll();
        QImage img;
        if (img.loadFromData(r.png, "PNG"))
          r.preview = img.scaled(480, 320, Qt::KeepAspectRatio,
                                 Qt::SmoothTransformation);
      }
    }
    if (r.preview.isNull() && !snap.original.isNull()) {
      QString renderError;
      const QImage edited =
          Frame::applyEdits(snap.original, snap.edits, true, &renderError);
      const QImage composed =
          edited.isNull() ? QImage{} : Frame::compose(edited, snap.options);
      if (composed.isNull()) {
        r.error = renderError.isEmpty() ? "Could not preview screenshot."
                                        : renderError;
        return r;
      }
      r.preview = composed.scaled(480, 320, Qt::KeepAspectRatio,
                                  Qt::SmoothTransformation);
      r.png.clear();
      QBuffer buf(&r.png);
      buf.open(QIODevice::WriteOnly);
      QImageWriter writer(&buf, "png");
      writer.setCompression(6);
      if (!writer.write(composed))
        r.png.clear();
    }
    return r;
  }));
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
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setExclusiveZone(0);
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
  cancelCopyProcess();
  stopSecretScan();
  cleanupOwnedRuntimeFile();
  ++m_renderGeneration;
  m_snapshot = snapshot;
  m_busy = false;
  m_scanning = false;
  m_privacyPending = false;
  m_hovered = false;
  m_dragging = false;
  m_draggedRuntimeFile = false;
  m_statusNote.clear();

  if (m_engine) {
    if (!ensureWindow(snapshot.monitor, snapshot.sourceArea))
      return false;
  }
  m_active = true;
  if (m_window)
    m_window->show();
  loadInitialAsync();
  if (!m_snapshot.textRead)
    startSecretScan();
  updateTimer();
  emit changed();
  return true;
}

void QuickAccessController::dismiss() {
  cancelCopyProcess();
  stopSecretScan();
  ++m_renderGeneration;
  m_dismissTimer.stop();
  const bool wasActive = m_active;
  m_active = false;
  m_busy = false;
  m_scanning = false;
  m_privacyPending = false;
  m_hovered = false;
  m_dragging = false;
  m_statusNote.clear();
  m_pngBytes.clear();
  m_preview = {};
  m_snapshot = {};
  if (m_draggedRuntimeFile) {
    // Keep the dragged runtime file under the bounded cache policy so
    // deferred URI-only drop targets can still open it after card dismiss.
    m_ownedRuntimeFile.clear();
    m_draggedRuntimeFile = false;
  } else {
    cleanupOwnedRuntimeFile();
  }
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
  if (!m_active || m_hovered || m_dragging || m_busy || m_scanning) {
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
  Studio::Snapshot candidate = m_snapshot;
  candidate.options.style = clamped;
  const QString name = Frame::styleNames().at(clamped);
  renderCandidate(candidate, true, false, QString("Updated to %1.").arg(name));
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
  const int remaining = std::max(0, MarkDocument::MaxEdits - int(m_snapshot.edits.size()));
  if (remaining == 0) {
    m_statusNote = "Mark limit reached. Open Edit to redact manually.";
    updateTimer();
    emit changed();
    return;
  }
  Studio::Snapshot candidate = m_snapshot;
  const int added = std::min(int(open.size()), remaining);
  for (int i = 0; i < added; ++i) {
    const QRectF inside = open[i].normalized().intersected(QRectF(0, 0, 1, 1));
    candidate.edits.append(
        Frame::Edit{"redact", inside.topLeft(), inside.bottomRight()});
  }
  const QString note =
      added == 1
          ? "Hid 1 possible secret. OCR can miss some; check before sharing."
          : QString("Hid %1 possible secrets. OCR can miss some; check before sharing.")
                .arg(added);
  renderCandidate(candidate, true, true, note);
}

void QuickAccessController::commitPublished(const Studio::Snapshot &candidate,
                                            const QByteArray &png,
                                            const QImage &preview,
                                            const QString &newFilePath,
                                            bool isPrivacyUpdate,
                                            const QString &successNote) {
  const bool hadTextRead = m_snapshot.textRead;
  const QVector<QRectF> latestSecrets = m_snapshot.secrets;
  m_snapshot = candidate;
  if (hadTextRead && !candidate.textRead) {
    m_snapshot.textRead = true;
    m_snapshot.secrets = latestSecrets;
  }
  m_snapshot.filePath = newFilePath;
  m_pngBytes = png;
  m_preview = preview;
  m_busy = false;
  m_privacyPending = false;
  m_statusNote = successNote;
  if (!m_snapshot.saved) {
    if (!m_ownedRuntimeFile.isEmpty() && m_ownedRuntimeFile != newFilePath &&
        (isPrivacyUpdate || !m_draggedRuntimeFile))
      QFile::remove(m_ownedRuntimeFile);
    m_ownedRuntimeFile = newFilePath;
    m_draggedRuntimeFile = false;
  }
  if (isPrivacyUpdate)
    Studio::purgeRuntimeCopyPngs(m_snapshot.saved ? QString() : newFilePath);
  if (m_store && !m_preview.isNull()) {
    m_store->put("quickcard", m_preview);
    ++m_revision;
  }
  if (m_syncDraftHandler && !m_syncDraftHandler(m_snapshot)) {
    if (isPrivacyUpdate)
      m_statusNote = m_statusNote.isEmpty()
                         ? "Redacted copy saved, but editable draft could not be updated."
                         : m_statusNote + " Editable draft could not be updated.";
  }
  emit snapshotUpdated(m_snapshot);
  updateTimer();
  emit changed();
}

void QuickAccessController::renderCandidate(const Studio::Snapshot &candidate,
                                            bool reCopy, bool isPrivacyUpdate,
                                            const QString &successNote) {
  cancelCopyProcess();
  m_busy = true;
  if (isPrivacyUpdate)
    m_privacyPending = true;
  m_statusNote.clear();
  m_dismissTimer.stop();
  const int generation = ++m_renderGeneration;
  emit changed();

  struct RenderResult {
    QImage preview;
    QByteArray png;
    QString error;
  };
  auto *watcher = new QFutureWatcher<RenderResult>(this);
  connect(watcher, &QFutureWatcher<RenderResult>::finished, this,
          [this, watcher, generation, candidate, reCopy, isPrivacyUpdate,
           successNote] {
            const RenderResult r = watcher->result();
            watcher->deleteLater();
            // Generation guard runs BEFORE any clipboard or filesystem side
            // effects so dismissed/superseded cards can never overwrite newer
            // clipboard contents or files.
            if (generation != m_renderGeneration || !m_active)
              return;
            auto fail = [this, isPrivacyUpdate](const QString &err) {
              m_busy = false;
              m_privacyPending = false;
              m_statusNote = err;
              if (isPrivacyUpdate) {
                // Never allow dragging stale unredacted bytes or URI after a
                // failed privacy update.
                m_pngBytes.clear();
                if (!m_snapshot.saved) {
                  cleanupOwnedRuntimeFile();
                  m_snapshot.filePath.clear();
                }
              }
              updateTimer();
              emit changed();
            };
            if (!r.error.isEmpty() || r.png.isEmpty()) {
              fail(r.error.isEmpty() ? "Could not render screenshot." : r.error);
              return;
            }
            // Write the saved/runtime file ONLY after clipboard copy succeeds
            // so a clipboard failure never leaves a half-committed file on disk.
            auto writeAndCommit = [this, candidate, r, isPrivacyUpdate,
                                   successNote, fail]() {
              QString newPath;
              if (candidate.saved && !candidate.filePath.isEmpty()) {
                QString writeErr;
                if (!writePngBytesAtomically(candidate.filePath, r.png, writeErr)) {
                  fail(writeErr.isEmpty() ? "Could not update saved file." : writeErr);
                  return;
                }
                newPath = candidate.filePath;
              } else {
                newPath = Studio::writeRuntimeCopyPng(r.png);
                if (newPath.isEmpty()) {
                  fail("Could not prepare screenshot file for drag-and-drop.");
                  return;
                }
              }
              commitPublished(candidate, r.png, r.preview, newPath,
                              isPrivacyUpdate, successNote);
            };
            if (!reCopy) {
              writeAndCommit();
              return;
            }
            if (m_copyHandler) {
              QString copyErr;
              if (!m_copyHandler(r.png, copyErr)) {
                fail(copyErr.isEmpty() ? "Could not update clipboard." : copyErr);
                return;
              }
              writeAndCommit();
              return;
            }
            auto *proc = new QProcess(this);
            m_copyProcess = proc;
            connect(proc, &QProcess::finished, this,
                    [this, proc, generation, writeAndCommit, fail](
                        int code, QProcess::ExitStatus status) {
                      if (m_copyProcess == proc)
                        m_copyProcess = nullptr;
                      proc->deleteLater();
                      if (generation != m_renderGeneration || !m_active)
                        return;
                      if (status != QProcess::NormalExit || code != 0) {
                        fail("wl-copy could not update the clipboard.");
                        return;
                      }
                      writeAndCommit();
                    });
            connect(proc, &QProcess::errorOccurred, this,
                    [this, proc, generation, fail](QProcess::ProcessError err) {
                      if (err != QProcess::FailedToStart)
                        return;
                      if (m_copyProcess == proc)
                        m_copyProcess = nullptr;
                      proc->deleteLater();
                      if (generation != m_renderGeneration || !m_active)
                        return;
                      fail("Could not start wl-copy.");
                    });
            proc->start("wl-copy", {"--type", "image/png"});
            proc->write(r.png);
            proc->closeWriteChannel();
            QTimer::singleShot(10000, proc, [proc] {
              if (proc->state() != QProcess::NotRunning)
                proc->kill();
            });
          });
  // Worker thread ONLY renders and encodes PNG bytes; no side effects here.
  watcher->setFuture(QtConcurrent::run([candidate] {
    RenderResult r;
    QString renderError;
    const QImage edited =
        Frame::applyEdits(candidate.original, candidate.edits, true, &renderError);
    if (edited.isNull()) {
      r.error = renderError.isEmpty() ? "Could not render screenshot." : renderError;
      return r;
    }
    const QImage composed = Frame::compose(edited, candidate.options);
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
      r.png.clear();
      return r;
    }
    return r;
  }));
}

void QuickAccessController::stopSecretScan() {
  if (m_scanCancel)
    m_scanCancel->store(true);
  m_scanCancel.reset();
  m_scanning = false;
  ++m_scanGeneration;
}

void QuickAccessController::startSecretScan() {
  stopSecretScan();
  static const bool installed = Ocr::available();
  if (!installed || m_snapshot.original.isNull())
    return;
  m_scanning = true;
  m_scanCancel = std::make_shared<std::atomic_bool>(false);
  const int generation = m_scanGeneration;
  const QRect crop =
      Frame::cropPixels(m_snapshot.original.size(), m_snapshot.edits);
  const QSize fullSize = m_snapshot.original.size();
  const QImage scanImage =
      crop.isEmpty() || crop == QRect(QPoint(), fullSize)
          ? m_snapshot.original
          : m_snapshot.original.copy(crop);
  const QPoint cropOrigin =
      crop.isEmpty() ? QPoint(0, 0) : crop.topLeft();
  auto *watcher = new QFutureWatcher<QVector<QRectF>>(this);
  connect(watcher, &QFutureWatcher<QVector<QRectF>>::finished, this,
          [this, watcher, generation] {
            const QVector<QRectF> found = watcher->result();
            watcher->deleteLater();
            if (generation != m_scanGeneration || !m_active)
              return;
            m_scanning = false;
            m_snapshot.textRead = true;
            m_snapshot.secrets = found;
            updateTimer();
            emit changed();
          });
  watcher->setFuture(QtConcurrent::run(
      [scanImage, cropOrigin, fullSize, cancel = m_scanCancel] {
        QVector<QRectF> secrets;
        const auto words = Ocr::read(scanImage, cancel.get());
        if (!words || fullSize.isEmpty())
          return secrets;
        for (const QRect &found : Ocr::findSecrets(*words)) {
          const double grow = 3 + found.height() * 0.15;
          const QRectF area =
              QRectF(found.translated(cropOrigin))
                  .adjusted(-grow, -grow, grow, grow);
          secrets << QRectF(area.x() / fullSize.width(),
                            area.y() / fullSize.height(),
                            area.width() / fullSize.width(),
                            area.height() / fullSize.height())
                         .intersected(QRectF(0, 0, 1, 1));
        }
        return secrets;
      }));
}

void QuickAccessController::edit() {
  if (!m_active || m_privacyPending)
    return;
  const Studio::Snapshot snap = m_snapshot;
  if (m_editHandler) {
    if (!m_editHandler(snap)) {
      m_statusNote = "Could not open the editor right now.";
      updateTimer();
      emit changed();
      return;
    }
    dismiss();
    return;
  }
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

void QuickAccessController::pinInteractive() {
  const bool shift =
      (QGuiApplication::keyboardModifiers() & Qt::ShiftModifier) != 0;
  pin(shift);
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
  if (!m_active || m_busy || m_privacyPending || m_dragging || !sourceItem)
    return;
  if (m_pngBytes.isEmpty())
    return;
  m_dragging = true;
  m_dismissTimer.stop();
  emit changed();

  auto *mime = new QMimeData;
  if (!m_snapshot.filePath.isEmpty() && QFileInfo::exists(m_snapshot.filePath)) {
    mime->setUrls({QUrl::fromLocalFile(m_snapshot.filePath)});
    if (!m_snapshot.saved && m_snapshot.filePath == m_ownedRuntimeFile)
      m_draggedRuntimeFile = true;
  }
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
