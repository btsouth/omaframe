#pragma once
#include <QImage>
#include <QMargins>
#include <QRectF>
#include <QString>
#include <QVector>
#include <optional>

namespace Frame {
struct DesktopBackdrop {
  QString wallpaperPath;
  QColor background;
  QColor accent;
  bool valid = false;
  bool operator==(const DesktopBackdrop &) const = default;
};
/** Updates the shared Omarchy desktop wallpaper/theme backdrop used by the
 *  Desktop finish when a caller does not supply an explicit snapshot. */
void setDesktopBackdrop(const DesktopBackdrop &backdrop);
DesktopBackdrop desktopBackdrop();

struct Edit {
  QString type;
  QPointF from;
  QPointF to;
  QString text;
  QColor color = QColor("#e75439");
  double size = 1.0;
  QString textStyle = "box";
  QString textAlign = "center";
  QColor background = QColor("#151a20");
  double backgroundOpacity = 1.0;
  QVector<QPointF> points;
  /** Seconds on the source video while the mark shows. Screenshots ignore
   *  them. A negative end means until the end of the clip. */
  double start = 0;
  double end = -1;
  /** The number a step shows. 0 counts the remaining steps by creation order. */
  int number = 0;
  /** Optional text box dimensions, as fractions of the source. Zero sizes to content. */
  QSizeF textBox = {0, 0};
  bool outline = false;
  QString arrowHead = "open";
  double curve = 0.0;
  bool doubleHead = false;
  bool filled = false;
  double opacity = 95. / 255.;
  QColor numberColor = Qt::white;
  /** Stable creation order. Older drafts use their array order. */
  int stepOrder = 0;
  bool operator==(const Edit &) const = default;
};
struct Options {
  int style = 0;
  double padding = 0.05;
  int aspect = 0;
};
QStringList styleNames();
/** Migrates legacy finish indexes from v0.12.1 (`styleVersion < 2`), where
 *  index 6 was Studio and index 7 was Ambient, so existing settings and drafts
 *  do not unexpectedly switch to Desktop wallpaper or Ember. */
int migrateStyle(int style, int styleVersion);
QRectF cropBounds(const QVector<Edit> &edits);
/** The source pixels actually displayed, including outward rounding. */
QRect cropPixels(QSize size, const QVector<Edit> &edits);
QRectF annotationBounds(const Edit &edit, const QImage &source);
int textPixelSize(const Edit &edit, const QImage &source);
/** How far a blur mark spreads each pixel, in pixels of an image of `size`. */
int blurRadius(const Edit &edit, QSize size);
double textSizeForPixels(int pixels, const QImage &source);
QImage cropImage(const QImage &image, const QVector<Edit> &edits);
QImage applyEdits(const QImage &source, const QVector<Edit> &edits,
                  bool applyCrop = true, QString *error = nullptr);
/** Room to add past each edge of a capture whose edge is one flat color
 *  and which ends close to its content. Zero on edges that are not flat or
 *  already have room. */
QMargins edgeRoom(const QImage &source);
/** Dominant hue for the Adaptive finish; neutral gray for desaturated images. */
QColor dominantHue(const QImage &image);
/** Shared geometry for framing both screenshots and videos. */
struct Layout {
  QSize fullSize;
  QSize canvasSize;
  QRectF cardRect;
  double cornerRadius = 0;
  double scale = 1.0;
  bool raw = false;
  bool operator==(const Layout &) const = default;
};
struct ShadowCache {
  QSize size;
  QRectF rect;
  double radius = 0;
  int blur = 0;
  QImage mask;
};
/** Precomputed framing layers that QML video preview and FFmpeg export share
 *  with the screenshot compositor. */
struct Assets {
  Layout layout;
  /** Opaque backdrop plus drop shadow, sized to `layout.canvasSize`. */
  QImage backdrop;
  /** White antialiased rounded-rect mask on transparent, sized to
   *  `layout.canvasSize`. */
  QImage contentMask;
  /** Hairline card border on transparent, sized to `layout.canvasSize`. */
  QImage foreground;
  /** Single-pass overlay: backdrop + shadow with the rounded card region
   *  punched transparent and the hairline border painted on top. */
  QImage overlay;
};
/** Computes canvas and card geometry for an already edge-padded source size.
 *  When `evenDimensions` is true (for H.264/yuv420p video), `canvasSize` is
 *  rounded to even pixels and `cardRect` is centered inside it. */
Layout computeLayout(QSize framedSourceSize, const Options &options,
                     int maximumEdge = 0, qint64 maximumPixels = 0,
                     bool evenDimensions = false);
/** Renders reusable backdrop, content mask and foreground border layers for
 *  `layout`. Passing `desktop` overrides the shared desktop backdrop snapshot. */
Assets renderAssets(const Layout &layout, const Options &options,
                    const QColor &adaptiveHue = {},
                    ShadowCache *sharedShadow = nullptr,
                    const DesktopBackdrop *desktop = nullptr);
/** Precomputed framing inputs so composing multiple styles or options for the
 *  same source avoids repeated edge inspection, padding, and hue sampling. */
struct Prepared {
  QImage source;
  QSize sourceSize;
  QImage framed;
  QSize framedSize;
  QMargins room;
  QColor adaptiveHue;
  bool hasAdaptiveHue = false;
  std::optional<DesktopBackdrop> desktop;
};
Prepared prepare(const QImage &capture);
Prepared prepare(const QImage &capture, QMargins room, bool computeHue = false);
/** Downscales the raster payloads inside `prepared` to fit within `maxEdge`
 *  while preserving logical sourceSize/framedSize so padding and aspect ratios
 *  still match the full-resolution frame. */
Prepared scaledPrepared(const Prepared &prepared, int maxEdge);
/** The framed image. Flat edges get their edgeRoom first, except on Raw.
 *  Size caps apply after framing and before allocating the result. */
QImage compose(const QImage &source, const Options &options,
               int maximumEdge = 0, qint64 maximumPixels = 0);
/** Same as compose(source, ...), reusing precomputed framing inputs and an
 *  optional quarter-resolution shadow mask across styles with matching layout. */
QImage compose(const Prepared &prepared, const Options &options,
               int maximumEdge = 0, qint64 maximumPixels = 0,
               ShadowCache *sharedShadow = nullptr);
QImage demoImage(int variant = 0);
/** The size compose() gives an image of `source` pixels with `room` from
 *  edgeRoom(). */
QSize outputSize(QSize source, const Options &options, QMargins room = {});
} // namespace Frame
