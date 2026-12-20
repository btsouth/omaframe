#include "renderer.hpp"
#include <QFileInfo>
#include <QFont>
#include <QFontMetrics>
#include <QImageReader>
#include <QLinearGradient>
#include <QMutex>
#include <QMutexLocker>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <new>
#include <vector>

namespace Frame {
namespace {
QMutex g_desktopMutex;
DesktopBackdrop g_desktopBackdrop;
struct CachedWallpaper {
  QString path;
  qint64 mtime = 0;
  qint64 size = 0;
  QImage blurred;
};
CachedWallpaper g_wallpaperCache;

// Three-pass separable box blur over a small RGB/ARGB image, used once when
// caching the Omarchy desktop wallpaper so foreground content reads crisply.
QImage softBlurImage(const QImage &input, int radius) {
  QImage img = input.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  if (img.isNull() || radius <= 0)
    return img;
  const int w = img.width(), h = img.height();
  QImage tmp(w, h, QImage::Format_ARGB32_Premultiplied);
  if (tmp.isNull())
    return img;
  const int denom = radius * 2 + 1;
  for (int pass = 0; pass < 3; ++pass) {
    for (int y = 0; y < h; ++y) {
      const auto *src = reinterpret_cast<const QRgb *>(img.constScanLine(y));
      auto *dst = reinterpret_cast<QRgb *>(tmp.scanLine(y));
      int r = 0, g = 0, b = 0;
      for (int x = -radius; x <= radius; ++x) {
        const QRgb px = src[std::clamp(x, 0, w - 1)];
        r += qRed(px);
        g += qGreen(px);
        b += qBlue(px);
      }
      for (int x = 0; x < w; ++x) {
        dst[x] = qRgb(r / denom, g / denom, b / denom);
        const QRgb rem = src[std::clamp(x - radius, 0, w - 1)];
        const QRgb add = src[std::clamp(x + radius + 1, 0, w - 1)];
        r += qRed(add) - qRed(rem);
        g += qGreen(add) - qGreen(rem);
        b += qBlue(add) - qBlue(rem);
      }
    }
    for (int x = 0; x < w; ++x) {
      int r = 0, g = 0, b = 0;
      for (int y = -radius; y <= radius; ++y) {
        const auto *row = reinterpret_cast<const QRgb *>(
            tmp.constScanLine(std::clamp(y, 0, h - 1)));
        const QRgb px = row[x];
        r += qRed(px);
        g += qGreen(px);
        b += qBlue(px);
      }
      for (int y = 0; y < h; ++y) {
        auto *row = reinterpret_cast<QRgb *>(img.scanLine(y));
        row[x] = qRgb(r / denom, g / denom, b / denom);
        const auto *remRow = reinterpret_cast<const QRgb *>(
            tmp.constScanLine(std::clamp(y - radius, 0, h - 1)));
        const auto *addRow = reinterpret_cast<const QRgb *>(
            tmp.constScanLine(std::clamp(y + radius + 1, 0, h - 1)));
        r += qRed(addRow[x]) - qRed(remRow[x]);
        g += qGreen(addRow[x]) - qGreen(remRow[x]);
        b += qBlue(addRow[x]) - qBlue(remRow[x]);
      }
    }
  }
  return img;
}

QImage loadDesktopWallpaper(const QString &path) {
  if (path.isEmpty())
    return {};
  const QFileInfo info(path);
  if (!info.isFile())
    return {};
  const qint64 mtime = info.lastModified().toMSecsSinceEpoch();
  const qint64 size = info.size();
  {
    QMutexLocker lock(&g_desktopMutex);
    if (g_wallpaperCache.path == path && g_wallpaperCache.mtime == mtime &&
        g_wallpaperCache.size == size && !g_wallpaperCache.blurred.isNull())
      return g_wallpaperCache.blurred;
  }
  QImageReader reader(path);
  reader.setAutoTransform(true);
  if (!reader.canRead())
    return {};
  // Decode at a modest ceiling (max 640px) before blurring so 4K/8K wallpapers
  // stay fast and low-memory while looking velvety smooth once scaled up.
  QSize natural = reader.size();
  if (natural.isValid() && std::max(natural.width(), natural.height()) > 640) {
    natural.scale(640, 640, Qt::KeepAspectRatio);
    reader.setScaledSize(natural);
  }
  QImage raw = reader.read();
  if (raw.isNull())
    return {};
  if (std::max(raw.width(), raw.height()) > 640)
    raw = raw.scaled(640, 640, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  const int blur = std::clamp(std::min(raw.width(), raw.height()) / 42, 4, 14);
  QImage blurred = softBlurImage(raw, blur);
  {
    QMutexLocker lock(&g_desktopMutex);
    g_wallpaperCache = {path, mtime, size, blurred};
  }
  return blurred;
}

QColor mixColor(const QColor &a, const QColor &b, double t) {
  t = std::clamp(t, 0.0, 1.0);
  return QColor::fromRgbF(a.redF() + (b.redF() - a.redF()) * t,
                          a.greenF() + (b.greenF() - a.greenF()) * t,
                          a.blueF() + (b.blueF() - a.blueF()) * t, 1.0);
}
} // namespace

void setDesktopBackdrop(const DesktopBackdrop &backdrop) {
  QMutexLocker lock(&g_desktopMutex);
  g_desktopBackdrop = backdrop;
}

DesktopBackdrop desktopBackdrop() {
  QMutexLocker lock(&g_desktopMutex);
  return g_desktopBackdrop;
}

QStringList styleNames() {
  return {"Paper",   "Slate",   "Deep",  "Aurora", "Adaptive",
          "Outline", "Desktop", "Ember", "Raw"};
}

int migrateStyle(int style, int styleVersion) {
  int clamped = std::clamp(style, 0, 8);
  if (styleVersion < 2) {
    if (clamped == 6)
      clamped = 1; // Legacy Studio -> Slate
    else if (clamped == 7)
      clamped = 3; // Legacy Ambient -> Aurora
  }
  return clamped;
}

static QRect pixelRect(QSize size, QPointF from, QPointF to) {
  // Normalized integer edges can land a few ulps either side of a pixel
  // after serialization. Do not enlarge those crops by another pixel.
  const auto pixel = [](double value) {
    const double rounded = std::round(value);
    return std::abs(value - rounded) < 1e-7 ? rounded : value;
  };
  QRectF r(QPointF(pixel(from.x() * size.width()), pixel(from.y() * size.height())),
           QPointF(pixel(to.x() * size.width()), pixel(to.y() * size.height())));
  return r.normalized().toAlignedRect().intersected(QRect(QPoint(), size));
}

QRectF cropBounds(const QVector<Edit> &edits) {
  QRectF crop(0, 0, 1, 1);
  for (const Edit &edit : edits)
    if (edit.type == "crop") {
      const QRectF candidate(edit.from, edit.to);
      const QRectF clipped = candidate.normalized().intersected(QRectF(0, 0, 1, 1));
      if (clipped.width() > 0 && clipped.height() > 0)
        crop = clipped;
    }
  return crop;
}

static double annotationUnit(QSize size) {
  return std::max(2., std::min(size.width(), size.height()) / 240.);
}
static double annotationUnit(const QImage &source) {
  return annotationUnit(source.size());
}
int blurRadius(const Edit &edit, QSize size) {
  return std::clamp(qRound(annotationUnit(size) * 4 * edit.size), 2, 48);
}

double textSizeForPixels(int pixels, const QImage &source) {
  return std::clamp(pixels, 8, 4096) / (annotationUnit(source) * 6.);
}

int textPixelSize(const Edit &edit, const QImage &source) {
  return std::clamp(qRound(annotationUnit(source) * 6. * edit.size), 8, 4096);
}

struct TextLayout {
  QString visibleText;
  QSizeF size;
};

static TextLayout layoutText(const Edit &edit, const QImage &source,
                             const QFont &font) {
  const QFontMetrics metrics(font, &source);
  const double inset = std::max(4., textPixelSize(edit, source) * 0.27);
  const int lineLimit = std::max(1, qFloor((edit.textBox.width() > 0 ? edit.textBox.width() * source.width()
                                                     : source.width() * 0.85) - inset * 2));
  QStringList lines;
  for (const QString &paragraph : edit.text.split('\n')) {
    QString line;
    for (const QString &word : paragraph.split(' ')) {
      const QString candidate = line.isEmpty() ? word : line + ' ' + word;
      if (metrics.horizontalAdvance(candidate) <= lineLimit) {
        line = candidate;
        continue;
      }
      if (!line.isEmpty()) {
        lines.append(line);
        line.clear();
      }
      for (const QChar ch : word) {
        const QString next = line + ch;
        if (!line.isEmpty() && metrics.horizontalAdvance(next) > lineLimit) {
          lines.append(line);
          line.clear();
        }
        line += ch;
      }
    }
    lines.append(line);
  }
  int width = 1;
  for (const QString &line : lines)
    width = std::max(width, metrics.horizontalAdvance(line));
  return {lines.join('\n'),
          QSizeF(std::max(width + inset * 2, edit.textBox.width() * source.width()),
                 std::max(metrics.lineSpacing() * std::max(1, int(lines.size())) + inset * 2,
                          edit.textBox.height() * source.height()))};
}

QRectF annotationBounds(const Edit &edit, const QImage &source) {
  if (source.isNull())
    return {};
  const double unit = annotationUnit(source);
  const double markSize = std::clamp(edit.size, 0.5, 8.0);
  const QPointF anchor(edit.from.x() * source.width(),
                       edit.from.y() * source.height());
  QRectF pixels;
  if (edit.type == "text") {
    QFont font("sans-serif");
    font.setPixelSize(textPixelSize(edit, source));
    font.setWeight(QFont::DemiBold);
    pixels = QRectF(anchor, layoutText(edit, source, font).size);
  } else if (edit.type == "step") {
    pixels = QRectF(anchor - QPointF(unit * 5 * markSize, unit * 5 * markSize),
                    QSizeF(unit * 10 * markSize, unit * 10 * markSize));
  } else if (edit.type == "pen" && !edit.points.isEmpty()) {
    double left = 1., right = 0., top = 1., bottom = 0.;
    for (const QPointF &point : edit.points) {
      left = std::min(left, point.x());
      right = std::max(right, point.x());
      top = std::min(top, point.y());
      bottom = std::max(bottom, point.y());
    }
    return QRectF(QPointF(left, top), QPointF(right, bottom)).normalized();
  } else if (edit.type == "arrow" && std::abs(edit.curve) > 0.005) {
    const QPointF endPt(edit.to.x() * source.width(),
                        edit.to.y() * source.height());
    const QPointF delta = endPt - anchor;
    const QPointF mid = (anchor + endPt) * 0.5;
    const QPointF ctrl = mid + QPointF(-delta.y(), delta.x()) * edit.curve;
    // Exact quadratic Bezier bounding box (never the inflated control point).
    auto bezierRange = [](double p0, double p1, double p2) {
      double lo = std::min(p0, p2);
      double hi = std::max(p0, p2);
      const double denom = p0 - 2.0 * p1 + p2;
      if (std::abs(denom) > 1e-9) {
        const double t = (p0 - p1) / denom;
        if (t > 0.0 && t < 1.0) {
          const double inv = 1.0 - t;
          const double v = inv * inv * p0 + 2.0 * inv * t * p1 + t * t * p2;
          lo = std::min(lo, v);
          hi = std::max(hi, v);
        }
      }
      return std::pair(lo, hi);
    };
    const auto [minX, maxX] = bezierRange(anchor.x(), ctrl.x(), endPt.x());
    const auto [minY, maxY] = bezierRange(anchor.y(), ctrl.y(), endPt.y());
    pixels = QRectF(QPointF(minX, minY), QPointF(maxX, maxY)).normalized();
  } else {
    pixels = QRectF(anchor,
                    QPointF(edit.to.x() * source.width(),
                            edit.to.y() * source.height()))
                 .normalized();
  }
  return {pixels.x() / source.width(), pixels.y() / source.height(),
          pixels.width() / source.width(),
          pixels.height() / source.height()};
}

QRect cropPixels(QSize size, const QVector<Edit> &edits) {
  const QRect full(QPoint(), size);
  QRect region = full;
  for (const Edit &edit : edits)
    if (edit.type == "crop")
      region = pixelRect(size, edit.from, edit.to);
  return region.width() >= 2 && region.height() >= 2 ? region : full;
}

QImage cropImage(const QImage &image, const QVector<Edit> &edits) {
  if (image.isNull())
    return image;
  const QRect region = cropPixels(image.size(), edits);
  return region == image.rect() ? image : image.copy(region);
}

QImage applyEdits(const QImage &source, const QVector<Edit> &edits,
                  bool applyCrop, QString *error) {
  if (error) error->clear();
  QImage img = source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  if (img.isNull() || !img.bits()) {
    if (error) *error = "Could not allocate the edited image. Try again with a smaller image.";
    return {};
  }
  img.setDevicePixelRatio(1);
  QVector<const Edit *> steps;
  QVector<const Edit *> spotlights;
  for (const Edit &edit : edits) {
    if (edit.type == "step") steps.append(&edit);
    else if (edit.type == "spotlight") spotlights.append(&edit);
  }
  std::stable_sort(steps.begin(), steps.end(), [](const Edit *a, const Edit *b) {
    return a->stepOrder < b->stepOrder;
  });
  if (!spotlights.isEmpty()) {
    QPainter sp(&img);
    sp.setRenderHint(QPainter::Antialiasing);
    QPainterPath veil;
    veil.addRect(QRectF(QPointF(0, 0), QSizeF(img.size())));
    QPainterPath holes;
    double dimAlpha = 0.0;
    for (const Edit *spot : spotlights) {
      dimAlpha = std::max(
          dimAlpha,
          std::clamp(spot->opacity >= 0 ? spot->opacity : 0.58, 0.0, 1.0));
      const QRectF area =
          QRectF(QPointF(spot->from.x() * img.width(), spot->from.y() * img.height()),
                 QPointF(spot->to.x() * img.width(), spot->to.y() * img.height()))
              .normalized();
      const double rad = std::clamp(std::min(area.width(), area.height()) * 0.08, 4.0, 22.0);
      QPainterPath hole;
      hole.addRoundedRect(area, rad, rad);
      holes = holes.united(hole);
    }
    sp.setPen(Qt::NoPen);
    sp.setBrush(QColor(8, 12, 18, qRound(dimAlpha * 255.0)));
    sp.drawPath(veil.subtracted(holes));
    sp.setBrush(Qt::NoBrush);
    sp.setPen(QPen(QColor(255, 255, 255, 130), std::max(1.5, annotationUnit(img) * 0.6)));
    sp.drawPath(holes);
  }
  for (const Edit &edit : edits) {
    if (edit.type == "crop" || edit.type == "spotlight" || edit.type == "zoom")
      continue;
    QRect r = pixelRect(img.size(), edit.from, edit.to);
    if (edit.type == "blur" && r.width() > 1 && r.height() > 1) {
      const QImage region = img.copy(r);
      const int radius = blurRadius(edit, img.size());
      QImage horizontal(region.size(), region.format());
      QImage softened(region.size(), region.format());
      if (region.isNull() || horizontal.isNull() || softened.isNull()) {
        QPainter fallback(&img);
        fallback.setCompositionMode(QPainter::CompositionMode_Source);
        fallback.fillRect(r, QColor("#151a20"));
        if (error) *error = "Could not allocate blur buffers. The area was redacted instead. Try again with a smaller image.";
        continue;
      }
      for (int y = 0; y < region.height(); ++y) {
        const QRgb *src = reinterpret_cast<const QRgb *>(region.constScanLine(y));
        QRgb *dst = reinterpret_cast<QRgb *>(horizontal.scanLine(y));
        int red = 0, green = 0, blue = 0, alpha = 0;
        for (int x = -radius; x <= radius; ++x) {
          const QRgb pixel = src[std::clamp(x, 0, region.width() - 1)];
          red += qRed(pixel); green += qGreen(pixel);
          blue += qBlue(pixel); alpha += qAlpha(pixel);
        }
        const int count = radius * 2 + 1;
        for (int x = 0; x < region.width(); ++x) {
          dst[x] = qRgba(red / count, green / count, blue / count,
                         alpha / count);
          const QRgb remove = src[std::clamp(x - radius, 0, region.width() - 1)];
          const QRgb add = src[std::clamp(x + radius + 1, 0, region.width() - 1)];
          red += qRed(add) - qRed(remove);
          green += qGreen(add) - qGreen(remove);
          blue += qBlue(add) - qBlue(remove);
          alpha += qAlpha(add) - qAlpha(remove);
        }
      }
      for (int x = 0; x < region.width(); ++x) {
        int red = 0, green = 0, blue = 0, alpha = 0;
        for (int y = -radius; y <= radius; ++y) {
          const QRgb *row = reinterpret_cast<const QRgb *>(
              horizontal.constScanLine(std::clamp(y, 0, region.height() - 1)));
          const QRgb pixel = row[x];
          red += qRed(pixel); green += qGreen(pixel);
          blue += qBlue(pixel); alpha += qAlpha(pixel);
        }
        const int count = radius * 2 + 1;
        for (int y = 0; y < region.height(); ++y) {
          QRgb *row = reinterpret_cast<QRgb *>(softened.scanLine(y));
          row[x] = qRgba(red / count, green / count, blue / count,
                         alpha / count);
          const QRgb *removeRow = reinterpret_cast<const QRgb *>(
              horizontal.constScanLine(std::clamp(y - radius, 0, region.height() - 1)));
          const QRgb *addRow = reinterpret_cast<const QRgb *>(
              horizontal.constScanLine(std::clamp(y + radius + 1, 0, region.height() - 1)));
          red += qRed(addRow[x]) - qRed(removeRow[x]);
          green += qGreen(addRow[x]) - qGreen(removeRow[x]);
          blue += qBlue(addRow[x]) - qBlue(removeRow[x]);
          alpha += qAlpha(addRow[x]) - qAlpha(removeRow[x]);
        }
      }
      QPainter blurPainter(&img);
      blurPainter.setCompositionMode(QPainter::CompositionMode_Source);
      blurPainter.drawImage(r.topLeft(), softened);
      continue;
    }
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    const double unit = annotationUnit(img);
    const double markSize = std::clamp(edit.size, 0.5, 8.0);
    QPointF a(edit.from.x() * img.width(), edit.from.y() * img.height());
    QPointF b(edit.to.x() * img.width(), edit.to.y() * img.height());
    auto stroke = [&](const QPainterPath &path, bool fillHead = false) {
      const double width = unit * markSize;
      if (edit.outline && (edit.type == "arrow" || edit.type == "line" || edit.type == "pen")) {
        const QColor contrast = qGray(edit.color.rgb()) > 150 ? QColor("#151a20") : Qt::white;
        if (fillHead) p.fillPath(path, contrast);
        p.strokePath(path, QPen(contrast, width + std::max(2., width * .7),
                               Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
      }
      if (fillHead) p.fillPath(path, edit.color);
      p.strokePath(path, QPen(edit.color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    };
    if (edit.type == "redact") {
      // Opaque fill replaces pixels. No blur, reversible filter, or source
      // metadata in export.
      p.setCompositionMode(QPainter::CompositionMode_Source);
      p.fillRect(r, QColor("#151a20"));
    } else if (edit.type == "highlight") {
      QColor fill = edit.color;
      fill.setAlphaF(std::clamp(edit.opacity, 0., 1.));
      p.fillRect(r, fill);
      if (edit.opacity > 0) {
        p.setPen(QPen(edit.color, unit * 0.5));
        p.drawRect(r);
      }
    } else if (edit.type == "line" || edit.type == "box" ||
               edit.type == "ellipse") {
      QPainterPath path;
      if (edit.type == "line") { path.moveTo(a); path.lineTo(b); }
      else if (edit.type == "box") path.addRect(QRectF(a, b).normalized());
      else path.addEllipse(QRectF(a, b).normalized());
      if (edit.filled && edit.type != "line") {
        QColor fill = edit.background;
        fill.setAlphaF(std::clamp(edit.opacity, 0., 1.));
        p.fillPath(path, fill);
      }
      stroke(path);
    } else if (edit.type == "pen" && edit.points.size() >= 2) {
      QPainterPath path;
      path.moveTo(edit.points.first().x() * img.width(),
                  edit.points.first().y() * img.height());
      for (qsizetype i = 1; i < edit.points.size(); ++i)
        path.lineTo(edit.points[i].x() * img.width(),
                    edit.points[i].y() * img.height());
      stroke(path);
    } else if (edit.type == "arrow") {
      const QPointF delta = b - a;
      const double chord = std::hypot(delta.x(), delta.y());
      const double maxHead =
          edit.doubleHead ? std::max(2.0, chord * 0.42) : std::max(2.0, chord * 0.85);
      const double head = std::min(unit * 5 * markSize, maxHead);
      const bool filled = edit.arrowHead == "filled";
      const bool curved = std::abs(edit.curve) > 0.005;
      const QPointF ctrl =
          (a + b) * 0.5 + QPointF(-delta.y(), delta.x()) * edit.curve;
      const double endAngle =
          curved ? std::atan2(b.y() - ctrl.y(), b.x() - ctrl.x())
                 : std::atan2(b.y() - a.y(), b.x() - a.x());
      const QPointF endLeft =
          b - QPointF(std::cos(endAngle - 0.55), std::sin(endAngle - 0.55)) * head;
      const QPointF endRight =
          b - QPointF(std::cos(endAngle + 0.55), std::sin(endAngle + 0.55)) * head;
      const QPointF shaftEnd = filled ? (endLeft + endRight) * 0.5 : b;
      QPointF shaftStart = a;
      QPointF startLeft, startRight;
      if (edit.doubleHead) {
        const double startAngle =
            curved ? std::atan2(a.y() - ctrl.y(), a.x() - ctrl.x())
                   : std::atan2(a.y() - b.y(), a.x() - b.x());
        startLeft =
            a - QPointF(std::cos(startAngle - 0.55), std::sin(startAngle - 0.55)) * head;
        startRight =
            a - QPointF(std::cos(startAngle + 0.55), std::sin(startAngle + 0.55)) * head;
        if (filled)
          shaftStart = (startLeft + startRight) * 0.5;
      }
      QPainterPath shaftPath;
      shaftPath.moveTo(shaftStart);
      if (curved)
        shaftPath.quadTo(ctrl, shaftEnd);
      else
        shaftPath.lineTo(shaftEnd);
      stroke(shaftPath, false);
      QPainterPath headPath;
      headPath.moveTo(endLeft);
      headPath.lineTo(b);
      headPath.lineTo(endRight);
      if (filled)
        headPath.closeSubpath();
      if (edit.doubleHead) {
        headPath.moveTo(startLeft);
        headPath.lineTo(a);
        headPath.lineTo(startRight);
        if (filled)
          headPath.closeSubpath();
      }
      stroke(headPath, filled);
    } else if (edit.type == "step") {
      const int step = steps.indexOf(&edit) + 1;
      p.setPen(QPen(Qt::white, unit * 0.7));
      p.setBrush(edit.color);
      p.drawEllipse(a, unit * 5 * markSize, unit * 5 * markSize);
      QFont font("sans-serif");
      font.setPixelSize(qRound(unit * 5 * markSize));
      font.setWeight(QFont::DemiBold);
      p.setFont(font);
      p.setPen(edit.numberColor);
      p.drawText(
          QRectF(a - QPointF(unit * 5 * markSize, unit * 5 * markSize),
                 QSizeF(unit * 10 * markSize, unit * 10 * markSize)),
          Qt::AlignCenter, QString::number(edit.number > 0 ? edit.number : step));
    } else if (edit.type == "text") {
      QFont font("sans-serif");
      font.setPixelSize(textPixelSize(edit, img));
      font.setWeight(QFont::DemiBold);
      p.setFont(font);
      const QRectF normalized = annotationBounds(edit, img);
      const QString visibleText = layoutText(edit, img, font).visibleText;
      const QRectF box(normalized.x() * img.width(),
                       normalized.y() * img.height(),
                       normalized.width() * img.width(),
                       normalized.height() * img.height());
      const double inset = std::max(4., textPixelSize(edit, img) * 0.27);
      const QRectF content = box.adjusted(inset, 0, -inset, 0);
      const auto align = Qt::AlignVCenter |
          (edit.textAlign == "left" ? Qt::AlignLeft
           : edit.textAlign == "right" ? Qt::AlignRight : Qt::AlignHCenter);
      if (edit.textStyle == "box") {
        QColor fill = edit.background;
        fill.setAlphaF(std::clamp(edit.backgroundOpacity, 0.0, 1.0));
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawRoundedRect(box, unit * 1.3 * markSize,
                          unit * 1.3 * markSize);
      } else {
        p.setPen(QColor(0, 0, 0, 210));
        p.drawText(content.translated(std::max(1., unit * 0.6),
                                      std::max(1., unit * 0.6)),
                   align, visibleText);
      }
      p.setPen(edit.color);
      p.drawText(content, align, visibleText);
    }
  }
  return applyCrop ? cropImage(img, edits) : img;
}

QSize outputSize(QSize source, const Options &o, QMargins room) {
  if (source.isEmpty() || o.style == 8)
    return source;
  source = source.grownBy(room);
  const double rate = std::clamp(o.padding, 0.02, 0.22) *
                      (o.style == 5 ? 0.6 : 1.0);
  // Base the frame on the shorter edge so wide windows do not gain a huge
  // top and bottom matte. Outline deliberately uses a slimmer treatment.
  // Keep the upper bound generous enough for the full 22% padding slider up
  // through 4K (2160 * 0.22 = 475 px; Outline 0.6x = 285 px).
  const int pad = std::clamp(qRound(std::min(source.width(), source.height()) * rate),
                             o.style == 5 ? 8 : 16, o.style == 5 ? 320 : 520);
  int w = source.width() + pad * 2, h = source.height() + pad * 2;
  double aspect = o.aspect == 1   ? 1.
                  : o.aspect == 2 ? 16. / 9.
                  : o.aspect == 3 ? 4. / 3.
                  : o.aspect == 4 ? 9. / 16.
                                  : 0;
  if (aspect > 0) {
    if (double(w) / h < aspect)
      w = std::ceil(h * aspect);
    else
      h = std::ceil(w / aspect);
  }
  return {w, h};
}

static QColor hueColor(const QImage &img) {
  const QImage small =
      img.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation);
  std::array<double, 72> votes{};
  double opaquePixels = 0;
  for (int y = 0; y < small.height(); ++y)
    for (int x = 0; x < small.width(); ++x) {
      const QColor c = small.pixelColor(x, y);
      const double alpha = c.alphaF();
      opaquePixels += alpha;
      // Saturated highlights are useful evidence, including channels at 255.
      // Reject near-black noise and neutral chrome, not bright greens/reds.
      if (alpha < 0.1 || c.hsvSaturationF() < 0.12 || c.valueF() < 0.08)
        continue;
      const int bin = std::clamp(int(c.hsvHueF() * 72), 0, 71);
      votes[bin] += alpha * c.hsvSaturationF() * std::sqrt(c.valueF());
    }
  int dominant = 0;
  double best = 0;
  for (int bin = 0; bin < 72; ++bin) {
    double total = 0;
    for (int offset = -2; offset <= 2; ++offset)
      total += votes[(bin + offset + 72) % 72];
    if (total > best) {
      best = total;
      dominant = bin;
    }
  }
  if (best < std::max(2., opaquePixels * 0.008))
    return QColor("#888888"); // Neutral images get a neutral finish, not blue.
  double dx = 0, dy = 0;
  for (int offset = -2; offset <= 2; ++offset) {
    const int bin = (dominant + offset + 72) % 72;
    const double angle = (bin + 0.5) / 72 * 2 * M_PI;
    dx += std::cos(angle) * votes[bin];
    dy += std::sin(angle) * votes[bin];
  }
  double hue = std::atan2(dy, dx) / (2 * M_PI);
  if (hue < 0)
    hue += 1;
  return QColor::fromHsvF(hue, 0.6, 0.8);
}

// Three separable box passes approximate a Gaussian shadow at quarter
// resolution, working directly on flat alpha-only buffers.
static QImage shadowMask(QSize size, QRectF rect, double radius, int blur) {
  const int w = size.width(), h = size.height();
  if (w <= 0 || h <= 0)
    return {};
  QImage img(size, QImage::Format_ARGB32_Premultiplied);
  if (img.isNull())
    return {};
  img.fill(Qt::transparent);
  {
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(0, 0, 0, 70));
    p.drawRoundedRect(rect, radius, radius);
  }
  const int denom = blur * 2 + 1;
  std::vector<uint8_t> src;
  std::vector<uint8_t> tmp;
  std::vector<int> colSum;
  try {
    src.resize(size_t(w) * h);
    tmp.resize(size_t(w) * h);
    colSum.resize(size_t(w));
  } catch (const std::bad_alloc &) {
    return {};
  }
  for (int y = 0; y < h; ++y) {
    const auto *row = reinterpret_cast<const QRgb *>(img.constScanLine(y));
    uint8_t *dst = src.data() + size_t(y) * w;
    for (int x = 0; x < w; ++x)
      dst[x] = uint8_t(qAlpha(row[x]));
  }
  for (int pass = 0; pass < 3; ++pass) {
    // Horizontal pass: src -> tmp
    for (int y = 0; y < h; ++y) {
      const uint8_t *inRow = src.data() + size_t(y) * w;
      uint8_t *outRow = tmp.data() + size_t(y) * w;
      int sum = 0;
      const int initEnd = std::min(blur, w - 1);
      for (int i = 0; i <= initEnd; ++i)
        sum += inRow[i];
      for (int i = 0; i < w; ++i) {
        outRow[i] = uint8_t(sum / denom);
        const int addIdx = i + blur + 1;
        const int subIdx = i - blur;
        if (addIdx < w)
          sum += inRow[addIdx];
        if (subIdx >= 0)
          sum -= inRow[subIdx];
      }
    }
    // Vertical pass: tmp -> src (row-major sliding sums for cache locality)
    std::fill(colSum.begin(), colSum.end(), 0);
    const int initEnd = std::min(blur, h - 1);
    for (int y = 0; y <= initEnd; ++y) {
      const uint8_t *inRow = tmp.data() + size_t(y) * w;
      for (int x = 0; x < w; ++x)
        colSum[x] += inRow[x];
    }
    for (int y = 0; y < h; ++y) {
      uint8_t *outRow = src.data() + size_t(y) * w;
      for (int x = 0; x < w; ++x)
        outRow[x] = uint8_t(colSum[x] / denom);
      const int addY = y + blur + 1;
      const int subY = y - blur;
      if (addY < h && subY >= 0) {
        const uint8_t *addRow = tmp.data() + size_t(addY) * w;
        const uint8_t *subRow = tmp.data() + size_t(subY) * w;
        for (int x = 0; x < w; ++x)
          colSum[x] += int(addRow[x]) - int(subRow[x]);
      } else if (addY < h) {
        const uint8_t *addRow = tmp.data() + size_t(addY) * w;
        for (int x = 0; x < w; ++x)
          colSum[x] += addRow[x];
      } else if (subY >= 0) {
        const uint8_t *subRow = tmp.data() + size_t(subY) * w;
        for (int x = 0; x < w; ++x)
          colSum[x] -= subRow[x];
      }
    }
  }
  for (int y = 0; y < h; ++y) {
    auto *row = reinterpret_cast<QRgb *>(img.scanLine(y));
    const uint8_t *inRow = src.data() + size_t(y) * w;
    for (int x = 0; x < w; ++x)
      row[x] = QRgb(inRow[x]) << 24;
  }
  return img;
}

static bool hasDirect32BitRgb(QImage::Format format) {
  return format == QImage::Format_ARGB32 ||
         format == QImage::Format_ARGB32_Premultiplied ||
         format == QImage::Format_RGB32;
}

static QImage ensureEdgeFormat(const QImage &source) {
  return hasDirect32BitRgb(source.format())
             ? source
             : source.convertToFormat(QImage::Format_ARGB32);
}

// Visits one line of pixels along an edge, `depth` lines in from it, skipping
// rounded corners. Stops early when `visitor` returns false.
template <typename Visitor>
static bool visitEdgeLine(const QImage &image, int edge, int depth,
                          Visitor &&visitor) {
  const bool across = edge == 0 || edge == 2;
  const int length = across ? image.width() : image.height();
  const int corner = std::min(16, length / 10);
  const int count = length - 2 * corner;
  if (count <= 0)
    return false;
  const QRgb alphaMask =
      image.format() == QImage::Format_RGB32 ? 0xFF000000u : 0u;
  if (across) {
    const int y = edge == 0 ? depth : image.height() - 1 - depth;
    const auto *row = reinterpret_cast<const QRgb *>(image.constScanLine(y));
    for (int x = corner; x < length - corner; ++x)
      if (!visitor(row[x] | alphaMask))
        return false;
  } else {
    const int x = edge == 3 ? depth : image.width() - 1 - depth;
    const qsizetype stride = image.bytesPerLine();
    const uchar *ptr = image.constBits() + qsizetype(corner) * stride +
                       qsizetype(x) * sizeof(QRgb);
    for (int y = corner; y < length - corner; ++y, ptr += stride)
      if (!visitor((*reinterpret_cast<const QRgb *>(ptr)) | alphaMask))
        return false;
  }
  return true;
}

// Every inspected pixel must be opaque and close to `color`. For alpha == 255,
// premultiplied and unpremultiplied RGB channels are identical.
static bool edgeLineFlat(const QImage &image, int edge, int depth, QRgb color) {
  const int cr = qRed(color), cg = qGreen(color), cb = qBlue(color);
  return visitEdgeLine(image, edge, depth, [cr, cg, cb](QRgb pixel) {
    return qAlpha(pixel) == 255 &&
           std::abs(qRed(pixel) - cr) <= 8 &&
           std::abs(qGreen(pixel) - cg) <= 8 &&
           std::abs(qBlue(pixel) - cb) <= 8;
  });
}

static QRgb edgeColor(const QImage &image, int edge) {
  const bool premul = image.format() == QImage::Format_ARGB32_Premultiplied;
  std::array<std::array<int, 256>, 3> counts{};
  int total = 0;
  visitEdgeLine(image, edge, 0, [&](QRgb pixel) {
    if (premul) {
      const int a = qAlpha(pixel);
      if (a > 0 && a < 255)
        pixel = qUnpremultiply(pixel);
    }
    ++counts[0][qRed(pixel)];
    ++counts[1][qGreen(pixel)];
    ++counts[2][qBlue(pixel)];
    ++total;
    return true;
  });
  if (total == 0)
    return qRgb(0, 0, 0);
  int channel[3];
  for (int c = 0; c < 3; ++c) {
    int seen = 0, value = 0;
    while (value < 255 && (seen += counts[c][value]) * 2 < total)
      ++value;
    channel[c] = value;
  }
  return qRgb(channel[0], channel[1], channel[2]);
}

QMargins edgeRoom(const QImage &source) {
  if (source.isNull())
    return {};
  const QImage image = ensureEdgeFormat(source);
  // About 4 percent of the short side, at least 12 pixels: enough to read
  // as breathing room without changing the shape of the capture.
  const int shortSide = std::min(image.width(), image.height());
  if (shortSide < 120)
    return {};
  const int room = std::clamp(qRound(shortSide * 0.04), 12, 48);
  int add[4] = {0, 0, 0, 0}; // top, right, bottom, left
  for (int edge = 0; edge < 4; ++edge) {
    const QRgb color = edgeColor(image, edge);
    // A strip a few pixels wide has to be flat before it counts.
    int depth = 0;
    while (depth < room && edgeLineFlat(image, edge, depth, color))
      ++depth;
    if (depth >= 3)
      add[edge] = room - depth;
  }
  return {add[3], add[0], add[1], add[2]};
}
// The capture with its flat edges carried outward in their own color.
static QImage withEdgeRoom(const QImage &source, QMargins room) {
  if (room.isNull())
    return source;
  const QImage image =
      source.format() == QImage::Format_ARGB32_Premultiplied
          ? source
          : source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
  QImage result(image.size().grownBy(room), image.format());
  QPainter p(&result);
  const QRect inside(room.left(), room.top(), image.width(), image.height());
  // Sides first, then top and bottom across the full width, so corners
  // take the top or bottom color.
  if (room.left())
    p.fillRect(0, 0, room.left(), result.height(), QColor(edgeColor(image, 3)));
  if (room.right())
    p.fillRect(inside.right() + 1, 0, room.right(), result.height(),
               QColor(edgeColor(image, 1)));
  if (room.top())
    p.fillRect(0, 0, result.width(), room.top(), QColor(edgeColor(image, 0)));
  if (room.bottom())
    p.fillRect(0, inside.bottom() + 1, result.width(), room.bottom(),
               QColor(edgeColor(image, 2)));
  p.setCompositionMode(QPainter::CompositionMode_Source);
  p.drawImage(inside.topLeft(), image);
  return result;
}

Prepared prepare(const QImage &capture, QMargins room, bool computeHue) {
  Prepared prepared;
  if (capture.isNull())
    return prepared;
  prepared.source = capture;
  prepared.sourceSize = capture.size();
  prepared.room = room;
  prepared.framed = withEdgeRoom(capture, room);
  prepared.framedSize = prepared.framed.size();
  if (computeHue) {
    prepared.adaptiveHue = hueColor(prepared.framed);
    prepared.hasAdaptiveHue = true;
  }
  return prepared;
}

Prepared prepare(const QImage &capture) {
  return prepare(capture, edgeRoom(capture), false);
}

Prepared scaledPrepared(const Prepared &prepared, int maxEdge) {
  Prepared scaled = prepared;
  if (maxEdge <= 0)
    return scaled;
  auto fit = [maxEdge](const QImage &img) {
    if (img.isNull() || std::max(img.width(), img.height()) <= maxEdge)
      return img;
    return img.scaled(maxEdge, maxEdge, Qt::KeepAspectRatio,
                      Qt::SmoothTransformation);
  };
  scaled.source = fit(prepared.source);
  scaled.framed = prepared.framed.cacheKey() == prepared.source.cacheKey()
                      ? scaled.source
                      : fit(prepared.framed);
  return scaled;
}

QColor dominantHue(const QImage &image) {
  return image.isNull() ? QColor("#888888") : hueColor(image);
}

namespace {
QSize boundedCanvas(QSize size, int maxEdge, qint64 maxPixels,
                    bool evenDimensions) {
  if (size.isEmpty())
    return {};
  if (maxEdge > 0 && std::max(size.width(), size.height()) > maxEdge)
    size.scale(maxEdge, maxEdge, Qt::KeepAspectRatio);
  const qint64 pixels = qint64(size.width()) * size.height();
  if (maxPixels > 0 && pixels > maxPixels) {
    const double ratio = std::sqrt(double(maxPixels) / pixels);
    size = QSize(std::max(1, int(std::floor(size.width() * ratio))),
                 std::max(1, int(std::floor(size.height() * ratio))));
  }
  if (evenDimensions) {
    const auto even = [](int v) { return std::max(2, (v + 1) & ~1); };
    size = QSize(even(size.width()), even(size.height()));
  }
  return size;
}

void paintBackdrop(QPainter &p, const QRect &rect, const Options &o,
                   const QColor &adaptiveHue,
                   const DesktopBackdrop *desktopOverride) {
  const int w = rect.width(), h = rect.height();
  if (o.style == 6) {
    const DesktopBackdrop active =
        desktopOverride ? *desktopOverride : desktopBackdrop();
    const QImage wallpaper = loadDesktopWallpaper(active.wallpaperPath);
    if (!wallpaper.isNull()) {
      const QSizeF src = wallpaper.size();
      const double scale =
          std::max(double(w) / src.width(), double(h) / src.height());
      const double drawW = src.width() * scale;
      const double drawH = src.height() * scale;
      const QRectF dest(rect.x() + (w - drawW) / 2.0,
                        rect.y() + (h - drawH) / 2.0, drawW, drawH);
      p.drawImage(dest, wallpaper);
      // Subtle edge vignette so the framed capture pops cleanly off busy walls.
      QRadialGradient vignette(rect.center(), std::max(w, h) * 0.72);
      vignette.setColorAt(0.0, QColor(0, 0, 0, 18));
      vignette.setColorAt(1.0, QColor(0, 0, 0, 88));
      p.fillRect(rect, vignette);
      return;
    }
    // Theme-derived fallback when no static image wallpaper is set (e.g. video
    // wallpaper, non-Omarchy desktop, or headless tests).
    const QColor bg =
        active.valid && active.background.isValid()
            ? QColor(active.background.red(), active.background.green(),
                     active.background.blue())
            : QColor("#18202c");
    const QColor accent =
        active.valid && active.accent.isValid()
            ? QColor(active.accent.red(), active.accent.green(),
                     active.accent.blue())
            : QColor("#6b8afd");
    const QColor first = mixColor(bg, accent, 0.24);
    const QColor second = mixColor(bg, QColor("#090c12"), 0.32);
    QLinearGradient gradient(rect.topLeft(), rect.bottomRight());
    gradient.setColorAt(0.0, first);
    gradient.setColorAt(1.0, second);
    p.fillRect(rect, gradient);
    QRadialGradient glow(rect.x() + w * 0.82, rect.y() + h * 0.14,
                         std::max(w, h) * 0.85);
    QColor glowColor = accent;
    glowColor.setAlpha(115);
    glow.setColorAt(0.0, glowColor);
    glow.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, glow);
    return;
  }

  QColor first, second;
  switch (o.style) {
  case 0: // Paper: warm ivory-stone matte
    first = QColor("#f5f2eb");
    second = QColor("#dbd5ca");
    break;
  case 1: // Slate: refined dark neutral graphite
    first = QColor("#3e4656");
    second = QColor("#191d26");
    break;
  case 2: // Deep: midnight ocean teal
    first = QColor("#133a45");
    second = QColor("#081421");
    break;
  case 3: // Aurora: warm sunset-violet mesh
    first = QColor("#f5b99e");
    second = QColor("#6d5ea8");
    break;
  case 4: { // Adaptive: matches capture's dominant hue
    const QColor c = adaptiveHue.isValid() ? adaptiveHue : QColor("#888888");
    if (c.hsvSaturationF() < 0.01) {
      first = QColor("#dededb");
      second = QColor("#a6a6a2");
    } else {
      // Keep both stops in the captured hue family. Only lightness and
      // saturation change; adding a hue offset turned green captures cyan.
      first = QColor::fromHsvF(c.hsvHueF(), 0.38, 0.9);
      second = QColor::fromHsvF(c.hsvHueF(), 0.58, 0.6);
    }
    break;
  }
  case 5: // Outline: minimal flat matte
    first = QColor("#f8f9f6");
    second = first;
    break;
  default: // Ember (7): deep obsidian-plum twilight with warm amber-rose light
    first = QColor("#2a1c36");
    second = QColor("#130e1c");
    break;
  }

  QLinearGradient gradient(rect.topLeft(), rect.bottomRight());
  gradient.setColorAt(0.0, first);
  gradient.setColorAt(1.0, second);
  p.fillRect(rect, gradient);

  if (o.style == 0) {
    QRadialGradient lift(rect.x() + w * 0.2, rect.y() + h * 0.1,
                         std::max(w, h) * 0.85);
    lift.setColorAt(0.0, QColor(255, 255, 255, 70));
    lift.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, lift);
  } else if (o.style == 1) {
    QRadialGradient sheen(rect.x() + w * 0.18, rect.y() + h * 0.08,
                          std::max(w, h) * 0.8);
    sheen.setColorAt(0.0, QColor(156, 174, 206, 48));
    sheen.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, sheen);
  } else if (o.style == 2) {
    QRadialGradient glow(rect.x() + w * 0.8, rect.y() + h * 0.08,
                         std::max(w, h) * 0.85);
    glow.setColorAt(0.0, QColor(58, 178, 172, 115));
    glow.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, glow);
  } else if (o.style == 3) {
    QRadialGradient glow(rect.x() + w * 0.82, rect.y() + h * 0.08,
                         std::max(w, h) * 0.88);
    glow.setColorAt(0.0, QColor(255, 232, 196, 175));
    glow.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, glow);
    QRadialGradient depth(rect.x() + w * 0.12, rect.y() + h * 0.92,
                          std::max(w, h) * 0.72);
    depth.setColorAt(0.0, QColor(62, 46, 108, 115));
    depth.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, depth);
  } else if (o.style == 7) {
    QRadialGradient ember(rect.x() + w * 0.82, rect.y() + h * 0.16,
                          std::max(w, h) * 0.8);
    ember.setColorAt(0.0, QColor(232, 118, 92, 130));
    ember.setColorAt(0.45, QColor(168, 66, 102, 65));
    ember.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, ember);
    QRadialGradient dusk(rect.x() + w * 0.15, rect.y() + h * 0.88,
                         std::max(w, h) * 0.75);
    dusk.setColorAt(0.0, QColor(94, 72, 168, 90));
    dusk.setColorAt(1.0, Qt::transparent);
    p.fillRect(rect, dusk);
  }
}

