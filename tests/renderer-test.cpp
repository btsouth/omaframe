#include "renderer.hpp"
#include <QLinearGradient>
#include <QPainter>
#include <QTemporaryDir>
#include <QTest>

class RendererTest : public QObject {
  Q_OBJECT
private slots:
  void missingRasterReportsRenderFailure() {
    QString error;
    QVERIFY(Frame::applyEdits({}, {{"blur", {0, 0}, {1, 1}}}, true, &error).isNull());
    QVERIFY(!error.isEmpty());
    QImage source(40, 30, QImage::Format_RGB32);
    source.fill(Qt::white);
    QVERIFY(!Frame::applyEdits(source, {{"blur", {0, 0}, {1, 1}}}, true, &error).isNull());
    QVERIFY(error.isEmpty());
  }
  void contrastOutlinesKeepLightStrokesVisible() {
    QImage white(600, 400, QImage::Format_ARGB32_Premultiplied);
    white.fill(Qt::white);
    for (const auto *type : {"line", "pen", "arrow"}) {
      Frame::Edit edit{type, {.2, .5}, {.8, .5}};
      edit.color = Qt::white;
      edit.size = 2;
      if (edit.type == "pen") edit.points = {{.2,.5}, {.8,.5}};
      QCOMPARE(Frame::applyEdits(white, {edit}), white);
      edit.outline = true;
      const QImage outlined = Frame::applyEdits(white, {edit});
      int dark = 0;
      for (int y = 180; y < 220; ++y)
        for (int x = 120; x < 480; ++x)
          dark += qGray(outlined.pixel(x,y)) < 100;
      QVERIFY2(dark > 200, type);
    }
  }
  void adaptiveKeepsDominantHue_data() {
    QTest::addColumn<QColor>("color");
    QTest::newRow("bright-green") << QColor("#00ff00");
    QTest::newRow("forest-green") << QColor("#087934");
    QTest::newRow("warm-red-wrap") << QColor("#d50818");
    QTest::newRow("gold") << QColor("#e8c724");
  }
  void adaptiveKeepsDominantHue() {
    QFETCH(QColor, color);
    QImage source(600, 400, QImage::Format_ARGB32_Premultiplied);
    source.fill(color);
    QPainter p(&source);
    p.fillRect(0, 0, 600, 50, QColor("#eeeeee"));
    p.fillRect(0, 350, 600, 50, QColor("#151515"));
    p.end();
    auto result = Frame::compose(source, {4, 0.12, 0});
    for (QPoint point :
         {QPoint(0, 0), QPoint(result.width() - 1, result.height() - 1)}) {
      const QColor border = result.pixelColor(point);
      double delta = std::abs(border.hsvHueF() - color.hsvHueF());
      delta = std::min(delta, 1. - delta);
      QVERIFY2(delta < 0.035, qPrintable(border.name()));
      QVERIFY(border.hsvSaturationF() > 0.25);
    }
  }
  void adaptiveNeutralIgnoresTinyAccent() {
    QImage source(600, 400, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#383838"));
    QPainter p(&source);
    p.fillRect(0, 0, 5, 5, Qt::blue);
    p.end();
    auto result = Frame::compose(source, {4, 0.12, 0});
    QVERIFY(result.pixelColor(0, 0).hsvSaturationF() < 0.05);
  }
  void rawPreservesPixels() {
    QImage source(127, 81, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#e21c87"));
    auto result = Frame::compose(source, {8, 0.09, 2});
    QCOMPARE(result, source);
  }
  void allStylesKeepSizeAndContent() {
    QImage source(800, 500, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#e21c87"));
    for (int style = 0; style < 8; ++style) {
      auto options = Frame::Options{};
      options.style = style;
      const QImage result = Frame::compose(source, options);
      QCOMPARE(result.size(), style == 5 ? QSize(830, 530) : QSize(850, 550));
      QCOMPARE(result.pixelColor(result.width() / 2, result.height() / 2),
               QColor("#e21c87"));
      QVERIFY(result.pixelColor(0, 0) != QColor("#e21c87"));
    }
  }
  // A dialog cropped tight: flat background, text a few pixels from the
  // left and top edges.
  static QImage crampedCapture() {
    QImage source(800, 500, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#1e1e2e"));
    QPainter p(&source);
    p.fillRect(4, 4, 300, 20, QColor("#cdd6f4"));
    p.fillRect(4, 200, 700, 20, QColor("#cdd6f4"));
    return source;
  }
  void crampedFlatEdgesGetRoom() {
    const QImage source = crampedCapture();
    // Room is 4 percent of the short side, less what the edge already has.
    const QMargins room = Frame::edgeRoom(source);
    QCOMPARE(room.left(), 16);
    QCOMPARE(room.top(), 16);
    // Right and bottom already have more than enough flat space.
    QCOMPARE(room.right(), 0);
    QCOMPARE(room.bottom(), 0);
    const Frame::Options options{};
    const QImage framed = Frame::compose(source, options);
    QCOMPARE(framed.size(), Frame::outputSize(source.size(), options, room));
    QVERIFY(framed.width() > Frame::outputSize(source.size(), options).width());
    // Raw is the capture, untouched.
    QCOMPARE(Frame::compose(source, {8, 0.05, 0}), source);
  }
  void busyEdgesGetNoRoom() {
    // A photo or a gradient reaches the edge; nothing can be carried out.
    QImage source(800, 500, QImage::Format_ARGB32_Premultiplied);
    QPainter p(&source);
    QLinearGradient gradient(0, 0, 800, 500);
    gradient.setColorAt(0, Qt::darkBlue);
    gradient.setColorAt(1, QColor("#e8b6d3"));
    p.fillRect(source.rect(), gradient);
    p.end();
    QVERIFY(Frame::edgeRoom(source).isNull());
    // Text that touches the edge makes it busy too.
    QImage touching = crampedCapture();
    QPainter t(&touching);
    for (int x = 0; x < 800; x += 6)
      t.fillRect(x, 0, 3, 12, QColor("#cdd6f4"));
    t.end();
    QCOMPARE(Frame::edgeRoom(touching).top(), 0);
    // A capture that already has room, or is one color, keeps its size.
    QImage solid(800, 500, QImage::Format_ARGB32_Premultiplied);
    solid.fill(QColor("#e21c87"));
    QVERIFY(Frame::edgeRoom(solid).isNull());
  }
  void roundedCornersDoNotHideAFlatEdge() {
    QImage source = crampedCapture();
    QPainter p(&source);
    // The wallpaper behind a rounded window corner.
    for (QPoint corner : {QPoint(0, 0), QPoint(790, 0), QPoint(0, 490), QPoint(790, 490)})
      p.fillRect(QRect(corner, QSize(10, 10)), Qt::green);
    p.end();
    QCOMPARE(Frame::edgeRoom(source).left(), 16);
  }
  void tallScrollbarKeepsItsOriginalWidth_data() {
    QTest::addColumn<int>("height");
    QTest::newRow("window") << 1000;
    QTest::newRow("scrollshot") << 6000;
    QTest::newRow("long-scrollshot") << 16000;
  }
  void tallScrollbarKeepsItsOriginalWidth() {
    QFETCH(int, height);
    constexpr int width = 800, gutter = 15;
    const QColor track("#2c2c2c");
    QImage source(width, height, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#0c0b0c"));
    QPainter p(&source);
    p.fillRect(width - gutter, 50, gutter, height - 74, track);
    p.fillRect(width - gutter + 3, 90, gutter - 6, 100, Qt::gray);
    // Chrome occupies less than two percent of a tall scrollshot. It must
    // still prevent the scrollbar track being extended through those rows.
    QLinearGradient chrome(0, 0, width, 0);
    chrome.setColorAt(0, QColor("#203830"));
    chrome.setColorAt(1, QColor("#364056"));
    p.fillRect(0, 0, width, 50, chrome);
    p.fillRect(0, height - 24, width, 24, chrome);
    p.fillRect(width - 9, 20, 6, 6, Qt::white);
    p.end();
    QCOMPARE(Frame::edgeRoom(source), QMargins());
    for (int angle : {90, 180, 270})
      QCOMPARE(Frame::edgeRoom(source.transformed(QTransform().rotate(angle))),
               QMargins());
    for (int style = 0; style < 8; ++style) {
      const Frame::Options options{style, 0.05, 0};
      const QImage framed = Frame::compose(source, options);
      QCOMPARE(framed.size(), Frame::outputSize(source.size(), options));
      int grayPixels = 0;
      for (int x = 0; x < framed.width(); ++x)
        grayPixels += framed.pixelColor(x, framed.height() / 2) == track;
      // The outline can cover the last pixel; framing cannot add track.
      QVERIFY(grayPixels >= gutter - 2 && grayPixels <= gutter);
    }
    QCOMPARE(Frame::compose(source, {8, 0.05, 0}), source);
  }
  void paddingFitsSmallAndLargeCaptures() {
    const auto options = Frame::Options{};
    QCOMPARE(Frame::outputSize({200, 100}, options), QSize(232, 132));
    // 5% of 2160 is 108 px on each side -> 3840+216 x 2160+216.
    QCOMPARE(Frame::outputSize({3840, 2160}, options), QSize(4056, 2376));
    auto outline = options;
    outline.style = 5;
    // Outline uses 0.6x rate: round(2160 * 0.05 * 0.6) = 65 px per side.
    QCOMPARE(Frame::outputSize({3840, 2160}, outline), QSize(3970, 2290));
    // Padding slider grows cleanly past 8% all the way to 22% on 1080p and 4K.
    const QSize hd8 = Frame::outputSize({1920, 1080}, {0, 0.08, 0});
    const QSize hd15 = Frame::outputSize({1920, 1080}, {0, 0.15, 0});
    const QSize hd22 = Frame::outputSize({1920, 1080}, {0, 0.22, 0});
    QVERIFY(hd15.width() > hd8.width() && hd15.height() > hd8.height());
    QVERIFY(hd22.width() > hd15.width() && hd22.height() > hd15.height());
    const QSize uhd8 = Frame::outputSize({3840, 2160}, {0, 0.08, 0});
    const QSize uhd22 = Frame::outputSize({3840, 2160}, {0, 0.22, 0});
    QVERIFY(uhd22.width() > uhd8.width() && uhd22.height() > uhd8.height());
  }
  void aspectNeverCropsSource() {
    const QSize landscape(1920, 1080);
    for (int aspect = 1; aspect <= 4; ++aspect) {
      auto s = Frame::outputSize(landscape, {0, 0.09, aspect});
      QVERIFY(s.width() > 1920);
      QVERIFY(s.height() > 1080);
    }
    QCOMPARE(Frame::outputSize(landscape, {0, 0.09, 1}).width(),
             Frame::outputSize(landscape, {0, 0.09, 1}).height());
  }
  void redactionReplacesAlphaAndColor() {
    QImage source(100, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor(240, 0, 255, 80));
    auto result =
        Frame::applyEdits(source, {{"redact", {0.1, 0.2}, {0.6, 0.7}}});
    QCOMPARE(result.pixelColor(20, 30), QColor("#151a20"));
    QCOMPARE(result.pixelColor(59, 69).alpha(), 255);
    QCOMPARE(result.pixel(0, 0), source.pixel(0, 0));
    QVERIFY(source.pixelColor(20, 30) != result.pixelColor(20, 30));
  }
  void cropAndAnnotationsUseSourceCoordinates() {
    QImage source(200, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    auto result = Frame::applyEdits(
        source, {{"redact", {0.5, 0}, {0.75, 1}},
                 {"crop", {0.25, 0}, {0.75, 1}}});
    QCOMPARE(result.size(), QSize(100, 100));
    QCOMPARE(result.pixelColor(75, 50), QColor("#151a20"));
    QCOMPARE(result.pixelColor(25, 50), QColor(Qt::white));
    auto reframed = Frame::applyEdits(
        source, {{"redact", {0.5, 0}, {0.75, 1}},
                 {"crop", {0.5, 0}, {1, 1}}});
    QCOMPARE(reframed.size(), QSize(100, 100));
    QCOMPARE(reframed.pixelColor(25, 50), QColor("#151a20"));
    QCOMPARE(reframed.pixelColor(75, 50), QColor(Qt::white));
    QCOMPARE(Frame::applyEdits(source, {{"redact", {0.5, 0}, {0.75, 1}},
                                       {"crop", {0.25, 0}, {0.75, 1}}}, false).size(),
             source.size());
  }
  void shapeToolsDrawOnlyTheirOutlines() {
    QImage source(200, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    auto box = Frame::applyEdits(source, {{"box", {0.1, 0.1}, {0.3, 0.5}}});
    QVERIFY(box.pixelColor(20, 10) != QColor(Qt::white));
    QCOMPARE(box.pixelColor(40, 30), QColor(Qt::white));
    auto oval = Frame::applyEdits(source, {{"ellipse", {0.4, 0.1}, {0.8, 0.9}}});
    QVERIFY(oval.pixelColor(120, 10) != QColor(Qt::white));
    QCOMPARE(oval.pixelColor(120, 50), QColor(Qt::white));
    auto line = Frame::applyEdits(source, {{"line", {0.1, 0.8}, {0.9, 0.8}}});
    QVERIFY(line.pixelColor(100, 80) != QColor(Qt::white));
  }
  void penAndBlurRenderWithoutChangingOutsidePixels() {
    QImage source(200, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    QPainter painter(&source);
    painter.fillRect(0, 0, 100, 100, Qt::black);
    painter.end();
    Frame::Edit blur{"blur", {0.25, 0.1}, {0.75, 0.9}};
    const QImage softened = Frame::applyEdits(source, {blur});
    QCOMPARE(softened.pixelColor(20, 50), QColor(Qt::black));
    QCOMPARE(softened.pixelColor(180, 50), QColor(Qt::white));
    const QColor seam = softened.pixelColor(100, 50);
    QVERIFY(seam.red() > 0 && seam.red() < 255);
    Frame::Edit pen{"pen", {0.1, 0.1}, {0.9, 0.9}};
    pen.points = {{0.1, 0.1}, {0.5, 0.5}, {0.9, 0.9}};
    const QImage marked = Frame::applyEdits(source, {pen});
    QVERIFY(marked.pixelColor(100, 50) != source.pixelColor(100, 50));
    QCOMPARE(Frame::annotationBounds(pen, source), QRectF(0.1, 0.1, 0.8, 0.8));
  }
  void reversedSelectionIsNormalized() {
    QImage source(200, 100, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    QCOMPARE(
        Frame::applyEdits(source, {{"crop", {0.8, 0.9}, {0.2, 0.1}}}).size(),
        QSize(120, 80));
  }
  void largeTextWrapsWithinImageWidth() {
    QImage source(1280, 800, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    Frame::Edit label;
    label.type = "text";
    label.from = {0.1, 0.1};
    label.to = label.from;
    label.text = "A longer label that should wrap instead of running beyond the image";
    label.size = Frame::textSizeForPixels(192, source);
    const QRectF bounds = Frame::annotationBounds(label, source);
    QVERIFY(bounds.width() <= 0.86);
    QVERIFY(bounds.height() > 0.25);
    const QImage result = Frame::applyEdits(source, {label});
    QCOMPARE(result.size(), source.size());
    QVERIFY(result != source);
  }
  void textCanExceedOldSizeLimitOnLargeCapture() {
    QImage source(3840, 2160, QImage::Format_ARGB32_Premultiplied);
    Frame::Edit label;
    label.type = "text";
    label.from = {0.1, 0.1};
    label.text = "A";
    label.size = Frame::textSizeForPixels(1024, source);
    QCOMPARE(Frame::textPixelSize(label, source), 1024);
    const QRectF bounds = Frame::annotationBounds(label, source);
    QVERIFY(bounds.right() < 1.);
    QVERIFY(bounds.bottom() < 1.);
  }
  void previewBounded() {
    QImage source(1800, 1200, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);
    auto preview = Frame::compose(source, {3, 0.1, 1}, 480);
    QCOMPARE(preview.size(), QSize(480, 480));
  }
  void preparedComposeMatchesDirectComposeAcrossStyles() {
    const QImage source = crampedCapture();
    const Frame::Prepared prepared = Frame::prepare(source, Frame::edgeRoom(source), true);
    Frame::ShadowCache sharedShadow;
    for (int style = 0; style <= 8; ++style) {
      const Frame::Options opts{style, 0.07, 0};
      const QImage direct = Frame::compose(source, opts, 640);
      Frame::ShadowCache *shadow = (style != 5 && style != 8) ? &sharedShadow : nullptr;
      const QImage fast = Frame::compose(prepared, opts, 640, 0, shadow);
      QCOMPARE(fast.size(), direct.size());
      QCOMPARE(fast, direct);
    }
  }
  void edgeRoomMatchesAcrossPixelFormats() {
    const QImage premul = crampedCapture();
    const QMargins expected = Frame::edgeRoom(premul);
    QCOMPARE(Frame::edgeRoom(premul.convertToFormat(QImage::Format_ARGB32)), expected);
    QCOMPARE(Frame::edgeRoom(premul.convertToFormat(QImage::Format_RGB32)), expected);
    QCOMPARE(Frame::edgeRoom(premul.convertToFormat(QImage::Format_RGB888)), expected);
  }
  void renderAssetsMatchesComposeAndSupportsEvenCanvas() {
    QImage source(801, 501, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#2c6e49"));
    const Frame::Options opts{2, 0.06, 2};
    const Frame::Layout evenLayout =
        Frame::computeLayout(source.size(), opts, 1280, 0, true);
    QVERIFY(!evenLayout.raw);
    QCOMPARE(evenLayout.canvasSize.width() % 2, 0);
    QCOMPARE(evenLayout.canvasSize.height() % 2, 0);
    QVERIFY(evenLayout.cardRect.width() > 0 && evenLayout.cardRect.height() > 0);

    const Frame::Layout exactLayout =
        Frame::computeLayout(source.size(), opts, 640, 0, false);
    const Frame::Assets assets = Frame::renderAssets(exactLayout, opts);
    QCOMPARE(assets.backdrop.size(), exactLayout.canvasSize);
    QCOMPARE(assets.contentMask.size(), exactLayout.canvasSize);
    QCOMPARE(assets.foreground.size(), exactLayout.canvasSize);
    // Reconstruct the framed image from the reusable layers and compare to compose().
    QImage layerComposed = assets.backdrop.copy();
    QImage maskedCard(exactLayout.canvasSize, QImage::Format_ARGB32_Premultiplied);
    maskedCard.fill(Qt::transparent);
    {
      QPainter cp(&maskedCard);
      cp.setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
      cp.drawImage(exactLayout.cardRect, source);
      cp.setCompositionMode(QPainter::CompositionMode_DestinationIn);
      cp.drawImage(QPoint(0, 0), assets.contentMask);
    }
    {
      QPainter p(&layerComposed);
      p.drawImage(QPoint(0, 0), maskedCard);
      p.drawImage(QPoint(0, 0), assets.foreground);
    }
    const QImage direct = Frame::compose(Frame::prepare(source, {}, false), opts, 640);
    QCOMPARE(layerComposed.size(), direct.size());
    // Center and outer backdrop corners match identically.
    QCOMPARE(layerComposed.pixelColor(layerComposed.width() / 2, layerComposed.height() / 2),
             direct.pixelColor(direct.width() / 2, direct.height() / 2));
    QCOMPARE(layerComposed.pixelColor(4, 4), direct.pixelColor(4, 4));
    QCOMPARE(layerComposed.pixelColor(layerComposed.width() - 5, layerComposed.height() - 5),
             direct.pixelColor(direct.width() - 5, direct.height() - 5));
  }
  void desktopFinishUsesWallpaperAndFallsBackToTheme() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString wallPath = dir.filePath("wall.png");
    QImage wall(320, 200, QImage::Format_ARGB32_Premultiplied);
    wall.fill(QColor("#149944"));
    QVERIFY(wall.save(wallPath, "PNG"));

    QImage source(400, 300, QImage::Format_ARGB32_Premultiplied);
    source.fill(QColor("#111111"));

    Frame::Prepared withWall = Frame::prepare(source, {}, false);
    withWall.desktop = Frame::DesktopBackdrop{wallPath, QColor("#101018"), QColor("#ff0000"), true};
    const QImage framedWall = Frame::compose(withWall, {6, 0.08, 0});
    const QColor wallCorner = framedWall.pixelColor(10, 10);
    QVERIFY2(wallCorner.green() > wallCorner.red() + 40 && wallCorner.green() > wallCorner.blue() + 20,
             qPrintable(wallCorner.name()));

    // Missing/non-image wallpaper falls back cleanly to theme colors.
    Frame::Prepared withTheme = Frame::prepare(source, {}, false);
    withTheme.desktop = Frame::DesktopBackdrop{dir.filePath("video.mp4"), QColor("#1a1030"), QColor("#4488ff"), true};
    const QImage framedTheme = Frame::compose(withTheme, {6, 0.08, 0});
    const QColor themeCorner = framedTheme.pixelColor(framedTheme.width() - 10, 10);
    QVERIFY2(themeCorner.blue() > themeCorner.green() && themeCorner.blue() > themeCorner.red(),
             qPrintable(themeCorner.name()));
  }
  void curvedDoubleArrowAndSpotlightRenderCleanly() {
    QImage source(400, 300, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::white);

    // Curved double-headed arrow arches away from the straight midpoint.
    Frame::Edit curved{"arrow", {0.2, 0.5}, {0.8, 0.5}};
    curved.color = QColor("#e75439");
    curved.size = 2.0;
    curved.curve = 0.35;
    curved.doubleHead = true;
    const QImage arrowed = Frame::applyEdits(source, {curved});
    // Straight midpoint (200, 150) stays white while arched midpoint below/above is painted.
    QCOMPARE(arrowed.pixelColor(200, 150), QColor(Qt::white));
    int coloredOnArch = 0;
    for (int y = 160; y < 235; ++y)
      if (arrowed.pixelColor(200, y) != QColor(Qt::white))
        ++coloredOnArch;
    QVERIFY(coloredOnArch > 3);

    // Spotlight keeps its inner box bright white and dims everything outside.
    Frame::Edit spot{"spotlight", {0.3, 0.3}, {0.7, 0.7}};
    spot.opacity = 0.6;
    const QImage lit = Frame::applyEdits(source, {spot});
    QCOMPARE(lit.pixelColor(200, 150), QColor(Qt::white));
    const QColor dimmed = lit.pixelColor(20, 20);
    QVERIFY2(dimmed.red() < 150 && dimmed.green() < 150 && dimmed.blue() < 150,
             qPrintable(dimmed.name()));
  }
  void styleMigrationAndEvenLayoutAvoidUpscaleAndSubpixelSeams() {
    QCOMPARE(Frame::migrateStyle(6, 1), 1);
    QCOMPARE(Frame::migrateStyle(7, 1), 3);
    QCOMPARE(Frame::migrateStyle(6, 2), 6);
    QCOMPARE(Frame::migrateStyle(7, 2), 7);
    QCOMPARE(Frame::migrateStyle(0, 1), 0);
    QCOMPARE(Frame::migrateStyle(8, 1), 8);

    const Frame::Layout layout =
        Frame::computeLayout(QSize(101, 101), {0, 0.06, 0}, 0, 0, true);
    QVERIFY(layout.scale <= 1.0);
    QCOMPARE(layout.canvasSize.width() % 2, 0);
    QCOMPARE(layout.canvasSize.height() % 2, 0);
    QCOMPARE(layout.cardRect.x(), std::round(layout.cardRect.x()));
    QCOMPARE(layout.cardRect.y(), std::round(layout.cardRect.y()));
    QCOMPARE(layout.cardRect.width(), std::round(layout.cardRect.width()));
    QCOMPARE(layout.cardRect.height(), std::round(layout.cardRect.height()));
  }
};
QTEST_MAIN(RendererTest)
#include "renderer-test.moc"
