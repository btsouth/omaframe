#include "edit-json.hpp"
#include "mark-constraints.hpp"
#include "video.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <utility>

namespace {
QString directory() {
  return QStandardPaths::writableLocation(
             QStandardPaths::AppLocalDataLocation) +
         "/video-drafts";
}
bool validId(const QString &id) {
  static const QRegularExpression format("^[0-9a-f]{64}$");
  return format.match(id).hasMatch();
}
QJsonObject read(const QString &path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly) || file.size() > 2 * 1024 * 1024)
    return {};
  return QJsonDocument::fromJson(file.readAll()).object();
}
QString idFor(const QUrl &source) {
  return QString::fromLatin1(
      QCryptographicHash::hash(source.toEncoded(), QCryptographicHash::Sha256)
          .toHex());
}
} // namespace

QRect Video::cropPixels() const {
  return MarkConstraints::videoCropPixels(m_frameSize, Frame::cropBounds(m_marks.edits()));
}
QRectF Video::cropBounds() const {
  const auto pixels = cropPixels();
  if (pixels.isEmpty())
    return {0, 0, 1, 1};
  return {double(pixels.x()) / m_frameSize.width(),
          double(pixels.y()) / m_frameSize.height(),
          double(pixels.width()) / m_frameSize.width(),
          double(pixels.height()) / m_frameSize.height()};
}
bool Video::validEditState(const QVariantMap &state) const {
  const double start = state.value("clipStart").toDouble();
  const double end = state.value("clipEnd").toDouble();
  if (!std::isfinite(start) || !std::isfinite(end) || start < 0 ||
      end > m_duration + 0.05 || end - start < 0.1)
    return false;
  const auto cuts = state.value("cuts").toList();
  if (cuts.size() > 1000)
    return false;
  double previous = -1;
  for (const auto &value : cuts) {
    const auto cut = value.toMap();
    const double a = cut.value("start").toDouble(),
                 b = cut.value("end").toDouble();
    if (!std::isfinite(a) || !std::isfinite(b) || a < 0 ||
        b > m_duration + 0.05 || b - a < 0.099999 || a < previous)
      return false;
    previous = b;
  }
  return true;
}
bool Video::hasDraftEdits() const {
  if (m_source.isEmpty())
    return false;
  const double start = m_editState.value("clipStart", 0.0).toDouble();
  const double end = m_editState.value("clipEnd", m_duration).toDouble();
  const bool cameraVisible =
      !m_cameraSource.isEmpty() && m_cameraLayout.value("visible").toBool();
  return m_marks.hasCrop() || !m_marks.edits().isEmpty() ||
         start > 0.001 || end < m_duration - 0.001 ||
         m_editState.value("muted").toBool() ||
         !m_editState.value("cuts").toList().isEmpty() ||
         cameraVisible || frameActive() ||
         std::abs(m_voiceBalance) > 0.001 ||
         m_maxOutputHeight > 0 || m_targetSizeMb > 0;
}
bool Video::edited() const {
  // Dual-track clips must still export through FFmpeg (fast video copy + audio
  // mix) rather than sharing the raw two-track file where chat apps drop mic.
  return hasDraftEdits() || m_hasDualAudio;
}
void Video::setEditState(const QVariantMap &state) {
  if (m_busy || m_source.isEmpty() || !validEditState(state) ||
      m_editState == state)
    return;
  m_editState = state;
  m_draftDeleted = false;
  m_draftTimer.start();
  emit changed();
}
void Video::recordSavedSignature(const QString &signature) {
  m_savedSignature = signature;
  saveDraftNow();
  emit changed();
}
bool Video::saveDraftNow() {
  if (m_marks.transforming()) {
    m_draftTimer.start();
    return false;
  }
  m_draftTimer.stop();
  if (m_draftDeleted)
    return true;
  if (m_source.isEmpty() || !validEditState(m_editState))
    return false;
  const QString signature = m_editState.value("signature").toString();
  if (signature.isEmpty())
    return false;
  const bool isEdited = hasDraftEdits() || !m_cameraSource.isEmpty();
  m_draftId = idFor(m_source);
  if (!isEdited) {
    // Only delete a draft owned by this session so opening an untouched
    // original recording never destroys an existing saved draft.
    if (m_draftOwned) {
      QFile::remove(directory() + "/" + m_draftId + ".json");
      m_draftOwned = false;
      refreshDrafts();
    }
    m_draftSignature = signature;
    emit changed();
    return true;
  }
  const QFileInfo source(m_source.toLocalFile());
  if (!source.isFile() || source.size() != m_sourceSize ||
      source.lastModified().toMSecsSinceEpoch() != m_sourceModified ||
      !QDir().mkpath(directory())) {
    m_status =
        "Couldn't save the video draft. Keep the original video in place "
        "and check the application data folder.";
    emit changed();
    return false;
  }
  QFile::setPermissions(directory(),
                        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  QJsonArray edits;
  for (const auto &edit : m_marks.edits())
    edits.append(Frame::editToJson(edit));
  const QJsonObject frameObj{{"enabled", m_frameEnabled},
                             {"style", m_frameStyle},
                             {"aspect", m_frameAspect},
                             {"padding", m_framePadding},
                             {"maxOutputHeight", m_maxOutputHeight},
                             {"targetSizeMb", m_targetSizeMb},
                             {"voiceBalance", m_voiceBalance},
                             {"dualAudio", m_hasDualAudio}};
  const QJsonObject document{
      {"version", 1},
      {"name", m_name},
      {"source", m_source.toString()},
      {"sourceSize", double(m_sourceSize)},
      {"sourceModified", double(m_sourceModified)},
      {"state", QJsonObject::fromVariantMap(m_editState)},
      {"edits", edits},
      {"cameraLayout", QJsonObject::fromVariantMap(m_cameraLayout)},
      {"frame", frameObj},
      {"savedPath", m_saved},
      {"savedSignature", m_savedSignature}};
  QSaveFile file(directory() + "/" + m_draftId + ".json");
  const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
  if (!file.open(QIODevice::WriteOnly) ||
      !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
      file.write(bytes) != bytes.size() || !file.commit()) {
    m_status =
        "Couldn't save the video draft. Check the application data folder.";
    emit changed();
    return false;
  }
  m_draftOwned = true;
  m_draftSignature = signature;
  refreshDrafts();
  emit changed();
  return true;
}
void Video::refreshDrafts() {
  QVariantList drafts;
  for (const auto &file :
       QDir(directory())
           .entryInfoList({"*.json"}, QDir::Files | QDir::NoSymLinks,
                          QDir::Time)) {
    const QString id = file.completeBaseName();
    if (!validId(id))
      continue;
    const auto doc = read(file.absoluteFilePath());
    if (doc.value("version").toInt() != 1)
      continue;
    drafts.append(QVariantMap{
        {"id", id},
        {"kind", "video"},
        {"name", doc.value("name").toString("Video")},
        {"when", file.lastModified().toString("MMM d, h:mm AP")},
        {"modified", file.lastModified().toMSecsSinceEpoch()},
        {"edits", doc.value("edits").toArray().size()},
        {"image", ""},
        {"exported", QFileInfo::exists(doc.value("savedPath").toString())}});
  }
  m_drafts = drafts;
  emit draftsChanged();
}
void Video::resumeDraft(const QString &id) {
  if (m_busy || !validId(id))
    return;
  const auto doc = read(directory() + "/" + id + ".json");
  const QUrl source(doc.value("source").toString());
  const QFileInfo info(source.toLocalFile());
  if (doc.value("version").toInt() != 1 || !source.isLocalFile() ||
      idFor(source) != id || !info.isFile() ||
      double(info.size()) != doc.value("sourceSize").toDouble() ||
      double(info.lastModified().toMSecsSinceEpoch()) !=
          doc.value("sourceModified").toDouble()) {
    m_status = "Couldn't reopen the draft. Its original video is missing or "
               "has changed. Keep original videos in place to resume edits.";
    emit changed();
    return;
  }
  m_pendingDraft = doc.toVariantMap();
  open(source);
}
void Video::restorePendingDraft() {
  if (m_pendingDraft.isEmpty())
    return;
  const auto doc =
      QJsonObject::fromVariantMap(std::exchange(m_pendingDraft, {}));
  const auto state = doc.value("state").toObject().toVariantMap();
  if (!doc.value("edits").isArray()) {
    m_status = "This video draft is damaged. The original video is open "
               "without edits.";
    return;
  }
  const auto encoded = doc.value("edits").toArray();
  QVector<Frame::Edit> edits;
  bool valid =
      validEditState(state) && encoded.size() <= MarkDocument::MaxEdits;
  for (const auto &value : encoded) {
    if (!value.isObject()) {
      valid = false;
      break;
    }
    const auto edit = Frame::editFromJson(value.toObject());
    if (!edit || edit->start > m_duration || (edit->end > m_duration + 0.05)) {
      valid = false;
      break;
    }
    edits.append(*edit);
  }
  if (!valid) {
    m_status = "This video draft is damaged. The original video is open "
               "without edits.";
    return;
  }
  QImage frame(m_frameSize, QImage::Format_ARGB32_Premultiplied);
  frame.fill(Qt::transparent);
  m_marks.restore(frame, std::move(edits), -1);
  m_editState = state;
  // Restore frame aspect/settings BEFORE clamping camera layout so portrait or
  // square framed drafts keep their exact saved camera position.
  if (doc.contains("frame") && doc.value("frame").isObject()) {
    const QJsonObject frameObj = doc.value("frame").toObject();
    m_frameEnabled = frameObj.value("enabled").toBool(false);
    m_frameStyle = std::clamp(frameObj.value("style").toInt(m_frameStyle), 0, 8);
    m_frameAspect = std::clamp(frameObj.value("aspect").toInt(0), 0, 4);
    m_framePadding =
        std::clamp(frameObj.value("padding").toDouble(0.06), 0.02, 0.22);
    const int cap = frameObj.value("maxOutputHeight").toInt(0);
    m_maxOutputHeight = cap == 1080 ? 1080 : 0;
    const int targetMb = frameObj.value("targetSizeMb").toInt(0);
    m_targetSizeMb = (targetMb == 10 || targetMb == 25) ? targetMb : 0;
    m_voiceBalance =
        std::clamp(frameObj.value("voiceBalance").toDouble(0.0), -1.0, 1.0);
    // Preserve dual-track mixing role recorded in the draft even if the
    // external .audio.json sidecar was removed or damaged after saving.
    if (frameObj.value("dualAudio").toBool(false) && m_audioTracks == 2)
      m_hasDualAudio = true;
    renderFramePreview();
  }
  setCameraLayout(doc.value("cameraLayout").toObject().toVariantMap());
  m_draftOwned = true;
  m_draftSignature = state.value("signature").toString();
  m_saved = doc.value("savedPath").toString();
  if (!QFileInfo::exists(m_saved))
    m_saved.clear();
  m_savedSignature =
      m_saved.isEmpty() ? QString() : doc.value("savedSignature").toString();
  m_status = "Video draft reopened. " +
             (m_cameraWarning.isEmpty()
                  ? QString("Your original video stays unchanged.")
                  : m_cameraWarning);
  m_draftTimer.stop();
}
void Video::deleteDraft(const QString &id) {
  if (!validId(id) || m_busy)
    return;
  if (!QFile::remove(directory() + "/" + id + ".json")) {
    m_status = "Couldn't delete the video draft.";
    emit changed();
    return;
  }
  if (!m_source.isEmpty() && idFor(m_source) == id) {
    m_draftDeleted = true;
    m_draftSignature.clear();
    m_draftTimer.stop();
  }
  refreshDrafts();
}
void Video::setCameraLayout(const QVariantMap &layout) {
  if (m_busy)
    return;
  const double width = layout.value("width", 0.24).toDouble();
  const double x = layout.value("x", 0.74).toDouble(),
               y = layout.value("y", 0.72).toDouble();
  if (!std::isfinite(width) || !std::isfinite(x) || !std::isfinite(y))
    return;
  QString shape = layout.value("shape", m_cameraLayout.value("shape", "rect")).toString();
  if (!QStringList{"rect", "rounded", "squircle", "circle"}.contains(shape))
    shape = "rect";
  const bool mirror = layout.value("mirror", m_cameraLayout.value("mirror", false)).toBool();
  const bool square = shape == "circle" || shape == "squircle";
  const double w = std::clamp(width, 0.12, 0.5);
  const QSize canvas = framedCanvasSize();
  // Clamp against actual rendered bounds (which shrink square cameras on wide
  // canvases to fit canvas height) so right/bottom alignment always works.
  double actualW = w;
  double actualH = w;
  if (!canvas.isEmpty()) {
    const double maxWidth =
        square ? double(std::min(canvas.width(), canvas.height()))
               : std::min(double(canvas.width()),
                          double(canvas.height()) * 16.0 / 9.0);
    const double pxW = std::min(w * canvas.width(), maxWidth);
    const double pxH = square ? pxW : pxW * 9.0 / 16.0;
    actualW = pxW / canvas.width();
    actualH = pxH / canvas.height();
  }
  const QVariantMap next{{"visible", layout.value("visible", true).toBool()},
                         {"width", w},
                         {"x", std::clamp(x, 0., std::max(0., 1. - actualW))},
                         {"y", std::clamp(y, 0., std::max(0., 1. - actualH))},
                         {"shape", shape},
                         {"mirror", mirror}};
  if (next == m_cameraLayout)
    return;
  m_cameraLayout = next;
  emit changed();
}
QRectF Video::cameraBounds() const {
  const QSize size = framedCanvasSize();
  if (size.isEmpty())
    return {};
  const QString shape = m_cameraLayout.value("shape", "rect").toString();
  const bool square = shape == "circle" || shape == "squircle";
  const double maxWidth = square ? double(std::min(size.width(), size.height()))
                                 : std::min(double(size.width()), double(size.height()) * 16.0 / 9.0);
  const int width = std::max(
      2, int(std::min(m_cameraLayout.value("width", 0.24).toDouble() * size.width(),
                      maxWidth)) /
             2 * 2);
  const int height =
      square ? width : std::max(2, int(width * 9.0 / 16.0) / 2 * 2);
  const int x =
      std::clamp(int(m_cameraLayout.value("x", 0.74).toDouble() * size.width()),
                 0, std::max(0, size.width() - width));
  const int y = std::clamp(
      int(m_cameraLayout.value("y", 0.72).toDouble() * size.height()), 0,
      std::max(0, size.height() - height));
  return {double(x) / size.width(), double(y) / size.height(),
          double(width) / size.width(), double(height) / size.height()};
}
void Video::readCameraTrack() {
  m_cameraSource = QUrl();
  m_cameraWarning.clear();
  m_cameraDuration = 0;
  m_cameraLayout = {{"visible", false},
                    {"width", 0.24},
                    {"x", 0.74},
                    {"y", 0.72},
                    {"shape", "rect"},
                    {"mirror", false}};
  const auto doc = read(m_source.toLocalFile() + ".camera.json");
  if (doc.value("version").toInt() == 1 &&
      doc.value("missing").toBool()) {
    m_cameraWarning = "The camera was not recorded. "
                      "This video continues screen-only.";
    m_status = m_cameraWarning;
    return;
  }
  const QString name = doc.value("file").toString();
  // Sidecars can only refer to a sibling track, never an arbitrary path.
  if (doc.value("version").toInt() != 1 || name.isEmpty() ||
      name != QFileInfo(name).fileName())
    return;
  const QString path = QFileInfo(m_source.toLocalFile()).dir().filePath(name);
  if (!QFileInfo(path).isFile() || QFileInfo(path).isSymLink()) {
    m_cameraWarning = "The camera recording is missing. "
                      "This video continues screen-only.";
    m_status = m_cameraWarning;
    return;
  }
  const double duration = doc.value("duration").toDouble();
  if (!std::isfinite(duration) || duration <= 0 || duration > m_duration + 1)
    return;
  m_cameraSource = QUrl::fromLocalFile(path);
  m_cameraDuration = duration;
  m_cameraLayout["visible"] = true;
}