void paintShadow(QPainter &p, const Layout &layout, const Options &o,
                 ShadowCache *sharedShadow) {
  if (layout.raw || o.style == 5)
    return;
  const QSize target = layout.canvasSize;
  const QRectF card = layout.cardRect;
  const double w = card.width(), h = card.height();
  const int divisor = 4;
  const QSize sz((target.width() + divisor - 1) / divisor,
                 (target.height() + divisor - 1) / divisor);
  const QRectF sr(card.x() / divisor, (card.y() + h * 0.025) / divisor,
                  w / divisor, h / divisor);
  const double shadowRadius = layout.cornerRadius / divisor;
  const int blur = std::max(1, int(std::min(w, h) * 0.028 / divisor));
  const QRect rect(QPoint(0, 0), target);
  if (sharedShadow) {
    if (sharedShadow->mask.isNull() || sharedShadow->size != sz ||
        sharedShadow->rect != sr ||
        !qFuzzyCompare(sharedShadow->radius + 1.0, shadowRadius + 1.0) ||
        sharedShadow->blur != blur) {
      sharedShadow->size = sz;
      sharedShadow->rect = sr;
      sharedShadow->radius = shadowRadius;
      sharedShadow->blur = blur;
      sharedShadow->mask = shadowMask(sz, sr, shadowRadius, blur);
    }
    if (!sharedShadow->mask.isNull())
      p.drawImage(rect, sharedShadow->mask);
  } else {
    const QImage mask = shadowMask(sz, sr, shadowRadius, blur);
    if (!mask.isNull())
      p.drawImage(rect, mask);
  }
}

