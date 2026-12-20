#pragma once
#include "arec-export.hpp"
#include "marks.hpp"
#include "pointer-telemetry.hpp"
#include <QFuture>
#include <QHash>
#include <QImage>
#include <QObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <atomic>
#include <memory>

class ImageStore;

/** Marks that hide what is under them. The rest (arrows, boxes, labels and
 *  steps) are pictures laid over the video. */
bool hidesVideo(const Frame::Edit &edit);
bool pointsInVideo(const Frame::Edit &edit);
/** A picture of one pointing mark laid over the video: which FFmpeg input it
 *  is, where it goes in the frame, and when it shows. */
struct VideoOverlay {
  int input = 0;
  QRect area;
  double start = 0, end = -1;
};
/** Mark `index` drawn alone on a clear frame of `size`, cut down to the
 *  pixels it covers. `area` gets where they go. A step keeps its number in
 *  the clip. Null when there is nothing to draw. */
QImage renderVideoMark(const QVector<Frame::Edit> &edits, int index, QSize size,
                       QRect *area);
/** FFmpeg filters that burn marks into video frames of `size`, reading the
 *  stream `input` and writing `output`: blur and redaction first, then the
 *  `overlays`, so an arrow over a blurred area stays sharp. `offset` is
 *  subtracted from the marks' times, for input that starts that many seconds
 *  into the source. Empty when no mark shows in the input. */
QStringList videoMarkFilters(const QVector<Frame::Edit> &edits, QSize size,
                             double offset, const QString &input,
                             const QString &output,
                             const QVector<VideoOverlay> &overlays = {});

