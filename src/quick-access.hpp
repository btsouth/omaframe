#pragma once
#include "studio.hpp"
#include <QByteArray>
#include <QObject>
#include <QProcess>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

/** Floating post-capture Finish Card: a short-lived, non-focus-stealing corner
 *  overlay showing the finished screenshot with drag-out, quick finish cycling,
 *  secret hiding, Pin, Edit and Trash actions. */
class QuickAccessController final : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool active READ active NOTIFY changed)
  Q_PROPERTY(bool busy READ busy NOTIFY changed)
  Q_PROPERTY(bool saved READ saved NOTIFY changed)
  Q_PROPERTY(int style READ style NOTIFY changed)
  Q_PROPERTY(QString styleName READ styleName NOTIFY changed)
  Q_PROPERTY(QStringList styles READ styles CONSTANT)
  Q_PROPERTY(QString filePath READ filePath NOTIFY changed)
  Q_PROPERTY(QString summary READ summary NOTIFY changed)
  Q_PROPERTY(QString statusNote READ statusNote NOTIFY changed)
  Q_PROPERTY(int secretCount READ secretCount NOTIFY changed)
  Q_PROPERTY(int revision READ revision NOTIFY changed)
  Q_PROPERTY(bool hovered READ hovered WRITE setHovered NOTIFY changed)
  Q_PROPERTY(bool dragging READ dragging NOTIFY changed)
public:
  static constexpr int DefaultDurationMs = 7000;
  static constexpr int SecretDurationMs = 12000;

  explicit QuickAccessController(ImageStore *store, QObject *parent = nullptr);
  ~QuickAccessController() override;

  void setEngine(QQmlEngine *engine) { m_engine = engine; }
  void setEditHandler(std::function<bool(const Studio::Snapshot &)> handler) {
    m_editHandler = std::move(handler);
  }
  /** Optional override for tests to inject clipboard copy behavior without
   *  spawning wl-copy. */
  void setCopyHandler(
      std::function<bool(const QByteArray &, QString &)> handler) {
    m_copyHandler = std::move(handler);
  }
  void setSyncDraftHandler(
      std::function<bool(const Studio::Snapshot &)> handler) {
    m_syncDraftHandler = std::move(handler);
  }

  bool active() const { return m_active; }
  bool busy() const { return m_busy; }
  bool saved() const { return m_snapshot.saved; }
  int style() const { return m_snapshot.options.style; }
  QString styleName() const;
  QStringList styles() const { return Frame::styleNames(); }
  QString filePath() const { return m_snapshot.filePath; }
  QString summary() const;
  QString statusNote() const { return m_statusNote; }
  int secretCount() const;
  int revision() const { return m_revision; }
  bool hovered() const { return m_hovered; }
  bool dragging() const { return m_dragging; }

  /** Presents the card for a just-finished screenshot. Returns false if no
   *  overlay window could be created (caller should fall back to notification). */
  bool show(const Studio::Snapshot &snapshot);
  /** Immediately hides the card and cancels any pending work. */
  Q_INVOKABLE void dismiss();

  void setHovered(bool hovered);
  Q_INVOKABLE void selectStyle(int style);
  Q_INVOKABLE void cycleStyle(int delta);
  Q_INVOKABLE void hideSecrets();
  Q_INVOKABLE void edit();
  Q_INVOKABLE void pin(bool withFinish = false);
  Q_INVOKABLE void pinInteractive();
  Q_INVOKABLE void trash();
  Q_INVOKABLE void startDrag(QQuickItem *sourceItem);

signals:
  void changed();
  void dismissed();
  void editRequested(const Studio::Snapshot &snapshot);
  void pinRequested(const Studio::Snapshot &snapshot, bool withFinish);
  void snapshotUpdated(const Studio::Snapshot &snapshot);
  void trashed(const QString &path);

private:
  bool ensureWindow(const QString &monitorName, const QRectF &sourceArea);
  void updateTimer();
  void loadInitialAsync();
  void renderCandidate(const Studio::Snapshot &candidate, bool reCopy,
                       bool isPrivacyUpdate, const QString &successNote);
  void commitPublished(const Studio::Snapshot &candidate,
                       const QByteArray &png, const QImage &preview,
                       const QString &newFilePath, bool isPrivacyUpdate,
                       const QString &successNote);
  void cancelCopyProcess();
  void startSecretScan();
  void stopSecretScan();
  QVector<QRectF> uncoveredSecrets() const;
  void cleanupOwnedRuntimeFile();

  ImageStore *m_store = nullptr;
  QQmlEngine *m_engine = nullptr;
  QQuickWindow *m_window = nullptr;
  std::function<bool(const Studio::Snapshot &)> m_editHandler;
  std::function<bool(const QByteArray &, QString &)> m_copyHandler;
  std::function<bool(const Studio::Snapshot &)> m_syncDraftHandler;
  Studio::Snapshot m_snapshot;
  QByteArray m_pngBytes;
  QImage m_preview;
  QString m_ownedRuntimeFile;
  QString m_statusNote;
  QTimer m_dismissTimer;
  QProcess *m_copyProcess = nullptr;
  int m_revision = 0;
  int m_renderGeneration = 0;
  int m_scanGeneration = 0;
  std::shared_ptr<std::atomic_bool> m_scanCancel;
  bool m_active = false;
  bool m_busy = false;
  bool m_scanning = false;
  bool m_privacyPending = false;
  bool m_hovered = false;
  bool m_dragging = false;
  bool m_draggedRuntimeFile = false;
};