void paintForeground(QPainter &p, const Layout &layout, const Options &o) {
  if (layout.raw)
    return;
  p.setBrush(Qt::NoBrush);
  p.setPen(QPen(o.style == 5 ? QColor(35, 45, 40, 80)
                             : QColor(255, 255, 255, 80),
                std::max(0.7, layout.scale)));
  p.drawRoundedRect(layout.cardRect, layout.cornerRadius, layout.cornerRadius);
}
} // namespace

Layout computeLayout(QSize framedSourceSize, const Options &o, int maxEdge,
                     qint64 maxPixels, bool evenDimensions) {
  Layout layout;
  if (framedSourceSize.isEmpty())
    return layout;
  if (o.style == 8) {
    layout.raw = true;
    layout.fullSize = framedSourceSize;
    layout.canvasSize =
        boundedCanvas(framedSourceSize, maxEdge, maxPixels, evenDimensions);
    layout.cardRect = QRectF(QPointF(0, 0), QSizeF(layout.canvasSize));
    layout.scale =
        double(layout.canvasSize.width()) / std::max(1, framedSourceSize.width());
    return layout;
  }
  const QSize full = outputSize(framedSourceSize, o);
  const QSize target =
      boundedCanvas(full, maxEdge, maxPixels, evenDimensions);
  const double scale =
      std::min({1.0, double(target.width()) / std::max(1, full.width()),
                double(target.height()) / std::max(1, full.height())});
  double w = framedSourceSize.width() * scale;
  double h = framedSourceSize.height() * scale;
  double x = (target.width() - w) / 2.0;
  double y = (target.height() - h) / 2.0;
  if (evenDimensions) {
    // Snap card placement to integer pixels so FFmpeg's integer pad/overlay
    // aligns exactly with the cutout hole without a sub-pixel seam.
    const int iw = std::max(2, int(std::lround(w)) & ~1);
    const int ih = std::max(2, int(std::lround(h)) & ~1);
    const int ix = std::max(0, (target.width() - iw) / 2);
    const int iy = std::max(0, (target.height() - ih) / 2);
    w = std::min(iw, target.width());
    h = std::min(ih, target.height());
    x = ix;
    y = iy;
  }
  layout.fullSize = full;
  layout.canvasSize = target;
  layout.cardRect = QRectF(x, y, w, h);
  layout.cornerRadius = std::min(w, h) * 0.016;
  layout.scale = scale;
  layout.raw = false;
  return layout;
}