class Video : public QObject {
  Q_OBJECT
  Q_PROPERTY(QUrl source READ source NOTIFY changed)
  Q_PROPERTY(QString name READ name NOTIFY changed)
  Q_PROPERTY(QString dimensions READ dimensions NOTIFY changed)
  Q_PROPERTY(double duration READ duration NOTIFY changed)
  Q_PROPERTY(QString status READ status NOTIFY changed)
  Q_PROPERTY(QString outputDirectory READ outputDirectory NOTIFY changed)
  Q_PROPERTY(QString savedPath READ savedPath NOTIFY changed)
  Q_PROPERTY(bool busy READ busy NOTIFY changed)
  Q_PROPERTY(bool exporting READ exporting NOTIFY changed)
  Q_PROPERTY(double progress READ progress NOTIFY changed)
  Q_PROPERTY(int audioTracks READ audioTracks NOTIFY changed)
  /** Evenly spaced frames for the timeline, as file URLs; empty until ready. */
  Q_PROPERTY(QStringList thumbnails READ thumbnails NOTIFY changed)
  /** True while the timeline frames are being made. */
  Q_PROPERTY(bool thumbnailsLoading READ thumbnailsLoading NOTIFY changed)
  /** The saved clip's file name and a short "9.0 s · 8.1 MB" summary. */
  Q_PROPERTY(QString savedName READ savedName NOTIFY changed)
  Q_PROPERTY(QString savedSummary READ savedSummary NOTIFY changed)
  Q_PROPERTY(QString gifPath READ gifPath NOTIFY changed)
  Q_PROPERTY(QString gifSummary READ gifSummary NOTIFY changed)
  Q_PROPERTY(QString arecPath READ arecPath NOTIFY changed)
  Q_PROPERTY(QString arecDir READ arecDir NOTIFY changed)
  Q_PROPERTY(QString arecSummary READ arecSummary NOTIFY changed)
  Q_PROPERTY(int arecSecretCount READ arecSecretCount NOTIFY changed)
  Q_PROPERTY(int arecTotalSecrets READ arecTotalSecrets NOTIFY changed)
  Q_PROPERTY(QVariantList arecSecretHits READ arecSecretHits NOTIFY changed)
  Q_PROPERTY(bool arecOcrComplete READ arecOcrComplete NOTIFY changed)
  Q_PROPERTY(bool arecAutoCopied READ arecAutoCopied NOTIFY changed)
  Q_PROPERTY(QString arecTranscriptStatus READ arecTranscriptStatus NOTIFY changed)
  Q_PROPERTY(bool hasLocalStt READ hasLocalStt NOTIFY changed)
  Q_PROPERTY(QString localSttName READ localSttName NOTIFY changed)
  Q_PROPERTY(bool canTranscribeAudio READ canTranscribeAudio NOTIFY changed)
  Q_PROPERTY(QString transcribeAudioLabel READ transcribeAudioLabel NOTIFY changed)
  /** Blur and redaction marks over the video, saved into the exported clip. */
  Q_PROPERTY(MarkDocument *marks READ marks CONSTANT)
  /** The video's frame size in pixels. */
  Q_PROPERTY(QSize frameSize READ frameSize NOTIFY changed)
  /** The pointing marks as pictures for the preview: index, start, end, the
   *  area x, y, w, h as fractions of the frame, and an image source. */
  Q_PROPERTY(QVariantList overlays READ overlays NOTIFY overlaysChanged)
  Q_PROPERTY(QRectF cropBounds READ cropBounds NOTIFY changed)
  Q_PROPERTY(QSize outputSize READ outputSize NOTIFY changed)
  /** Authoritative check: true when any trim, cut, mute, mark, crop, camera,
   *  framing or export cap modifies the source recording. */
  Q_PROPERTY(bool edited READ edited NOTIFY changed)
  /** Video framing (all 9 Omaframe finishes, Raw by default on open). */
  Q_PROPERTY(bool frameEnabled READ frameEnabled WRITE setFrameEnabled NOTIFY changed)
  Q_PROPERTY(int frameStyle READ frameStyle WRITE setFrameStyle NOTIFY changed)
  Q_PROPERTY(int frameAspect READ frameAspect WRITE setFrameAspect NOTIFY changed)
  Q_PROPERTY(double framePadding READ framePadding WRITE setFramePadding NOTIFY changed)
  Q_PROPERTY(QStringList frameStyles READ frameStyles CONSTANT)
  Q_PROPERTY(bool frameActive READ frameActive NOTIFY changed)
  Q_PROPERTY(QSize framedCanvasSize READ framedCanvasSize NOTIFY changed)
  /** Normalized card rectangle inside framedCanvasSize (0..1). */
  Q_PROPERTY(QRectF framedCardRect READ framedCardRect NOTIFY changed)
  Q_PROPERTY(int frameRevision READ frameRevision NOTIFY changed)
  Q_PROPERTY(int finishThumbRevision READ finishThumbRevision NOTIFY changed)
  /** Output resolution cap (0 = Original, 1080 = 1080p max edge). */
  Q_PROPERTY(int maxOutputHeight READ maxOutputHeight WRITE setMaxOutputHeight NOTIFY changed)
  /** Target MP4 file size cap in MB (0 = best quality CRF 16, 10 or 25). */
  Q_PROPERTY(int targetSizeMb READ targetSizeMb WRITE setTargetSizeMb NOTIFY changed)
  Q_PROPERTY(QString backdropIdentity READ backdropIdentity NOTIFY changed)
  Q_PROPERTY(bool hasOmacut READ hasOmacut CONSTANT)
  Q_PROPERTY(bool hasPointerTrack READ hasPointerTrack NOTIFY changed)
  /** True when this recording carries separate desktop (0) and mic (1) tracks. */
  Q_PROPERTY(bool hasDualAudio READ hasDualAudio NOTIFY changed)
  /** Balance between desktop (-1) and voice (+1) on dual-track recordings. */
  Q_PROPERTY(double voiceBalance READ voiceBalance WRITE setVoiceBalance NOTIFY changed)
  /** Source URL for live preview: mixed audio proxy on dual-track recordings,
   *  otherwise the source recording directly. */
  Q_PROPERTY(QUrl playbackSource READ playbackSource NOTIFY changed)
  /** 160 normalized mono peak buckets (0..1) for the timeline waveform. */
  Q_PROPERTY(QVariantList waveform READ waveform NOTIFY changed)
  Q_PROPERTY(bool detectingSilences READ detectingSilences NOTIFY changed)
  Q_PROPERTY(QVariantMap editState READ editState NOTIFY changed)
  Q_PROPERTY(QVariantList drafts READ drafts NOTIFY draftsChanged)
  Q_PROPERTY(QString draftSignature READ draftSignature NOTIFY changed)
  Q_PROPERTY(QString savedSignature READ savedSignature NOTIFY changed)
  Q_PROPERTY(QUrl cameraSource READ cameraSource NOTIFY changed)
  Q_PROPERTY(QString cameraWarning READ cameraWarning NOTIFY changed)
  Q_PROPERTY(QVariantMap cameraLayout READ cameraLayout NOTIFY changed)
  Q_PROPERTY(QRectF cameraBounds READ cameraBounds NOTIFY changed)
  Q_PROPERTY(double cameraDuration READ cameraDuration NOTIFY changed)
public:
  static constexpr int ThumbnailCount = 16;
  explicit Video(QObject *parent = nullptr, bool deferStartupScan = false);
  ~Video() override;
  void ensureStartupMetadata();
  QUrl source() const { return m_source; }
  QString name() const { return m_name; }
  QString dimensions() const { return m_dimensions; }
  double duration() const { return m_duration; }
  QString status() const { return m_status; }
  QString outputDirectory() const { return m_directory; }
  QString savedPath() const { return m_saved; }
  bool busy() const { return m_busy; }
  bool exporting() const { return m_busy && m_exporting; }
  double progress() const { return m_progress; }
  int audioTracks() const { return m_audioTracks; }
  QStringList thumbnails() const { return m_thumbnails; }
  bool thumbnailsLoading() const { return m_thumbnailsLoading; }
  QString savedName() const;
  QString savedSummary() const { return m_savedSummary; }
  QString gifPath() const { return m_gifSaved; }
  QString gifSummary() const { return m_gifSummary; }
  QString arecPath() const { return m_arecPath; }
  QString arecDir() const { return m_arecDir; }
  QString arecSummary() const { return m_arecSummary; }
  int arecSecretCount() const { return m_arecSecretCount; }
  int arecTotalSecrets() const { return m_arecTotalSecrets; }
  QVariantList arecSecretHits() const { return m_arecSecretHits; }
  bool arecOcrComplete() const { return m_arecOcrComplete; }
  bool arecAutoCopied() const { return m_arecAutoCopied; }
  QString arecTranscriptStatus() const { return m_arecTranscriptStatus; }
  bool hasLocalStt() const { return m_localStt.available; }
  QString localSttName() const { return m_localStt.backend; }
  bool canTranscribeAudio() const;
  QString transcribeAudioLabel() const;
  MarkDocument *marks() { return &m_marks; }
  QSize frameSize() const { return m_frameSize; }
  QVariantList overlays() const { return m_overlays; }
  QRect cropPixels() const;
  QRectF cropBounds() const;
  QSize outputSize() const { return cropPixels().size(); }
  bool edited() const;
  bool frameEnabled() const { return m_frameEnabled; }
  void setFrameEnabled(bool enabled);
  int frameStyle() const { return m_frameStyle; }
  void setFrameStyle(int style);
  int frameAspect() const { return m_frameAspect; }
  void setFrameAspect(int aspect);
  double framePadding() const { return m_framePadding; }
  void setFramePadding(double padding);
  QStringList frameStyles() const { return Frame::styleNames(); }
  bool frameActive() const { return m_frameEnabled && m_frameStyle != 8; }
  Frame::Layout computeFrameLayout(int maxEdge = 0) const;
  QSize framedCanvasSize() const;
  QRectF framedCardRect() const;
  int frameRevision() const { return m_frameRevision; }
  int finishThumbRevision() const { return m_finishThumbRevision; }
  int maxOutputHeight() const { return m_maxOutputHeight; }
  void setMaxOutputHeight(int height);
  int targetSizeMb() const { return m_targetSizeMb; }
  void setTargetSizeMb(int mb);
  QString backdropIdentity() const;
  bool hasOmacut() const;
  /** Extracts the frame at `seconds`, applies active marks & crop, and emits
   *  frameGrabbed() for opening in the screenshot editor. */
  /** Returns the normalized visible viewport (0..1 in cropped video space)
   *  at `seconds`, smoothly interpolating any Zoom Region marks. */
  Q_INVOKABLE QRectF zoomViewportAt(double seconds) const;
  bool hasPointerTrack() const { return m_pointerTrack.valid(); }
  /** Adds editable Zoom Regions derived from recorded pointer dwell clusters
   *  in one undoable step. Returns the number of suggestions added. */
  Q_INVOKABLE int suggestZooms();
  bool hasDualAudio() const { return m_hasDualAudio; }
  double voiceBalance() const { return m_voiceBalance; }
  void setVoiceBalance(double balance);
  QUrl playbackSource() const {
    return m_audioProxy.isEmpty() ? m_source : m_audioProxy;
  }
  QVariantList waveform() const { return m_waveform; }
  bool detectingSilences() const { return m_detectingSilences; }
  /** Runs FFmpeg silencedetect and emits silencesSuggested(ranges) for
   *  reviewable, undoable cuts. */
  Q_INVOKABLE void detectSilences();
  Q_INVOKABLE void grabFrame(double seconds);
  /** Launches Omacut on the exported clip (or source recording). */
  Q_INVOKABLE bool openInOmacut();
  void refreshDesktopBackdrop();
  QVariantMap editState() const { return m_editState; }
  QVariantList drafts() const { return m_drafts; }
  QString draftSignature() const { return m_draftSignature; }
  QString savedSignature() const { return m_savedSignature; }
  QUrl cameraSource() const { return m_cameraSource; }
  QString cameraWarning() const { return m_cameraWarning; }
  QVariantMap cameraLayout() const { return m_cameraLayout; }
  QRectF cameraBounds() const;
  double cameraDuration() const { return m_cameraDuration; }
  Q_INVOKABLE void setEditState(const QVariantMap &state);
  Q_INVOKABLE bool saveDraftNow();
  Q_INVOKABLE void resumeDraft(const QString &id);
  Q_INVOKABLE void deleteDraft(const QString &id);
  Q_INVOKABLE void recordSavedSignature(const QString &signature);
  Q_INVOKABLE void setCameraLayout(const QVariantMap &layout);
  /** Where the preview pictures of the marks are kept for QML. */
  void setImageStore(ImageStore *store) { m_store = store; }
  Q_INVOKABLE void open(const QUrl &url);
  Q_INVOKABLE void exportClip(double start, double end, bool mute);
  Q_INVOKABLE void exportEdited(double start, double end, bool mute,
                               const QVariantList &removedRanges);
  Q_INVOKABLE void exportGif(double start, double end,
                             const QVariantList &removedRanges);
  Q_INVOKABLE bool copyGif();
  Q_INVOKABLE void revealGif();
  Q_INVOKABLE void exportArec(double start, double end, bool mute,
                              const QVariantList &removedRanges,
                              bool includeTranscript,
                              const QString &signature = {});
  Q_INVOKABLE void refreshLocalStt();
  Q_INVOKABLE void checkArecExists();
  Q_INVOKABLE bool copyArecPath();
  Q_INVOKABLE bool copyArecPrompt();
  Q_INVOKABLE void revealArec();
  Q_INVOKABLE void keepOriginal();
  /** Ends recording review; the recording and any edit are already saved. */
  Q_INVOKABLE void finish();
  /** Puts the saved clip, or the open recording when nothing was saved, on
   *  the clipboard as a file for pasting into chats and file managers.
   *  `original` selects the source while preserving an earlier export. */
  Q_INVOKABLE bool copyFile(bool original = false);
  Q_INVOKABLE void cancel();
  Q_INVOKABLE void revealSaved();
  Q_INVOKABLE void revealSource();
  Q_INVOKABLE void setOutputDirectory(const QUrl &url);
signals:
  void changed();
  void outputDirectoryChanged();
  void loaded();
  void opening();
  void exported(const QUrl &file);
  void gifExported(const QUrl &file);
  void arecExported(const QUrl &file, const QString &signature);
  void exportFailed();
  void originalAccepted(const QUrl &file);
  void overlaysChanged();
  void opened();
  void draftsChanged();
  void frameGrabbed(const QImage &image, const QString &name);
  void silencesSuggested(const QVariantList &ranges);

private:
  enum class AudioPolicy { PreserveTracks, MixToStereo, Muted };
  AudioPolicy exportAudioPolicy(bool mute) const;
  void readAudioRoles();
  void cancelAudioProxy();
  void cancelWaveform();
  void cancelSilenceDetect();
  void makeWaveform();
  void scheduleAudioProxy();
  void rebuildAudioProxy();
  void exportEditedAs(double start, double end, bool mute,
                      const QVariantList &removedRanges, bool gif,
                      double bitrateScale = 1.0);
  bool copyPath(const QString &path);
  bool copyPlainTextAsync(const QString &text, const QString &successMessage);
  void cancelClipboardProcess();
  void makeThumbnails();
  void renderOverlays();
  void renderFramePreview();
  void renderFinishThumbnails();
  Frame::Options frameOptions() const;
  /** Writes each pointing mark as a PNG for FFmpeg, adding an input to
   *  `inputs` and its place to `overlays` for each. False when one could not
   *  be written. */
  bool writeOverlays(QStringList &inputs, QVector<VideoOverlay> &overlays);
  void refreshDrafts();
  void restorePendingDraft();
  void readCameraTrack();
  bool validEditState(const QVariantMap &state) const;
  bool hasDraftEdits() const;
  QTimer m_draftTimer;
  QVariantMap m_editState, m_pendingDraft;
  QVariantMap m_cameraLayout{{"visible", false},
                             {"width", 0.24},
                             {"x", 0.74},
                             {"y", 0.72},
                             {"shape", "rect"},
                             {"mirror", false}};
  QString m_framePreviewKey;
  int m_sourceGeneration = 0;
  double m_videoStartTime = 0.0;
  double m_formatStartTime = 0.0;
  int m_videoStreamIndex = 0;
  bool m_frameEnabled = false;
  int m_frameStyle = 2;
  int m_frameAspect = 0;
  double m_framePadding = 0.06;
  int m_frameRevision = 0;
  int m_finishThumbRevision = 0;
  int m_finishThumbGen = 0;
  QImage m_finishSample;
  QFuture<QVector<QImage>> m_finishThumbFuture;
  QColor m_adaptiveHue;
  Frame::DesktopBackdrop m_desktopBackdrop;
  PointerTelemetry::Track m_pointerTrack;
  bool m_hasDualAudio = false;
  double m_voiceBalance = 0.0;
  QVariantList m_waveform;
  bool m_detectingSilences = false;
  QTimer m_audioProxyTimer;
  std::unique_ptr<QTemporaryDir> m_audioProxyDir;
  QUrl m_audioProxy;
  QString m_audioProxyFile;
  QProcess *m_audioProxyProcess = nullptr;
  QProcess *m_waveformProcess = nullptr;
  QProcess *m_silenceProcess = nullptr;
  int m_audioProxySlot = 0;
  int m_audioProxyGen = 0;
  int m_waveformGen = 0;
  int m_silenceGen = 0;
  int m_exportExpectedAudio = 0;
  int m_maxOutputHeight = 0;
  int m_targetSizeMb = 0;
  double m_exportStart = 0, m_exportEnd = 0;
  QVariantList m_exportRemovedRanges;
  double m_exportBitrateScale = 1.0;
  QVariantList m_drafts;
  bool m_startupScanned = false;
  QString m_draftId, m_draftSignature, m_savedSignature;
  bool m_draftDeleted = false;
  bool m_draftOwned = false;
  qint64 m_sourceSize = 0, m_sourceModified = 0;
  QUrl m_cameraSource;
  QString m_cameraWarning;
  double m_cameraDuration = 0;
  QUrl m_source;
  MarkDocument m_marks;
  QSize m_frameSize;
  ImageStore *m_store = nullptr;
  QVariantList m_overlays;
  // Each mark's picture, keyed by everything that changes how it looks, so
  // moving one mark redraws only that one.
  struct DrawnMark {
    QImage image;
    QRect area;
  };
  QHash<QByteArray, DrawnMark> m_drawnMarks;
  std::unique_ptr<QTemporaryDir> m_overlayDir;
  QStringList m_thumbnails;
  std::unique_ptr<QTemporaryDir> m_thumbnailDir;
  int m_generation = 0;
  std::shared_ptr<std::atomic_bool> m_thumbCancel;
  bool m_thumbnailsLoading = false;
  QString m_name, m_dimensions, m_status = "Open a recording to get started.",
                                m_directory, m_saved, m_temporary, m_final,
                                m_error;
  double m_duration = 0, m_frameRate = 60.0, m_progress = 0, m_exportDuration = 0;
  bool m_busy = false, m_cancelled = false, m_exporting = false;
  bool m_copyCompatible = false;
  bool m_muteExport = false;
  bool m_gifExport = false;
  QString m_savedSummary;
  QString m_gifSaved, m_gifSummary;
  struct TrackedArecFile {
    QString relPath;
    quint64 dev = 0;
    quint64 ino = 0;
  };
  QString m_arecPath, m_arecDir, m_arecSummary, m_arecTranscriptStatus;
  QString m_lastFlaggedArecDir;
  QVector<TrackedArecFile> m_lastFlaggedArecFiles;
  quint64 m_lastFlaggedArecDev = 0;
  quint64 m_lastFlaggedArecIno = 0;
  quint64 m_lastFlaggedFramesDev = 0;
  quint64 m_lastFlaggedFramesIno = 0;
  int m_arecSecretCount = 0;
  int m_arecTotalSecrets = 0;
  QVariantList m_arecSecretHits;
  bool m_arecOcrComplete = false;
  bool m_arecAutoCopied = false;
  ArecExport::LocalSttInfo m_localStt;
  std::shared_ptr<std::atomic_bool> m_arecCancel;
  QFuture<ArecExport::Result> m_arecFuture;
  QProcess *m_clipboardProcess = nullptr;
  int m_audioTracks = 0;
  QProcess m_encoder;
  QByteArray m_progressBuffer;
};