Assets renderAssets(const Layout &layout, const Options &o,
                    const QColor &adaptiveHue, ShadowCache *sharedShadow,
                    const DesktopBackdrop *desktop) {
  Assets assets;
  assets.layout = layout;
  if (layout.canvasSize.isEmpty())
    return assets;

  assets.contentMask =
      QImage(layout.canvasSize, QImage::Format_ARGB32_Premultiplied);
  if (!assets.contentMask.isNull()) {
    assets.contentMask.fill(Qt::transparent);
    QPainter mp(&assets.contentMask);
    mp.setRenderHint(QPainter::Antialiasing);
    mp.setPen(Qt::NoPen);
    mp.setBrush(Qt::white);
    if (layout.raw)
      mp.fillRect(assets.contentMask.rect(), Qt::white);
    else
      mp.drawRoundedRect(layout.cardRect, layout.cornerRadius,
                         layout.cornerRadius);
  }

  if (layout.raw)
    return assets;

  assets.backdrop =
      QImage(layout.canvasSize, QImage::Format_ARGB32_Premultiplied);
  if (!assets.backdrop.isNull()) {
    assets.backdrop.fill(Qt::transparent);
    QPainter bp(&assets.backdrop);
    bp.setRenderHints(QPainter::Antialiasing |
                      QPainter::SmoothPixmapTransform);
    paintBackdrop(bp, assets.backdrop.rect(), o, adaptiveHue, desktop);
    paintShadow(bp, layout, o, sharedShadow);
  }

  assets.foreground =
      QImage(layout.canvasSize, QImage::Format_ARGB32_Premultiplied);
  if (!assets.foreground.isNull()) {
    assets.foreground.fill(Qt::transparent);
    QPainter fp(&assets.foreground);
    fp.setRenderHint(QPainter::Antialiasing);
    paintForeground(fp, layout, o);
  }

  if (!assets.backdrop.isNull() && !assets.contentMask.isNull()) {
    assets.overlay = assets.backdrop.copy();
    QPainter op(&assets.overlay);
    op.setCompositionMode(QPainter::CompositionMode_DestinationOut);
    op.drawImage(QPoint(0, 0), assets.contentMask);
    if (!assets.foreground.isNull()) {
      op.setCompositionMode(QPainter::CompositionMode_SourceOver);
      op.drawImage(QPoint(0, 0), assets.foreground);
    }
  }
  return assets;
}

QImage compose(const Prepared &prepared, const Options &o, int maxEdge,
               qint64 maxPixels, ShadowCache *sharedShadow) {
  const QImage &capture = prepared.source;
  if (capture.isNull())
    return {};
  const QSize logicalSource =
      prepared.sourceSize.isValid() ? prepared.sourceSize : capture.size();
  if (o.style == 8) {
    const Layout layout =
        computeLayout(logicalSource, o, maxEdge, maxPixels, false);
    return layout.canvasSize == capture.size()
               ? capture
               : capture.scaled(layout.canvasSize, Qt::IgnoreAspectRatio,
                                Qt::SmoothTransformation);
  }
  const QImage &source =
      prepared.framed.isNull() ? capture : prepared.framed;
  const QSize logicalFramed =
      prepared.framedSize.isValid() ? prepared.framedSize : source.size();
  const Layout layout =
      computeLayout(logicalFramed, o, maxEdge, maxPixels, false);
  QImage result(layout.canvasSize, QImage::Format_ARGB32_Premultiplied);
  if (result.isNull())
    return {};
  result.fill(Qt::transparent);
  QPainter p(&result);
  p.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
  const QColor hue =
      o.style == 4
          ? (prepared.hasAdaptiveHue ? prepared.adaptiveHue : hueColor(source))
          : QColor();
  const DesktopBackdrop *desktopOverride =
      prepared.desktop ? &(*prepared.desktop) : nullptr;
  paintBackdrop(p, result.rect(), o, hue, desktopOverride);
  paintShadow(p, layout, o, sharedShadow);
  QPainterPath clip;
  clip.addRoundedRect(layout.cardRect, layout.cornerRadius,
                      layout.cornerRadius);
  p.save();
  p.setClipPath(clip);
  p.drawImage(layout.cardRect, source);
  p.restore();
  paintForeground(p, layout, o);
  return result;
}

QImage compose(const QImage &capture, const Options &o, int maxEdge,
               qint64 maxPixels) {
  if (capture.isNull())
    return {};
  if (o.style == 8) {
    Prepared raw;
    raw.source = capture;
    return compose(raw, o, maxEdge, maxPixels);
  }
  return compose(prepare(capture), o, maxEdge, maxPixels);
}

QImage demoImage(int variant) {
  QImage img(1280, 800, QImage::Format_ARGB32_Premultiplied);
  img.fill(QColor("#f8f9f5"));
  QPainter p(&img);
  p.setRenderHint(QPainter::Antialiasing);
  auto text = [&](int x, int y, QString t, int size,
                  QColor color = QColor("#252d2a"), bool bold = false) {
    QFont f("sans-serif");
    f.setPixelSize(size);
    f.setWeight(bold ? QFont::DemiBold : QFont::Normal);
    p.setFont(f);
    p.setPen(color);
    p.drawText(x, y, t);
  };
  auto box = [&](QRectF r, QColor c, int radius = 12) {
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawRoundedRect(r, radius, radius);
  };
  if (variant == 1) {
    img.fill(QColor("#19212b"));
    text(42, 52, "~/projects/atlas", 18, QColor("#9faab7"));
    text(1170, 52, "zsh", 17, QColor("#738193"));
    p.setPen(QColor("#303a47"));
    p.drawLine(0, 80, 1280, 80);
    text(46, 143, "❯  git status", 23, QColor("#d0eaae"));
    text(46, 193, "On branch main", 22, QColor("#d6dce4"));
    text(46, 235, "Your branch is up to date with 'origin/main'.", 22,
         QColor("#9faab7"));
    text(46, 315, "❯  pnpm run build", 23, QColor("#d0eaae"));
    text(46, 382, "vite v6.2.0 building for production...", 22,
         QColor("#9faab7"));
    text(46, 438, "✓  142 modules transformed.", 22, QColor("#afdab7"));
    text(46, 488, "dist/index.html                    0.62 kB", 22,
         QColor("#d6dce4"));
    text(46, 532, "dist/assets/index.css             12.48 kB", 22,
         QColor("#d6dce4"));
    text(46, 576, "dist/assets/index.js              48.21 kB", 22,
         QColor("#d6dce4"));
    text(46, 652, "✓  built in 384ms", 22, QColor("#afdab7"));
    text(46, 735, "❯", 24, QColor("#d0eaae"));
    return img;
  }
  box(QRectF(0, 0, 224, 800), QColor("#eef0e9"), 0);
  box(QRectF(28, 27, 29, 29), QColor("#476b4e"), 9);
  text(70, 51, "noon", 28, QColor("#263d2c"), true);
  text(31, 116, "WORKSPACE", 11, QColor("#81897c"), true);
  box(QRectF(16, 134, 190, 43), QColor("#dde5d6"), 8);
  text(36, 162, "Overview", 15, QColor("#35553a"), true);
  text(36, 213, "Projects", 15, QColor("#687062"));
  text(36, 261, "Activity", 15, QColor("#687062"));
  text(36, 309, "Team", 15, QColor("#687062"));
  text(31, 742, "Made room for good work.", 12, QColor("#81897c"));
  text(265, 49, "Workspace  /  Overview", 13, QColor("#8a9285"));
  box(QRectF(1185, 23, 36, 36), QColor("#e0e6d6"), 18);
  text(1193, 47, "JS", 13, QColor("#42613d"), true);
  text(269, 129, "A little progress, every day.", 32, QColor("#26362a"), true);
  text(270, 164, "Your team's work, with a little more breathing room.", 16,
       QColor("#838d7c"));
  box(QRectF(1081, 104, 153, 40), QColor("#3f6044"), 8);
  text(1101, 130, "+  New project", 14, Qt::white, true);
  const QStringList labels = {"Projects in motion", "Tasks completed",
                              "Focus time"},
                    values = {"12", "148", "32.5 h"},
                    deltas = {"3 ready to ship", "↑  18% this week",
                              "↑  6.2 h this week"};
  for (int i = 0; i < 3; ++i) {
    int x = 269 + i * 327;
    box(QRectF(x, 207, 310, 159), Qt::white);
    text(x + 23, 243, labels[i], 14, QColor("#858d7d"));
    text(x + 23, 300, values[i], 39, QColor("#2c3f2d"), true);
    text(x + 23, 340, deltas[i], 12, QColor("#6c8760"));
  }
  box(QRectF(269, 389, 637, 357), Qt::white);
  text(293, 426, "Steady momentum", 18, QColor("#354735"), true);
  text(293, 451, "Completed tasks over the last seven days", 12,
       QColor("#919888"));
  int bars[] = {92, 140, 117, 190, 170, 227, 252};
  for (int i = 0; i < 7; ++i) {
    int x = 314 + i * 80;
    box(QRectF(x, 699 - bars[i], 37, bars[i]),
        QColor(i == 6 ? "#456b46" : "#dae6cc"), 6);
    text(x + 7, 723, QStringList{"M", "T", "W", "T", "F", "S", "S"}[i], 11,
         QColor("#8a9381"));
  }
  box(QRectF(930, 389, 303, 357), QColor("#e6eddd"));
  text(953, 427, "Up next", 18, QColor("#354735"), true);
  QStringList titles = {"A calmer homepage", "Summer collection",
                        "The small details"};
  for (int i = 0; i < 3; ++i) {
    int y = 476 + i * 83;
    box(QRectF(953, y - 13, 18, 18), QColor("#d4dec7"), 5);
    text(983, y + 1, titles[i], 13, QColor("#4b6044"), true);
    text(983, y + 23, i == 0 ? "Design  ·  Today" : "In progress  ·  This week",
         11, QColor("#8a967e"));
  }
  return img;
}
} // namespace Frame
