#include "studio.hpp"
#include "file-picker.hpp"
#include "history.hpp"
#include "omarchy-theme.hpp"
#include "navigation.hpp"
#include "quick-access.hpp"
#include "recording.hpp"
#include "shortcuts.hpp"
#include "video.hpp"
#include <QColorSpace>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <cstdio>
#include <functional>

namespace {
QByteArray contents(const QString &path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
QMap<QString, QByteArray> filesUnder(const QString &path) {
  QMap<QString, QByteArray> files;
  QDirIterator it(path, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString file = it.next();
    files.insert(file, contents(file));
  }
  return files;
}
QImage captureImage() {
  QImage image(160, 100, QImage::Format_ARGB32_Premultiplied);
  for (int y = 0; y < image.height(); ++y)
    for (int x = 0; x < image.width(); ++x)
      image.setPixelColor(x, y, QColor(x, y, (x + y) % 256));
  image.setText("Secret", "private source metadata");
  image.setColorSpace(QColorSpace::SRgb);
  return image;
}
// Run this test executable as wl-copy. No shell, desktop or real clipboard.
int clipboardStub(int argc, char **argv) {
  if (argc != 3 || QByteArray(argv[1]) != "--type" ||
      (QByteArray(argv[2]) != "image/png" &&
       QByteArray(argv[2]) != "text/plain;charset=utf-8"))
    return 2;
  QFile input;
  if (!input.open(stdin, QIODevice::ReadOnly))
    return 3;
  const QByteArray png = input.readAll();
  QFile calls(qEnvironmentVariable("COPY_TEST_OUTPUT") + ".calls");
  if (!calls.open(QIODevice::WriteOnly | QIODevice::Append))
    return 4;
  calls.write("copy\n");
  calls.close();
  if (qEnvironmentVariableIsSet("COPY_TEST_FAIL"))
    return 1;
  QFile output(qEnvironmentVariable("COPY_TEST_OUTPUT"));
  return output.open(QIODevice::WriteOnly) && output.write(png) == png.size() ? 0 : 5;
}
} // namespace

class QuickCopyTest : public QObject {
  Q_OBJECT
  QTemporaryDir temp;
  QString clipboard() const { return temp.filePath("clipboard.png"); }
  void prepare(Studio &studio) {
    studio.setOutputDirectory(QUrl::fromLocalFile(temp.filePath("output")));
    // PATH contains fixture stubs, so this starts quick mode but
    // cannot query Hyprland or reach native capture. Supply a capture in memory
    // using the same result entry point as the scrolling capture tests.
    studio.capture(false);
    QTRY_COMPARE(studio.quickState(), QString("capture-error"));
    studio.scrollFinished(captureImage(), false, true);
    QCOMPARE(studio.quickState(), QString("choosing"));
    QVERIFY(studio.quickMode());
  }
  // A window, area or display selection, through the same entry point the
  // selector uses. The capture is supplied in memory.
  void select(Studio &studio, const QRectF &area = {.1, .1, .5, .5}) {
    studio.setOutputDirectory(QUrl::fromLocalFile(temp.filePath("output")));
    studio.m_captureGrab = [](const QString &, QImage &image, QString &) {
      image = captureImage();
      return true;
    };
    QSignalSpy ready(&studio, &Studio::selectionReady);
    studio.capture(true);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 5000);
    QCOMPARE(studio.quickState(), QString("selecting"));
    studio.finishSelection(ready[0][0].toStringList().first(), area.left(),
                           area.top(), area.right(), area.bottom());
  }
private slots:
  void initTestCase() {
    QVERIFY(temp.isValid());
    const QString bin = temp.filePath("bin");
    QVERIFY(QDir().mkpath(bin));
    QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), bin + "/wl-copy"));
    // finishNotice() only needs availability; no notification process is run.
    QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), bin + "/notify-send"));
    QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), bin + "/tesseract"));
    qputenv("PATH", QFile::encodeName(bin));
    qputenv("COPY_TEST_OUTPUT", QFile::encodeName(clipboard()));
  }
  void init() {
    QDir(temp.filePath("output")).removeRecursively();
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
        .removeRecursively();
    QSettings().clear();
    QSettings().setValue("paddingVersion", 2);
    QFile::remove(clipboard());
    QFile::remove(clipboard() + ".calls");
    qunsetenv("COPY_TEST_FAIL");
    qunsetenv("COPY_TEST_SECRET");
    qunsetenv("COPY_TEST_TEXT");
    qunsetenv("COPY_TEST_FIRST_READ_FAIL");
  }
  void acceptWaitsForCommittedLabelOnce() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.openEditor();
    studio.marks()->edit("text", .1, .1, .1, .1, "Before");
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    studio.marks()->beginTextEdit();
    studio.marks()->endTextEdit("After", true);
    QVERIFY(studio.rendering());
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    studio.accept();
    studio.accept();
    // Superseding the preview must keep the single queued request.
    studio.setStyle(8);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(contents(clipboard() + ".calls"), QByteArray("copy\n"));
    QCOMPARE(studio.style(), 8);
    const QImage copied(clipboard());
    const QImage expected = Frame::applyEdits(captureImage(), studio.marks()->edits());
    QCOMPARE(copied.size(), expected.size());
    for (int y = 0; y < copied.height(); ++y)
      for (int x = 0; x < copied.width(); ++x)
        QCOMPARE(copied.pixelColor(x, y), expected.pixelColor(x, y));
  }
  void pinKeepsClipboardAndFolderUntouched() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(3);
    studio.marks()->edit("redact", .1, .1, .4, .4);
    QSignalSpy pinned(&studio, &Studio::pinRequested);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    studio.pin();
    QCOMPARE(studio.quickState(), QString("pinning"));
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(pinned.count(), 1);
    QCOMPARE(studio.quickState(), QString("pinned"));
    // The pin shows the screenshot with its marks, without the finish.
    const QImage expected = Frame::applyEdits(captureImage(), studio.marks()->edits());
    const QImage pin = pinned[0][0].value<QImage>();
    QCOMPARE(pin.size(), expected.size());
    QCOMPARE(pin.pixelColor(80, 80), expected.pixelColor(80, 80));
    QCOMPARE(pin.pixelColor(5, 5), expected.pixelColor(5, 5));
    // A scrolling capture has no place on screen to open over.
    QVERIFY(pinned[0][2].toRectF().isEmpty());
    QVERIFY(!QFileInfo::exists(clipboard()));
    QVERIFY(!QDir(temp.filePath("output")).exists());
    QVERIFY(studio.finishNotice().summary.isEmpty());
  }
  void pinCanKeepTheFinish() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(3);
    QSignalSpy pinned(&studio, &Studio::pinRequested);
    studio.pin(true);
    QTRY_COMPARE_WITH_TIMEOUT(pinned.count(), 1, 15000);
    Frame::Options options;
    options.style = 3;
    options.padding = studio.padding();
    options.aspect = studio.aspect();
    const QImage expected =
        Frame::compose(Frame::applyEdits(captureImage(), studio.marks()->edits()), options);
    QCOMPARE(pinned[0][0].value<QImage>().size(), expected.size());
    QVERIFY(expected.size() != captureImage().size());
  }
  void skipChooserSettingPersists() {
    {
      ImageStore store;
      Studio studio(&store, false);
      QVERIFY(!studio.skipChooser());
      studio.setSkipChooser(true);
      QVERIFY(studio.skipChooser());
    }
    QVERIFY(QSettings().value("screenshot/skipChooser").toBool());
    ImageStore store;
    Studio restarted(&store, false);
    QVERIFY(restarted.skipChooser());
  }
  void directCaptureFinishesWithoutChooser_data() {
    QTest::addColumn<bool>("autoSave");
    QTest::newRow("auto-save-off") << false;
    QTest::newRow("auto-save-on") << true;
  }
  void directCaptureFinishesWithoutChooser() {
    QFETCH(bool, autoSave);
    ImageStore store;
    Studio studio(&store, false);
    studio.setAutoSaveScreenshots(autoSave);
    studio.setSkipChooser(true);
    studio.setStyle(3); // The finish picked last in the chooser.
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    select(studio);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(chooser.count(), 0);
    QCOMPARE(studio.quickState(), autoSave ? QString("done") : QString("copied"));
    QCOMPARE(studio.finishNotice().summary, QString("Screenshot copied"));
    // A direct screenshot is Raw: exactly the selection, no frame.
    QCOMPARE(studio.style(), 8);
    const QImage copied(clipboard());
    QCOMPARE(copied.size(), studio.sourceSize());
    // The chooser's remembered finish is untouched.
    QCOMPARE(QSettings().value("style").toInt(), 3);
    studio.leaveQuickMode();
    if (autoSave) {
      QVERIFY(QFileInfo::exists(studio.savedPath()));
      QCOMPARE(QImage(studio.savedPath()).size(), copied.size());
      QCOMPARE(contents(clipboard()), contents(studio.savedPath()));
    } else
      QVERIFY(!QDir(temp.filePath("output")).exists());
    // Raw stays with this screenshot. The next one starts from the
    // remembered finish.
    QCOMPARE(studio.style(), 8);
    studio.closeImage();
    QCOMPARE(studio.style(), 3);
  }
  void chooserOverridesApplyToOneCapture() {
    ImageStore store;
    Studio studio(&store, false);
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    // --chooser beats the setting.
    studio.setSkipChooser(true);
    studio.setChooserOverride(CaptureRequest::ChooserOverride::Chooser);
    select(studio);
    QCOMPARE(chooser.count(), 1);
    QCOMPARE(studio.quickState(), QString("choosing"));
    studio.leaveQuickMode();
    // --direct beats the setting being off.
    studio.setSkipChooser(false);
    studio.setChooserOverride(CaptureRequest::ChooserOverride::Direct);
    select(studio);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(chooser.count(), 1);
    studio.leaveQuickMode();
    // The next capture follows the setting again.
    select(studio);
    QCOMPARE(chooser.count(), 2);
    QCOMPARE(studio.quickState(), QString("choosing"));
    // A capture under way keeps its override.
    studio.leaveQuickMode();
    studio.setChooserOverride(CaptureRequest::ChooserOverride::Direct);
    studio.m_captureGrab = [](const QString &, QImage &image, QString &) {
      image = captureImage();
      return true;
    };
    QSignalSpy ready(&studio, &Studio::selectionReady);
    studio.capture(true);
    QTRY_COMPARE_WITH_TIMEOUT(ready.count(), 1, 5000);
    studio.setChooserOverride(CaptureRequest::ChooserOverride::Chooser);
    studio.finishSelection(ready[0][0].toStringList().first(), 0, 0, 1, 1);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 2, 15000);
    QCOMPARE(chooser.count(), 2);
  }
  void directScreenCaptureFinishesWithoutChooser() {
    // --screen and --repeat finish without a selection. Answer the active
    // display query for this test only.
    const QString stub = temp.filePath("bin/hyprctl");
    QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), stub));
    qputenv("HYPRCTL_TEST_MONITOR", QGuiApplication::primaryScreen()->name().toUtf8());
    // Other tests rely on there being no hyprctl.
    const auto cleanup = qScopeGuard([&] {
      QFile::remove(stub);
      qunsetenv("HYPRCTL_TEST_MONITOR");
    });
    ImageStore store;
    Studio studio(&store, false);
    studio.setOutputDirectory(QUrl::fromLocalFile(temp.filePath("output")));
    studio.setAutoSaveScreenshots(false);
    studio.setSkipChooser(true);
    studio.m_captureGrab = [](const QString &, QImage &image, QString &) {
      image = captureImage();
      return true;
    };
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    studio.capture(false);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(chooser.count(), 0);
    QCOMPARE(studio.quickState(), QString("copied"));
    QCOMPARE(studio.sourceSize(), captureImage().size());
  }
  void scrollAndFinishesKeepTheChooser() {
    ImageStore store;
    Studio studio(&store, false);
    studio.setSkipChooser(true);
    studio.setChooserOverride(CaptureRequest::ChooserOverride::Direct);
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    prepare(studio);
    QCOMPARE(chooser.count(), 1);
    studio.openEditor();
    studio.showFinishes();
    QCOMPARE(chooser.count(), 2);
    QTest::qWait(200);
    QCOMPARE(dismissed.count(), 0);
    QVERIFY(!QFileInfo::exists(clipboard()));
  }
  void directFailureShowsTheChooser_data() {
    QTest::addColumn<QString>("failure");
    QTest::newRow("copy") << QString("copy");
    QTest::newRow("saved-copy") << QString("saved-copy");
    QTest::newRow("save") << QString("save");
  }
  void directFailureShowsTheChooser() {
    QFETCH(QString, failure);
    ImageStore store;
    Studio studio(&store, false);
    studio.setAutoSaveScreenshots(failure != "copy");
    studio.setSkipChooser(true);
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QFile blocker(temp.filePath("output"));
    const auto cleanup = qScopeGuard([&] { blocker.remove(); });
    if (failure == "save") {
      // A file where the folder belongs: the PNG cannot be saved.
      QVERIFY(blocker.open(QIODevice::WriteOnly));
      blocker.close();
    } else
      qputenv("COPY_TEST_FAIL", "1");
    select(studio);
    const QString state = failure == "copy" ? "copy-failed" : "failed";
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), state, 15000);
    QCOMPARE(chooser.count(), 1);
    QCOMPARE(dismissed.count(), 0);
    QVERIFY(studio.quickMode());
    QVERIFY(studio.hasImage());
    if (failure == "saved-copy")
      QCOMPARE(studio.recoveryAction(), QString("Retry copy"));
    qunsetenv("COPY_TEST_FAIL");
    if (failure == "save")
      QVERIFY(blocker.remove());
    // Each retry the chooser offers completes normally, without showing it
    // again.
    if (failure == "copy")
      studio.copyQuick(); // Ctrl+C
    else if (failure == "saved-copy")
      studio.retryOutput();
    else
      studio.chooseFinish(studio.style());
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(chooser.count(), 1);
    QCOMPARE(studio.quickState(), failure == "copy" ? QString("copied") : QString("done"));
    QVERIFY(!QImage(clipboard()).isNull());
    QCOMPARE(studio.style(), 8);
    studio.leaveQuickMode();
    studio.closeImage();
    QCOMPARE(studio.style(), 0); // The remembered default, not Raw.
  }
  void directCaptureReopensWithItsFinish() {
    ImageStore store;
    Studio studio(&store, false);
    studio.setAutoSaveScreenshots(false);
    studio.setSkipChooser(true);
    studio.setStyle(3);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    select(studio);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    // What the notification keeps for its Edit action.
    const Studio::Snapshot snapshot = studio.snapshot();
    studio.leaveQuickMode();
    studio.closeImage();
    QSignalSpy editor(&studio, &Studio::editorRequested);
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    QVERIFY(studio.reopen(snapshot));
    QCOMPARE(editor.count(), 1);
    QCOMPARE(chooser.count(), 0);
    QCOMPARE(studio.quickState(), QString("editing"));
    QCOMPARE(studio.style(), 8); // Its own finish, Raw.
    QCOMPARE(studio.sourceSize(), snapshot.original.size());
    // Raw is this screenshot's alone: saving another option does not make
    // it the remembered finish.
    studio.setPadding(studio.padding() > .1 ? .05 : .15);
    QCOMPARE(QSettings().value("style").toInt(), 3);
    // Its finish can still be changed, and Pin is available. A finish picked
    // by hand is remembered.
    studio.setStyle(5);
    QCOMPARE(studio.style(), 5);
    QCOMPARE(QSettings().value("style").toInt(), 5);
    QSignalSpy pinned(&studio, &Studio::pinRequested);
    studio.pin();
    QTRY_COMPARE_WITH_TIMEOUT(pinned.count(), 1, 15000);
  }
  void reopenedDirectCaptureLeavesTheRememberedFinish() {
    ImageStore store;
    Studio studio(&store, false);
    studio.setAutoSaveScreenshots(false);
    studio.setSkipChooser(true);
    studio.setStyle(3);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    select(studio);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    const Studio::Snapshot snapshot = studio.snapshot();
    studio.leaveQuickMode();
    studio.closeImage();
    QVERIFY(studio.reopen(snapshot));
    QCOMPARE(studio.style(), 8);
    studio.marks()->edit("box", .1, .1, .4, .4);
    // Closing the editor again. While the screenshot stays open, back in the
    // studio for example, it keeps its own finish.
    studio.dismissQuick();
    studio.leaveQuickMode();
    QCOMPARE(studio.style(), 8);
    // The next screenshot starts from the remembered finish, not from Raw.
    studio.closeImage();
    QCOMPARE(studio.style(), 3);
    studio.setPadding(studio.padding() > .1 ? .05 : .15);
    QCOMPARE(QSettings().value("style").toInt(), 3);
    // Its draft kept Raw, and resuming the draft does not make Raw the
    // remembered finish either.
    QCOMPARE(studio.drafts().size(), 1);
    studio.resumeDraft(studio.drafts().first().toMap().value("id").toString());
    QCOMPARE(studio.marks()->edits().size(), 1);
    QCOMPARE(studio.style(), 8);
    studio.setPadding(studio.padding() > .1 ? .05 : .15);
    QCOMPARE(QSettings().value("style").toInt(), 3);
    studio.closeImage();
    QCOMPARE(studio.style(), 3);
  }
  void closingTheQuickEditorKeepsMarksAsADraft() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.openEditor();
    studio.marks()->edit("box", .1, .1, .4, .4);
    // What Esc does once nothing is left to cancel in the quick editor.
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    studio.dismissQuick();
    QCOMPARE(dismissed.count(), 1);
    studio.leaveQuickMode();
    studio.closeImage();
    QVERIFY(!studio.hasImage());
    QCOMPARE(studio.drafts().size(), 1);
    QVERIFY(!QFileInfo::exists(clipboard()));
    studio.resumeDraft(studio.drafts().first().toMap().value("id").toString());
    QCOMPARE(studio.marks()->edits().size(), 1);
    QCOMPARE(studio.marks()->edits().first().type, QString("box"));
  }
  void finishedScreenshotReopensWithItsMarks() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(3);
    studio.marks()->edit("box", .1, .1, .4, .4);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    studio.copyQuick();
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    const Studio::Snapshot snapshot = studio.snapshot();
    // Another capture under way: the click does nothing.
    QVERIFY(!studio.reopen(snapshot));
    studio.leaveQuickMode();
    studio.closeImage();
    studio.setStyle(5);
    QSignalSpy editor(&studio, &Studio::editorRequested);
    QVERIFY(studio.reopen(snapshot));
    QCOMPARE(editor.count(), 1);
    QVERIFY(studio.quickMode());
    QCOMPARE(studio.quickState(), QString("editing"));
    QCOMPARE(studio.marks()->edits().size(), 1);
    QCOMPARE(studio.marks()->edits().first().type, QString("box"));
    // Its own finish comes back, but the remembered one is not changed.
    QCOMPARE(studio.style(), 3);
    QCOMPARE(QSettings().value("style").toInt(), 5);
  }
  void pinIsRefusedWhileBusy() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QSignalSpy pinned(&studio, &Studio::pinRequested);
    studio.copyQuick();
    studio.pin();
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy(), 15000);
    QCOMPARE(pinned.count(), 0);
    QCOMPARE(studio.quickState(), QString("copied"));
  }
  void pendingAcceptCanBeCancelled_data() {
    QTest::addColumn<QString>("action");
    for (const auto *action : {"dismiss", "finishes", "close", "navigation"})
      QTest::newRow(action) << QString(action);
  }
  void pendingAcceptCanBeCancelled() {
    QFETCH(QString, action);
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.marks()->edit("redact", .1, .1, .4, .4);
    QVERIFY(studio.rendering());
    studio.accept();
    if (action == "dismiss") studio.dismissQuick();
    else if (action == "finishes") studio.showFinishes();
    else if (action == "close") studio.closeImage();
    else studio.cancelPendingAccept();
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    QVERIFY(!studio.busy());
    QVERIFY(!QFileInfo::exists(clipboard()));
    QVERIFY(!QDir(temp.filePath("output")).exists());
  }
  void copiedMarksStayWithinCrop() {
    MarkDocument marks;
    const QImage image = captureImage();
    marks.reset(image);
    QVERIFY(marks.cropCurrentView(.4, .4, .6, .7));
    marks.edit("box", .1, .1, .6, .6);
    const QRectF room = marks.cropBounds();
    marks.duplicateSelected();
    QVERIFY(room.contains(Frame::annotationBounds(marks.edits().last(), image)));
    QVERIFY(marks.copySelected());
    for (int i = 0; i < 5; ++i) {
      marks.paste();
      QVERIFY(room.contains(Frame::annotationBounds(marks.edits().last(), image)));
    }
    // A mark wider than the crop stays on its source when it cannot fit.
    marks.reset(image);
    marks.edit("box", .1, .1, .9, .9);
    QVERIFY(marks.copySelected());
    QVERIFY(marks.cropCurrentView(.4, .4, .6, .6));
    marks.paste();
    QCOMPARE(marks.edits().last().from, QPointF(.1, .1));
    QCOMPARE(marks.edits().last().to, QPointF(.9, .9));
  }
  void newLabelsFitTheCrop() {
    QImage image(1000, 800, QImage::Format_RGB32);
    image.fill(Qt::white);
    MarkDocument marks;
    marks.reset(image);
    QVERIFY(marks.cropCurrentView(.4, .3, .7, .7));
    marks.setLabelStyle({{"fontPx", 24}, {"textAlign", "left"}});
    marks.edit("text", .9, .9, .9, .9,
               "A label with enough words to wrap within the cropped editor view");
    const auto &label = marks.edits().last();
    QCOMPARE(label.textAlign, QString("left"));
    QVERIFY(label.textBox.width() > 0);
    QVERIFY(label.textBox.width() <= marks.cropBounds().width() * .85);
    QVERIFY(marks.cropBounds().contains(Frame::annotationBounds(label, image)));
    marks.updateSelectedText(QString(200, 'W'));
    QVERIFY(marks.cropBounds().contains(Frame::annotationBounds(marks.edits().last(), image)));
  }
  void typingLabelsUsesRememberedAlignment_data() {
    QTest::addColumn<QString>("alignment");
    QTest::addColumn<int>("expected");
    QTest::newRow("left") << QString("left") << int(Qt::AlignLeft);
    QTest::newRow("center") << QString("center") << int(Qt::AlignHCenter);
    QTest::newRow("right") << QString("right") << int(Qt::AlignRight);
  }
  void typingLabelsUsesRememberedAlignment() {
    QFETCH(QString, alignment);
    QFETCH(int, expected);
    QImage image(1000, 800, QImage::Format_RGB32);
    image.fill(Qt::white);
    MarkDocument marks;
    marks.reset(image);
    QVERIFY(marks.cropCurrentView(.4, .3, .7, .7));
    marks.setLabelStyle({{"fontPx", 24}, {"textAlign", alignment}});
    QQmlEngine engine;
    OmarchyTheme theme(nullptr, temp.filePath("theme"), temp.filePath("theme-config"), false);
    engine.rootContext()->setContextProperty("theme", &theme);
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/MarkCanvas.qml")));
    QTRY_VERIFY2(component.isReady(), qPrintable(component.errorString()));
    QQuickWindow window;
    window.resize(300, 320);
    std::unique_ptr<QQuickItem> canvas(qobject_cast<QQuickItem *>(
        component.createWithInitialProperties({{"doc", QVariant::fromValue(&marks)},
            {"workingSize", QSize(300, 320)}, {"sourceSize", image.size()},
            {"width", 300}, {"height", 320}, {"tool", "text"}})));
    QVERIFY2(canvas, qPrintable(component.errorString()));
    canvas->setParentItem(window.contentItem());
    window.show();
    window.requestActivate();
    QVERIFY(QTest::qWaitForWindowExposed(&window));
    QTest::mouseClick(&window, Qt::LeftButton, Qt::NoModifier, QPoint(150, 160));
    QTRY_VERIFY(canvas->property("typing").toBool());
    auto *field = window.activeFocusItem();
    QVERIFY(field);
    QCOMPARE(field->property("horizontalAlignment").toInt(), expected);
    field->setProperty("text", "A label with enough words to wrap within the cropped editor view");
    QTRY_VERIFY(field->width() > 200);
    const double typingWidth = field->width();
    QVERIFY(QMetaObject::invokeMethod(canvas.get(), "commitText"));
    const auto &label = marks.edits().last();
    QCOMPARE(label.textAlign, alignment);
    QVERIFY(std::abs(Frame::annotationBounds(label, image).width() * image.width() - typingWidth) < 2);
    QVERIFY(marks.cropBounds().contains(Frame::annotationBounds(label, image)));
  }
  void longStrokeKeepsBothEnds() {
    MarkDocument marks;
    marks.reset(captureImage());
    QVERIFY(marks.cropCurrentView(.2, .2, .8, .8));
    QVariantList points;
    for (int i = 0; i < 5000; ++i)
      points.append(QVariantMap{{"x", double(i) / 4999}, {"y", double(i) / 4999}});
    marks.addStroke(points);
    const auto &stroke = marks.edits().last();
    QCOMPARE(stroke.points.size(), 2048);
    QCOMPARE(stroke.points.first(), marks.cropBounds().topLeft());
    QCOMPARE(stroke.points.last(), marks.cropBounds().bottomRight());
    QCOMPARE(stroke.to, marks.cropBounds().bottomRight());
  }
  void constrainedDraftKeepsFloatingGeometry() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    auto *marks = studio.marks();
    QVERIFY(marks->cropCurrentView(.137, .219, .837, .891));
    QTRY_COMPARE(
        studio.workingSize(),
        Frame::cropPixels(captureImage().size(), marks->edits()).size());
    const QSize canvas = studio.workingSize();
    for (const auto &type : {QString("arrow"), QString("box")}) {
      const auto result = marks->creationPreview(
          type, .1, .1, .6, .5, canvas.width(), canvas.height(), true);
      QVERIFY(result.value("valid").toBool());
      marks->edit(type, .1, .1, result.value("x2").toDouble(),
                  result.value("y2").toDouble());
    }
    const auto original = marks->edits();
    QVERIFY(studio.saveDraftNow());
    const auto id = studio.drafts().first().toMap().value("id").toString();
    studio.closeImage();
    studio.resumeDraft(id);
    QCOMPARE(marks->edits(), original);
    const auto square = marks->edits().last().to - marks->edits().last().from;
    QVERIFY(std::abs(square.x() * 160 - square.y() * 100) < 1e-8);
  }
  void stepNumbersSurviveLayerMovesAndDrafts() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    auto *marks = studio.marks();
    marks->edit("step", .2, .3, .2, .3);
    marks->edit("step", .7, .7, .7, .7);
    const QImage expected = Frame::applyEdits(captureImage(), marks->edits());
    marks->moveSelectedLayer(-1);
    QCOMPARE(Frame::applyEdits(captureImage(), marks->edits()), expected);
    QVERIFY(studio.saveDraftNow());
    const QString id = studio.drafts().first().toMap().value("id").toString();
    studio.closeImage();
    studio.resumeDraft(id);
    QCOMPARE(Frame::applyEdits(captureImage(), marks->edits()), expected);
    QCOMPARE(marks->edits()[0].stepOrder, 2);
    QCOMPARE(marks->edits()[1].stepOrder, 1);
    // Removing the first-created step renumbers the surviving second step.
    marks->select(1);
    marks->deleteSelected();
    Frame::Edit only = marks->edits().first();
    only.number = 1;
    QCOMPARE(Frame::applyEdits(captureImage(), marks->edits()),
             Frame::applyEdits(captureImage(), {only}));
    marks->duplicateSelected(); // No selection after deletion.
    marks->select(0);
    marks->duplicateSelected();
    QVERIFY(marks->edits().last().stepOrder > marks->edits().first().stepOrder);
    QVERIFY(marks->copySelected());
    marks->paste();
    QVERIFY(marks->edits().last().stepOrder > marks->edits()[1].stepOrder);
  }
  void oldStepDraftsUseArrayOrderAndExplicitNumbers() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    Frame::Edit first{"step", {.2, .3}, {.2, .3}};
    Frame::Edit second{"step", {.7, .7}, {.7, .7}};
    second.number = 42;
    studio.marks()->restore(captureImage(), {first, second}, 1);
    studio.setStyle(studio.style() == 8 ? 0 : 8);
    QVERIFY(studio.saveDraftNow());
    const QString id = studio.drafts().first().toMap().value("id").toString();
    const QString path = QStandardPaths::writableLocation(
        QStandardPaths::AppLocalDataLocation) + "/drafts/" + id + ".json";
    auto document = QJsonDocument::fromJson(contents(path)).object();
    QJsonArray edits;
    for (const auto &value : document.value("edits").toArray()) {
      auto edit = value.toObject();
      edit.remove("stepOrder");
      edits.append(edit);
    }
    document.insert("edits", edits);
    QFile metadata(path);
    QVERIFY(metadata.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(metadata.write(QJsonDocument(document).toJson()) > 0);
    metadata.close();
    studio.closeImage();
    studio.resumeDraft(id);
    auto *marks = studio.marks();
    const QImage expected = Frame::applyEdits(captureImage(), {first, second});
    QCOMPARE(Frame::applyEdits(captureImage(), marks->edits()), expected);
    QCOMPARE(marks->edits()[0].stepOrder, 1);
    QCOMPARE(marks->edits()[1].stepOrder, 2);
    marks->moveSelectedLayer(-1);
    QCOMPARE(Frame::applyEdits(captureImage(), marks->edits()), expected);
  }
  void partialRedactionsAndBlurLeaveSecretsUncovered_data() {
    QTest::addColumn<QString>("type");
    QTest::addColumn<double>("right");
    QTest::addColumn<bool>("hidden");
    // OCR halves the fixture's coordinates, then grows the 50x10 secret
    // by 4.5 pixels: its horizontal span is .5 through 59.5 source pixels.
    QTest::newRow("ninety-percent") << QString("redact") << .335 << false;
    QTest::newRow("ninety-five-percent") << QString("redact") << .3534375 << false;
    QTest::newRow("full-blur") << QString("blur") << 1. << false;
    QTest::newRow("opaque-cover") << QString("redact") << 1. << true;
    QTest::newRow("subpixel-rounding") << QString("redact") << .36875 << true;
  }
  void partialRedactionsAndBlurLeaveSecretsUncovered() {
    QFETCH(QString, type);
    QFETCH(double, right);
    QFETCH(bool, hidden);
    qputenv("COPY_TEST_SECRET", "1");
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QTRY_COMPARE_WITH_TIMEOUT(studio.secretCount(), 1, 5000);
    studio.marks()->edit(type, 0, 0, right, 1);
    QCOMPARE(studio.secretCount(), hidden ? 0 : 1);
    studio.hideSecrets();
    QCOMPARE(studio.secretCount(), 0);
    QCOMPARE(studio.marks()->edits().size(), hidden ? 1 : 2);
    if (!hidden) QCOMPARE(studio.marks()->edits().last().type, QString("redact"));
  }
  void successfulExportKeepsFailedDraftOpen_data() {
    QTest::addColumn<bool>("discard");
    QTest::newRow("retry") << false;
    QTest::newRow("discard") << true;
  }
  void successfulExportKeepsFailedDraftOpen() {
    QFETCH(bool, discard);
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.openEditor();
    studio.marks()->edit("redact", .1, .1, .4, .4);
    const QString folder = QStandardPaths::writableLocation(
        QStandardPaths::AppLocalDataLocation) + "/drafts";
    QVERIFY(QDir().mkpath(QFileInfo(folder).absolutePath()));
    QFile blocker(folder);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QSignalSpy failed(&studio, &Studio::draftSaveFailed);
    studio.accept();
    QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 15000);
    QCOMPARE(dismissed.count(), 0);
    QVERIFY(studio.draftDirty());
    QVERIFY(studio.hasImage());
    QCOMPARE(studio.quickState(), QString("failed"));
    QCOMPARE(studio.recoveryAction(), QString("Retry editable draft"));
    studio.dismissQuick(); // Cancelling the dialog cannot bypass draft recovery.
    QCOMPARE(dismissed.count(), 0);
    QVERIFY(QFileInfo::exists(studio.savedPath()));
    QCOMPARE(contents(clipboard()), contents(studio.savedPath()));
    if (discard) {
      studio.discardUnsavedDraft();
      studio.finishDraftRecovery();
    } else {
      studio.retryOutput();
      QCOMPARE(dismissed.count(), 0);
      QVERIFY(blocker.remove());
      studio.retryOutput();
      QCOMPARE(studio.drafts().size(), 1);
    }
    QCOMPARE(dismissed.count(), 1);
    QCOMPARE(contents(clipboard() + ".calls"), QByteArray("copy\n"));
    QVERIFY(!studio.draftDirty());
    QVERIFY(studio.recoveryAction().isEmpty());
  }
  void automaticSavingDefaultsOnAndPersists() {
    // An existing config with no new key keeps its current behavior.
    QSettings().setValue("style", 4);
    ImageStore store;
    Studio studio(&store, false);
    QVERIFY(studio.autoSaveScreenshots());
    QSignalSpy changed(&studio, &Studio::changed);
    studio.setAutoSaveScreenshots(false);
    QCOMPARE(changed.count(), 1);
    QVERIFY(!studio.autoSaveScreenshots());
    studio.setAutoSaveScreenshots(false);
    QCOMPARE(changed.count(), 1);
    QSettings().sync();
    Studio reopened(&store, false);
    QVERIFY(!reopened.autoSaveScreenshots());
    QCOMPARE(reopened.style(), 4);
    reopened.setAutoSaveScreenshots(true);
    QVERIFY(studio.autoSaveScreenshots());
  }
  void failedDraftSaveKeepsImageAndEdits() {
    const QString first = temp.filePath("first.png");
    const QString second = temp.filePath("second.png");
    QVERIFY(captureImage().save(first));
    QImage replacement(80, 60, QImage::Format_RGB32);
    replacement.fill(Qt::white);
    QVERIFY(replacement.save(second));
    ImageStore store;
    Studio studio(&store, false);
    studio.open(QUrl::fromLocalFile(first));
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy() && !studio.rendering(), 5000);
    studio.marks()->edit("redact", .1, .1, .4, .4);
    const auto edits = studio.marks()->edits();
    const QString folder = QStandardPaths::writableLocation(
        QStandardPaths::AppLocalDataLocation) + "/drafts";
    QVERIFY(QDir(folder).removeRecursively());
    QVERIFY(QDir().mkpath(QFileInfo(folder).absolutePath()));
    QFile blocker(folder);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    QVERIFY(!studio.saveDraftNow());
    QVERIFY(studio.draftDirty());
    studio.closeImage();
    QVERIFY(studio.hasImage());
    QCOMPARE(studio.marks()->edits(), edits);
    QVERIFY(studio.status().contains("Could not save"));
    studio.open(QUrl::fromLocalFile(second));
    QVERIFY(!studio.busy());
    QCOMPARE(studio.sourceSize(), QSize(160, 100));
    QCOMPARE(studio.marks()->edits(), edits);
    studio.resumeDraft(QString(32, 'a'));
    QCOMPARE(studio.marks()->edits(), edits);
    // Fixing the destination lets the same edits be saved and navigation resume.
    QVERIFY(QFile::remove(folder));
    QVERIFY(studio.saveDraftNow());
    QVERIFY(!studio.draftDirty());
    QCOMPARE(studio.drafts().size(), 1);
    studio.closeImage();
    QVERIFY(!studio.hasImage());
  }
  void failedDraftCanBeExplicitlyDiscarded() {
    const QString input = temp.filePath("discard.png");
    QVERIFY(captureImage().save(input));
    ImageStore store;
    Studio studio(&store, false);
    studio.open(QUrl::fromLocalFile(input));
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy() && !studio.rendering(), 5000);
    studio.marks()->edit("redact", .1, .1, .4, .4);
    const QString folder = QStandardPaths::writableLocation(
        QStandardPaths::AppLocalDataLocation) + "/drafts";
    QVERIFY(QDir(folder).removeRecursively());
    QVERIFY(QDir().mkpath(QFileInfo(folder).absolutePath()));
    QFile blocker(folder);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    QVERIFY(!studio.saveDraftNow());
    studio.discardUnsavedDraft();
    QVERIFY(!studio.draftDirty());
    studio.closeImage();
    QVERIFY(!studio.hasImage());
    QVERIFY(studio.drafts().isEmpty());
  }
  void copiedTextUsesCurrentPixels_data() {
    QTest::addColumn<QString>("action");
    QTest::newRow("redact") << QString("redact");
    QTest::newRow("crop") << QString("crop");
    QTest::newRow("redact-pending-copy") << QString("pending");
  }
  void failedDraftNavigation_data() {
    QTest::addColumn<QString>("action");
    QTest::newRow("retry") << QString("retry");
    QTest::newRow("discard") << QString("discard");
    QTest::newRow("cancel") << QString("cancel");
    QTest::newRow("export-retry") << QString("export-retry");
    QTest::newRow("export-discard") << QString("export-discard");
    QTest::newRow("export-cancel") << QString("export-cancel");
  }
  void failedDraftNavigation() {
    QFETCH(QString, action);
    QQmlEngine engine;
    auto *store = new ImageStore;
    engine.addImageProvider("frames", store);
    auto *videoStore = new ImageStore;
    engine.addImageProvider("videomarks", videoStore);
    Studio studio(store, false);
    Video video;
    video.setImageStore(videoStore);
    Recorder recorder;
    ShortcutSetup shortcuts;
    Navigation navigation;
    OmarchyTheme theme(nullptr, temp.filePath("theme"), temp.filePath("theme-config"), false);
    engine.rootContext()->setContextProperty("studio", &studio);
    engine.rootContext()->setContextProperty("video", &video);
    engine.rootContext()->setContextProperty("recorder", &recorder);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    HistoryImages historyImages;
    CaptureHistoryModel history(&historyImages);
    engine.rootContext()->setContextProperty("history", &history);
    engine.rootContext()->setContextProperty("navigation", &navigation);
    FilePicker filePicker([] { return QString(); }, [] { return QString(); });
    engine.rootContext()->setContextProperty("filePicker", &filePicker);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("captureAtStartup", false);
    const QString input = temp.filePath("navigation.png");
    QVERIFY(captureImage().save(input));
    const bool exported = action.startsWith("export-");
    if (exported) prepare(studio);
    else studio.open(QUrl::fromLocalFile(input));
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy() && !studio.rendering(), 5000);
    studio.marks()->edit("redact", .1, .1, .4, .4);
    const QString folder = QStandardPaths::writableLocation(
        QStandardPaths::AppLocalDataLocation) + "/drafts";
    QVERIFY(QDir(folder).removeRecursively());
    QVERIFY(QDir().mkpath(QFileInfo(folder).absolutePath()));
    QFile blocker(folder);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/Main.qml")));
    QTRY_VERIFY2(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QQuickWindow> window(qobject_cast<QQuickWindow *>(component.create()));
    QVERIFY2(window, qPrintable(component.errorString()));
    QSignalSpy proceed(&navigation, &Navigation::proceed);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    if (exported) {
      studio.accept();
      QTRY_VERIFY_WITH_TIMEOUT(navigation.pending(), 15000);
      QCOMPARE(dismissed.count(), 0);
      QVERIFY(QFileInfo::exists(studio.savedPath()));
    } else {
      QVERIFY(QMetaObject::invokeMethod(window.get(), "requestNavigation",
          Q_ARG(QVariant, "quit"), Q_ARG(QVariant, QUrl())));
    }
    QVERIFY(navigation.pending());
    QVERIFY(proceed.isEmpty());
    QVERIFY(studio.hasImage() && studio.draftDirty());
    if (action.endsWith("retry")) {
      navigation.save();
      QVERIFY(navigation.pending());
      QVERIFY(!navigation.saving());
      QVERIFY(proceed.isEmpty());
      QVERIFY(QFile::remove(folder));
      navigation.save();
      QCOMPARE(proceed.count(), 1);
      QVERIFY(!studio.draftDirty());
      QCOMPARE(studio.drafts().size(), 1);
    } else if (action.endsWith("discard")) {
      // Exercise the dialog's real button handler, including the explicit discard.
      QQuickItem *button = nullptr;
      std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
        if (item->objectName() == "discardUnsavedEdits") button = item;
        for (auto *child : item->childItems()) visit(child);
      };
      visit(window->contentItem());
      QVERIFY(button);
      QVERIFY(QMetaObject::invokeMethod(button, "clicked"));
      QCOMPARE(proceed.count(), 1);
      QVERIFY(!studio.draftDirty());
      QVERIFY(studio.drafts().isEmpty());
    } else {
      navigation.cancel();
      QVERIFY(proceed.isEmpty());
      QVERIFY(studio.draftDirty());
      QVERIFY(studio.hasImage());
    }
    if (exported) {
      QCOMPARE(dismissed.count(), action.endsWith("cancel") ? 0 : 1);
      QCOMPARE(contents(clipboard() + ".calls"), QByteArray("copy\n"));
    }
  }
  void welcomeShowsTheConfiguredFolders() {
    // Folders that differ from the standard ones, one of them under home.
    const QString shots = QDir::homePath() + "/Omaframe-test-shots";
    const QString clips = temp.filePath("clips");
    QSettings().setValue("outputDirectory", shots);
    QSettings().setValue("videoDirectory", clips);
    QQmlEngine engine;
    auto *store = new ImageStore;
    engine.addImageProvider("frames", store);
    auto *videoStore = new ImageStore;
    engine.addImageProvider("videomarks", videoStore);
    Studio studio(store, false);
    Video video;
    video.setImageStore(videoStore);
    Recorder recorder;
    ShortcutSetup shortcuts;
    Navigation navigation;
    OmarchyTheme theme(nullptr, temp.filePath("theme"), temp.filePath("theme-config"), false);
    engine.rootContext()->setContextProperty("studio", &studio);
    engine.rootContext()->setContextProperty("video", &video);
    engine.rootContext()->setContextProperty("recorder", &recorder);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    HistoryImages historyImages;
    CaptureHistoryModel history(&historyImages);
    engine.rootContext()->setContextProperty("history", &history);
    engine.rootContext()->setContextProperty("navigation", &navigation);
    FilePicker filePicker([] { return QString(); }, [] { return QString(); });
    engine.rootContext()->setContextProperty("filePicker", &filePicker);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("captureAtStartup", false);
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/Main.qml")));
    QTRY_VERIFY2(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QQuickWindow> window(qobject_cast<QQuickWindow *>(component.create()));
    QVERIFY2(window, qPrintable(component.errorString()));
    QVERIFY(!studio.welcomed());
    QString step;
    std::function<void(QQuickItem *)> visit = [&](QQuickItem *item) {
      const QString text = item->property("text").toString();
      if (text.startsWith("Copy and save always keeps"))
        step = text;
      for (auto *child : item->childItems()) visit(child);
    };
    visit(window->contentItem());
    QCOMPARE(step, QString("Copy and save always keeps a file in ~/Omaframe-test-shots. "
                           "Paste into a chat, document or folder. Recordings are saved in %1.")
                       .arg(clips));
  }
  void editorNavigationKeys_data() {
    QTest::addColumn<QString>("origin");
    QTest::addColumn<QString>("action");
    for (const QString origin : {"capture", "notification", "full"})
      for (const QString action : {"escape", "finishes", "text", "drag"})
        QTest::newRow(qPrintable(origin + "-" + action)) << origin << action;
  }
  void editorNavigationKeys() {
    QFETCH(QString, origin);
    QFETCH(QString, action);
    QQmlEngine engine;
    auto *store = new ImageStore;
    engine.addImageProvider("frames", store);
    auto *videoStore = new ImageStore;
    engine.addImageProvider("videomarks", videoStore);
    Studio studio(store, false);
    Video video;
    video.setImageStore(videoStore);
    Recorder recorder;
    ShortcutSetup shortcuts;
    Navigation navigation;
    OmarchyTheme theme(nullptr, temp.filePath("theme"), temp.filePath("theme-config"), false);
    HistoryImages historyImages;
    CaptureHistoryModel history(&historyImages);
    FilePicker filePicker([] { return QString(); }, [] { return QString(); });
    engine.rootContext()->setContextProperty("studio", &studio);
    engine.rootContext()->setContextProperty("video", &video);
    engine.rootContext()->setContextProperty("recorder", &recorder);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    engine.rootContext()->setContextProperty("history", &history);
    engine.rootContext()->setContextProperty("navigation", &navigation);
    engine.rootContext()->setContextProperty("filePicker", &filePicker);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("captureAtStartup", true);
    const bool quick = origin != "full";
    if (quick) prepare(studio);
    else {
      const QString input = temp.filePath("editor-navigation.png");
      QVERIFY(captureImage().save(input));
      studio.open(QUrl::fromLocalFile(input));
    }
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy() && !studio.rendering(), 5000);
    studio.setStyle(3);
    studio.marks()->edit("box", .1, .1, .4, .4);
    if (origin == "notification") {
      // Use the same editable snapshot and reopen path as the notification.
      QSignalSpy copied(&studio, &Studio::dismissRequested);
      studio.copyQuick();
      QTRY_COMPARE_WITH_TIMEOUT(copied.count(), 1, 15000);
      const auto snapshot = studio.snapshot();
      studio.leaveQuickMode();
      studio.closeImage();
      QFile::remove(clipboard());
      QVERIFY(studio.reopen(snapshot));
      QCOMPARE(studio.quickState(), QString("editing"));
    }
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/Main.qml")));
    QTRY_VERIFY2(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QQuickWindow> window(qobject_cast<QQuickWindow *>(component.create()));
    QVERIFY2(window, qPrintable(component.errorString()));
    if (quick) studio.openEditor();
    else window->setProperty("editing", true);
    window->show();
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    QTRY_VERIFY(window->isActive());
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QSignalSpy chooser(&studio, &Studio::chooserRequested);
    // main.cpp owns window visibility for these quick-task signals.
    connect(&studio, &Studio::dismissRequested, window.get(), &QWindow::hide);
    connect(&studio, &Studio::chooserRequested, window.get(), &QWindow::hide);
    const auto edits = studio.marks()->edits();
    if (action == "finishes") {
      QTest::keyClick(window.get(), Qt::Key_F);
      if (quick) {
        QCOMPARE(chooser.count(), 1);
        QCOMPARE(studio.quickState(), QString("choosing"));
        QVERIFY(!window->isVisible());
      } else {
        QVERIFY(!window->property("editing").toBool());
        QVERIFY(window->isVisible());
        QCOMPARE(chooser.count(), 0);
      }
      QCOMPARE(studio.marks()->edits(), edits);
      QCOMPARE(studio.style(), 3);
    } else if (action == "escape") {
      // First clear the selected mark, then disarm the tool, then leave Edit.
      studio.marks()->select(0);
      QTest::keyClick(window.get(), Qt::Key_Escape);
      QVERIFY(studio.marks()->selectedAnnotation().isEmpty());
      QVERIFY(window->property("editing").toBool());
      QCOMPARE(dismissed.count(), 0);
      QTest::keyClick(window.get(), Qt::Key_A);
      QCOMPARE(window->property("tool").toString(), QString("arrow"));
      QTest::keyClick(window.get(), Qt::Key_Escape);
      QCOMPARE(window->property("tool").toString(), QString("select"));
      QVERIFY(window->property("editing").toBool());
      QCOMPARE(dismissed.count(), 0);
      QTest::keyClick(window.get(), Qt::Key_Escape);
      QCOMPARE(dismissed.count(), quick ? 1 : 0);
      if (quick) {
        QCOMPARE(studio.quickState(), QString("cancelled"));
        QVERIFY(!window->isVisible());
      } else {
        QVERIFY(!window->property("editing").toBool());
        QVERIFY(window->isVisible());
      }
      QCOMPARE(studio.marks()->edits(), edits);
    } else {
      QQuickItem *canvas = nullptr;
      for (auto *item : window->findChildren<QQuickItem *>())
        if (QByteArray(item->metaObject()->className()).startsWith("MarkCanvas"))
          canvas = item;
      QVERIFY(canvas);
      const QPoint start = canvas->mapToScene(QPointF(canvas->width() * .6,
                                                     canvas->height() * .6)).toPoint();
      if (action == "text") {
        QTest::keyClick(window.get(), Qt::Key_T);
        QTest::mouseClick(window.get(), Qt::LeftButton, Qt::NoModifier, start);
        QTRY_VERIFY(canvas->property("typing").toBool());
        QTest::keyClick(window.get(), Qt::Key_F);
        QCOMPARE(window->activeFocusItem()->property("text").toString(), QString("f"));
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QVERIFY(!canvas->property("typing").toBool());
        QCOMPARE(studio.marks()->edits().last().text, QString("f"));
      } else {
        QTest::keyClick(window.get(), Qt::Key_B);
        QTest::mousePress(window.get(), Qt::LeftButton, Qt::NoModifier, start);
        QTest::mouseMove(window.get(), start + QPoint(30, 20));
        QVERIFY(canvas->property("dragging").toBool());
        QTest::keyClick(window.get(), Qt::Key_F);
        QTest::keyClick(window.get(), Qt::Key_Escape);
        QTest::mouseRelease(window.get(), Qt::LeftButton, Qt::NoModifier,
                            start + QPoint(30, 20));
        QVERIFY(!canvas->property("dragging").toBool());
        QCOMPARE(studio.marks()->edits(), edits);
      }
      QVERIFY(window->property("editing").toBool());
      QVERIFY(window->isVisible());
    }
    QCOMPARE(dismissed.count(), action == "escape" && quick ? 1 : 0);
    if (action != "finishes") QCOMPARE(chooser.count(), 0);
    QVERIFY(!QFileInfo::exists(clipboard()));
    QVERIFY(!QDir(temp.filePath("output")).exists());
  }
  void editorClipboardKeysKeepTheScreenshotOpen_data() {
    QTest::addColumn<bool>("autoSave");
    QTest::addColumn<bool>("ctrlS");
    QTest::addColumn<bool>("failFirst");
    QTest::newRow("copy-only") << false << false << false;
    QTest::newRow("save-and-copy") << true << false << false;
    QTest::newRow("ctrl-s-saves-anyway") << false << true << false;
    QTest::newRow("copy-fails-then-retries") << false << false << true;
  }
  void editorClipboardKeysKeepTheScreenshotOpen() {
    QFETCH(bool, autoSave);
    QFETCH(bool, ctrlS);
    QFETCH(bool, failFirst);
    QQmlEngine engine;
    auto *store = new ImageStore;
    engine.addImageProvider("frames", store);
    auto *videoStore = new ImageStore;
    engine.addImageProvider("videomarks", videoStore);
    Studio studio(store, false);
    studio.setAutoSaveScreenshots(autoSave);
    Video video;
    video.setImageStore(videoStore);
    Recorder recorder;
    ShortcutSetup shortcuts;
    Navigation navigation;
    OmarchyTheme theme(nullptr, temp.filePath("theme"), temp.filePath("theme-config"), false);
    engine.rootContext()->setContextProperty("studio", &studio);
    engine.rootContext()->setContextProperty("video", &video);
    engine.rootContext()->setContextProperty("recorder", &recorder);
    engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
    HistoryImages historyImages;
    CaptureHistoryModel history(&historyImages);
    engine.rootContext()->setContextProperty("history", &history);
    engine.rootContext()->setContextProperty("navigation", &navigation);
    FilePicker filePicker([] { return QString(); }, [] { return QString(); });
    engine.rootContext()->setContextProperty("filePicker", &filePicker);
    engine.rootContext()->setContextProperty("theme", &theme);
    engine.rootContext()->setContextProperty("captureAtStartup", true);
    prepare(studio);
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/Main.qml")));
    QTRY_VERIFY2(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QQuickWindow> window(qobject_cast<QQuickWindow *>(component.create()));
    QVERIFY2(window, qPrintable(component.errorString()));
    studio.openEditor();
    QVERIFY(window->property("editing").toBool());
    window->show();
    window->requestActivate();
    QVERIFY(QTest::qWaitForWindowExposed(window.get()));
    QTRY_VERIFY(window->isActive());
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    const auto item = [&](const QString &name) {
      QQuickItem *found = nullptr;
      std::function<void(QQuickItem *)> find = [&](QQuickItem *child) {
        if (child->objectName() == name) found = child;
        for (auto *next : child->childItems()) find(next);
      };
      find(window->contentItem());
      return found;
    };
    // With automatic saving off, the main button copies and a second one saves.
    QVERIFY(item("editorFinishButton") && item("editorSaveButton"));
    QCOMPARE(item("editorFinishButton")->property("text").toString(),
             autoSave ? QString("Copy and save") : QString("Copy"));
    QCOMPARE(item("editorSaveButton")->isVisible(), !autoSave);
    studio.marks()->edit("arrow", .1, .1, .4, .3);
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    QCOMPARE(studio.marks()->selectedAnnotation().value("type").toString(), QString("arrow"));

    // Ctrl+C and Ctrl+V copy the mark. The screenshot stays open and nothing
    // reaches the clipboard or the save folder.
    QTest::keyClick(window.get(), Qt::Key_C, Qt::ControlModifier);
    QVERIFY(studio.marks()->canPaste());
    QTest::keyClick(window.get(), Qt::Key_V, Qt::ControlModifier);
    QTest::keyClick(window.get(), Qt::Key_V, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    const auto &edits = studio.marks()->edits();
    QCOMPARE(edits.size(), 3);
    for (const auto &edit : edits) {
      QCOMPARE(edit.type, QString("arrow"));
      QCOMPARE(edit.to - edit.from, edits[0].to - edits[0].from); // Same size.
    }
    QVERIFY(edits[1].from != edits[0].from && edits[2].from != edits[1].from);
    QCOMPARE(studio.marks()->selectedAnnotation().value("index").toInt(), 2);
    QTest::keyClick(window.get(), Qt::Key_X, Qt::ControlModifier);
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    QCOMPARE(studio.marks()->edits().size(), 2);
    QVERIFY(studio.marks()->canPaste());
    // With nothing selected, Ctrl+C explains how to finish instead.
    studio.marks()->clearSelection();
    QTest::keyClick(window.get(), Qt::Key_C, Qt::ControlModifier);
    QVERIFY(window->property("currentStatus").toString().startsWith("Select a mark"));
    QTest::qWait(100);
    QCOMPARE(dismissed.count(), 0);
    QCOMPARE(studio.quickState(), QString("editing"));
    QVERIFY(!QFileInfo::exists(clipboard()));
    QVERIFY(!QDir(temp.filePath("output")).exists());

    if (failFirst) {
      // A failed copy keeps the editor and edits open, and Copy retries.
      qputenv("COPY_TEST_FAIL", "1");
      QTest::keyClick(window.get(), Qt::Key_Return, Qt::ControlModifier);
      QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("copy-failed"), 15000);
      QVERIFY(studio.status().contains("Press Copy to retry"));
      QCOMPARE(dismissed.count(), 0);
      QVERIFY(window->property("editing").toBool());
      QCOMPARE(studio.marks()->edits().size(), 2);
      qunsetenv("COPY_TEST_FAIL");
      QFile::remove(clipboard());
    }
    // Ctrl+Enter finishes the way the setting says; Ctrl+S always saves.
    if (ctrlS) QTest::keyClick(window.get(), Qt::Key_S, Qt::ControlModifier);
    else QTest::keyClick(window.get(), Qt::Key_Return, Qt::ControlModifier);
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    const bool saved = autoSave || ctrlS;
    QCOMPARE(studio.quickState(), saved ? QString("done") : QString("copied"));
    QVERIFY(QFileInfo::exists(clipboard()));
    QCOMPARE(QDir(temp.filePath("output")).exists(), saved);
    QCOMPARE(studio.savedPath().isEmpty(), !saved);
    QCOMPARE(QImage(clipboard()).size(),
             Frame::compose(Frame::applyEdits(captureImage(), studio.marks()->edits()),
                            {studio.style(), studio.padding(), studio.aspect()}).size());
  }
  void copiedTextUsesCurrentPixels() {
    QFETCH(QString, action);
    qputenv("COPY_TEST_TEXT", "1");
    QImage image(160, 100, QImage::Format_RGB32);
    image.fill(Qt::white);
    const QString input = temp.filePath("text.png");
    QVERIFY(image.save(input));
    ImageStore store;
    Studio studio(&store, false);
    studio.open(QUrl::fromLocalFile(input));
    QTRY_VERIFY_WITH_TIMEOUT(studio.secretCount() == 1, 5000);
    if (action == "pending") studio.copyText();
    if (action == "crop")
      QVERIFY(studio.marks()->cropCurrentView(0, .45, 1, 1));
    else
      studio.hideSecrets();
    if (action != "pending") studio.copyText();
    QTRY_COMPARE_WITH_TIMEOUT(studio.textNote(), QString("Copied the text."), 5000);
    const QByteArray copied = contents(clipboard());
    QVERIFY(copied.contains("Public status"));
    QVERIFY(!copied.contains("ghp_"));
  }
  void detectorFailureCannotPublishStaleText() {
    qputenv("COPY_TEST_TEXT", "1");
    const QString marker = temp.filePath("detector-started");
    QFile::remove(marker);
    QFile::remove(marker + ".release");
    qputenv("COPY_TEST_FIRST_READ_FAIL", QFile::encodeName(marker));
    QImage image(160, 100, QImage::Format_RGB32);
    image.fill(Qt::white);
    const QString input = temp.filePath("failed-detector.png");
    QVERIFY(image.save(input));
    ImageStore store;
    Studio studio(&store, false);
    studio.open(QUrl::fromLocalFile(input));
    QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 5000);
    QVERIFY(studio.canReadText());
    studio.copyText();
    QFile release(marker + ".release");
    QVERIFY(release.open(QIODevice::WriteOnly));
    release.close();
    QTRY_VERIFY_WITH_TIMEOUT(!studio.canReadText(), 5000);
    // Copy OCR is still pending after original-image detection fails.
    studio.marks()->edit("redact", .05, .05, .75, .4);
    QTRY_COMPARE_WITH_TIMEOUT(studio.textNote(), QString("Copied the text."), 5000);
    QVERIFY(contents(clipboard()).contains("Public status"));
    QVERIFY(!contents(clipboard()).contains("ghp_"));
  }
  void newerPngCopyCancelsPendingText_data() {
    QTest::addColumn<bool>("save");
    QTest::newRow("clipboard-only") << false;
    QTest::newRow("save-and-copy") << true;
  }
  void newerPngCopyCancelsPendingText() {
    QFETCH(bool, save);
    qputenv("COPY_TEST_TEXT", "1");
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 5000);
    QVERIFY(studio.canReadText());
    studio.copyText();
    QCOMPARE(studio.textNote(), QString("Reading text…"));
    if (save) studio.accept();
    else studio.copyQuick();
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy(), 5000);
    QVERIFY(!QImage::fromData(contents(clipboard())).isNull());
    QTest::qWait(500); // Let an uncancelled delayed text worker finish.
    QVERIFY(!QImage::fromData(contents(clipboard())).isNull());
  }
  void chooserActions_data() {
    QTest::addColumn<QString>("action");
    QTest::addColumn<bool>("autoSave");
    for (const QString action : {"escape", "empty", "capture-error", "close", "background",
                                 "retry", "number", "card-click", "card-double-click",
                                 "focused-card-enter", "enter", "card-edit",
                                 "save-button", "clipboard-button", "ctrl-c", "focus-ctrl-c",
                                 "modified-c"})
      for (bool autoSave : {false, true})
        QTest::newRow(qPrintable(action + (autoSave ? "-save" : "-copy"))) << action << autoSave;
  }
  void chooserActions() {
    QFETCH(QString, action);
    QFETCH(bool, autoSave);
    QQmlEngine engine;
    auto *store = new ImageStore;
    engine.addImageProvider("frames", store);
    Studio studio(store, false);
    studio.setAutoSaveScreenshots(autoSave);
    OmarchyTheme theme(nullptr, temp.filePath("theme"), temp.filePath("theme-config"), false);
    if (action != "empty")
      prepare(studio);
    else
      for (int i = 0; i < 9; ++i)
        store->put(QString("style%1").arg(i), captureImage());
    if (action == "capture-error")
      studio.scrollFailed("Capture failed with an older image still open.");
    engine.rootContext()->setContextProperty("studio", &studio);
    engine.rootContext()->setContextProperty("theme", &theme);
    FilePicker filePicker([] { return QString(); }, [] { return QString(); });
    engine.rootContext()->setContextProperty("filePicker", &filePicker);
    QQmlComponent component(&engine, QUrl::fromLocalFile(QFINDTESTDATA("../qml/FinishChooser.qml")));
    QTRY_VERIFY2(component.isReady(), qPrintable(component.errorString()));
    std::unique_ptr<QQuickWindow> chooser(qobject_cast<QQuickWindow *>(component.create()));
    QVERIFY2(chooser, qPrintable(component.errorString()));
    chooser->resize(1100, 800);
    chooser->show();
    chooser->requestActivate();
    QVERIFY(QTest::qWaitForWindowExposed(chooser.get()));
    QTest::qWait(50); // Let the offscreen scene polish its anchored layout.
    QTRY_VERIFY(chooser->activeFocusItem());
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    const auto item = [&](const QString &name) {
      QQuickItem *found = nullptr;
      std::function<void(QQuickItem *)> find = [&](QQuickItem *child) {
        if (child->objectName() == name) found = child;
        for (auto *next : child->childItems()) find(next);
      };
      find(chooser->contentItem());
      return found;
    };
    const auto click = [&](QQuickItem *control) {
      QVERIFY(control);
      QVERIFY(control->isVisible());
      QVERIFY(control->isEnabled());
      const QPoint center = control->mapToScene(QPointF(control->width() / 2,
                                                        control->height() / 2)).toPoint();
      QTest::mouseClick(chooser.get(), Qt::LeftButton, Qt::NoModifier, center);
    };
    int expectedStyle = studio.style();
    if (action == "close")
      chooser->close();
    else if (action == "background") {
      // Clicking outside the panel no longer cancels; Esc still does.
      QTest::mouseClick(chooser.get(), Qt::LeftButton, Qt::NoModifier, QPoint(2, 2));
      QTest::qWait(100);
      QCOMPARE(dismissed.count(), 0);
      QCOMPARE(studio.quickState(), QString("choosing"));
      QTest::keyClick(chooser.get(), Qt::Key_Escape);
    } else if (action == "number") {
      expectedStyle = 1;
      QTest::keyClick(chooser.get(), Qt::Key_2);
    } else if (action == "card-click" || action == "card-edit") {
      // A single click only selects. Nothing is copied, saved or closed until
      // the selection is used.
      const int before = studio.style();
      click(item("finish3"));
      QTest::qWait(400); // Longer than a double-click interval.
      QCOMPARE(dismissed.count(), 0);
      QCOMPARE(studio.quickState(), QString("choosing"));
      QCOMPARE(studio.style(), before);
      QCOMPARE(chooser->property("selected").toInt(), 3);
      QVERIFY(!QFileInfo::exists(clipboard()));
      expectedStyle = 3;
      if (action == "card-edit") {
        QSignalSpy editor(&studio, &Studio::editorRequested);
        QTest::keyClick(chooser.get(), Qt::Key_E);
        QCOMPARE(editor.count(), 1);
        QCOMPARE(studio.quickState(), QString("editing"));
        QCOMPARE(studio.style(), expectedStyle);
        QCOMPARE(dismissed.count(), 0);
        QVERIFY(!QFileInfo::exists(clipboard()));
        return;
      }
      QTest::keyClick(chooser.get(), Qt::Key_Return);
    } else if (action == "card-double-click") {
      expectedStyle = 3;
      QQuickItem *card = item("finish3");
      QVERIFY(card);
      const QPoint center = card->mapToScene(QPointF(card->width() / 2,
                                                     card->height() / 2)).toPoint();
      QTest::mouseDClick(chooser.get(), Qt::LeftButton, Qt::NoModifier, center);
    } else if (action == "focused-card-enter") {
      expectedStyle = 3;
      QVERIFY(item("finish3"));
      item("finish3")->forceActiveFocus();
      QTest::keyClick(chooser.get(), Qt::Key_Return);
    } else if (action == "enter")
      QTest::keyClick(chooser.get(), Qt::Key_Return);
    else if (action == "clipboard-button")
      click(item("clipboardButton"));
    else if (action == "save-button")
      click(item("saveButton"));
    else if (action == "modified-c") {
      QTest::keyClick(chooser.get(), Qt::Key_C, Qt::ControlModifier | Qt::AltModifier);
      QTest::qWait(100);
      QCOMPARE(dismissed.count(), 0);
      QCOMPARE(studio.quickState(), QString("choosing"));
      QVERIFY(!QFileInfo::exists(clipboard()));
      QTest::keyClick(chooser.get(), Qt::Key_Escape);
    } else if (action == "ctrl-c" || action == "focus-ctrl-c" || action == "retry") {
      if (action == "focus-ctrl-c") {
        // Keyboard focus selects the card, so Ctrl+C copies that finish.
        QVERIFY(item("finish3"));
        item("finish3")->forceActiveFocus();
        expectedStyle = 3;
      }
      if (action == "retry")
        qputenv("COPY_TEST_FAIL", "1");
      QTest::keyClick(chooser.get(), Qt::Key_C, Qt::ControlModifier);
    } else
      QTest::keyClick(chooser.get(), Qt::Key_Escape);
    if (action == "retry") {
      QTRY_VERIFY_WITH_TIMEOUT(!studio.busy(), 15000);
      QCOMPARE(dismissed.count(), 0);
      QCOMPARE(studio.quickState(), QString("copy-failed"));
      QVERIFY(chooser->isVisible());
      bool visibleError = false;
      for (auto *child : chooser->findChildren<QQuickItem *>())
        visibleError |= child->isVisible() && child->property("text").toString() == studio.status();
      QVERIFY2(visibleError, "The copy failure must be visible in the chooser.");
      qunsetenv("COPY_TEST_FAIL");
      QTest::keyClick(chooser.get(), Qt::Key_C, Qt::ControlModifier);
    }
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    const bool defaultAction = action == "number" || action == "card-click" ||
                               action == "card-double-click" ||
                               action == "focused-card-enter" || action == "enter";
    const bool saved = action == "save-button" || (autoSave && defaultAction);
    const bool copied = defaultAction || saved || action == "retry" || action == "ctrl-c" ||
                        action == "focus-ctrl-c" || action == "clipboard-button";
    QCOMPARE(studio.quickState(),
             saved ? QString("done") : copied ? QString("copied") : QString("cancelled"));
    QCOMPARE(studio.style(), expectedStyle);
    QCOMPARE(QFileInfo::exists(clipboard()), copied);
    QCOMPARE(QDir(temp.filePath("output")).exists(), saved);
    QCOMPARE(studio.savedPath().isEmpty(), !saved);
    QCOMPARE(studio.autoSaveScreenshots(), autoSave); // Overrides never change the preference.
    if (saved)
      QCOMPARE(contents(clipboard()), contents(studio.savedPath()));
    if (copied) {
      const QImage expected = Frame::compose(captureImage(), {expectedStyle, studio.padding(), studio.aspect()});
      QCOMPARE(QImage(clipboard()), expected.convertToFormat(QImage::Format_ARGB32));
      QCOMPARE(contents(clipboard() + ".calls"),
               action == "retry" ? QByteArray("copy\ncopy\n") : QByteArray("copy\n"));
    }
  }
  void copiesTheChosenFinish() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(1); // A decorated finish, not Raw.
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 15000);
    const QImage expected =
        Frame::compose(captureImage(), {studio.style(), studio.padding(), studio.aspect()});
    QVERIFY(expected.size() != captureImage().size());
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(studio.quickState(), QString("copied"));
    const QImage copied(clipboard());
    QCOMPARE(copied.size(), expected.size());
    for (int y = 0; y < copied.height(); ++y)
      for (int x = 0; x < copied.width(); ++x)
        QCOMPARE(copied.pixelColor(x, y), expected.pixelColor(x, y));
    QVERIFY(studio.savedPath().isEmpty());
    QVERIFY(!QDir(studio.outputDirectory()).exists());
  }
  void copyFailureStaysOpenAndCanRetry() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QSettings().sync();
    const auto before = filesUnder(QDir::homePath());
    QFile oldClipboard(clipboard());
    QVERIFY(oldClipboard.open(QIODevice::WriteOnly));
    oldClipboard.write("previous clipboard");
    oldClipboard.close();
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    qputenv("COPY_TEST_FAIL", "1");
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy(), 15000);
    QCOMPARE(dismissed.count(), 0);
    QCOMPARE(studio.quickState(), QString("copy-failed"));
    QVERIFY(studio.status().contains("wl-copy"));
    QVERIFY(studio.status().contains("Ctrl+C to retry"));
    QVERIFY(studio.savedPath().isEmpty());
    QVERIFY(studio.recoveryAction().isEmpty());
    QVERIFY(!QDir(studio.outputDirectory()).exists());
    QCOMPARE(contents(clipboard()), QByteArray("previous clipboard"));
    QCOMPARE(filesUnder(QDir::homePath()), before);
    qunsetenv("COPY_TEST_FAIL");
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(studio.quickState(), QString("copied"));
    QVERIFY(!QImage(clipboard()).isNull());
    QCOMPARE(filesUnder(QDir::homePath()), before);
  }
  void normalFinishStillWorksAfterCopyFailure() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    qputenv("COPY_TEST_FAIL", "1");
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy(), 15000);
    QCOMPARE(studio.quickState(), QString("copy-failed"));
    qunsetenv("COPY_TEST_FAIL");
    studio.chooseFinish(0);
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("done"), 15000);
    QVERIFY(QFileInfo::exists(studio.savedPath()));
    QCOMPARE(contents(clipboard()), contents(studio.savedPath()));
  }
  void duplicateBusyAndTerminalCallsDoNothing() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QVERIFY(studio.busy());
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    studio.chooseFinish(0);
    studio.dismissQuick();
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    studio.chooseFinish(0);
    QTest::qWait(350);
    QCOMPARE(dismissed.count(), 1);
    QCOMPARE(contents(clipboard() + ".calls"), QByteArray("copy\n"));
    QVERIFY(studio.savedPath().isEmpty());
  }
  void emptyBusyCaptureErrorAndCancelledAreGuarded() {
    ImageStore store;
    Studio studio(&store, false);
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QCOMPARE(studio.quickState(), QString("idle"));
    studio.capture(false);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QCOMPARE(studio.quickState(), QString("capturing"));
    QTRY_COMPARE(studio.quickState(), QString("capture-error"));
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QCOMPARE(dismissed.count(), 0);
    studio.scrollFinished(captureImage(), false, true);
    studio.scrollFailed("Capture failed; an older image is still open.");
    QVERIFY(studio.hasImage());
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QCOMPARE(studio.quickState(), QString("capture-error"));
    studio.dismissQuick();
    QCOMPARE(dismissed.count(), 1);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTest::qWait(350);
    QCOMPARE(studio.quickState(), QString("cancelled"));
    QCOMPARE(dismissed.count(), 1);
    QVERIFY(!QFileInfo::exists(clipboard()));
  }
  void editsAreCopiedWithoutFlushingADraft() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(8); // Raw, so pixel positions match the source.
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 15000);
    studio.openEditor();
    studio.setEditing(true);
    studio.marks()->edit("redact", 0.5, 0, 1, 1);
    studio.marks()->edit("crop", 0.25, 0, 0.75, 1);
    studio.showFinishes();
    QSettings().sync();
    const auto before = filesUnder(QDir::homePath());
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    studio.saveDraftNow(); // A shutdown flush must not write while copying.
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    const QImage copied(clipboard());
    QCOMPARE(copied.size(), QSize(80, 100));
    QCOMPARE(copied.pixelColor(60, 50), QColor("#151a20"));
    QCOMPARE(copied.pixelColor(10, 50), captureImage().pixelColor(50, 50));
    QVERIFY(copied.textKeys().isEmpty());
    studio.saveDraftNow();
    QTest::qWait(350);
    QCOMPARE(filesUnder(QDir::homePath()), before);
    QVERIFY(studio.drafts().isEmpty());
    QVERIFY(studio.savedPath().isEmpty());
    QVERIFY(!QDir(studio.outputDirectory()).exists());
  }
  void existingDraftIsLeftUntouched() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(8); // Raw, so pixel positions match the source.
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 15000);
    studio.marks()->edit("text", 0.1, 0.1, 0.1, 0.1, "Draft");
    studio.saveDraftNow();
    QCOMPARE(studio.drafts().size(), 1);
    studio.marks()->edit("redact", 0.5, 0, 1, 1);
    QSettings().sync();
    const auto before = filesUnder(QDir::homePath());
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("copied"), 15000);
    studio.saveDraftNow();
    QCOMPARE(filesUnder(QDir::homePath()), before);
    QCOMPARE(studio.drafts().size(), 1);
    QCOMPARE(QImage(clipboard()).pixelColor(120, 50), QColor("#151a20"));
  }
  void normalAcceptSavesAndCopiesRenderedEdits() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setAutoSaveScreenshots(false); // Explicit editor saves still save.
    studio.openEditor();
    studio.marks()->edit("redact", 0.5, 0, 1, 1);
    studio.marks()->edit("crop", 0.25, 0, 0.75, 1);
    studio.setStyle(1);
    studio.setKeepOriginals(true);
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 15000);
    const auto expected = Frame::compose(Frame::applyEdits(captureImage(), studio.marks()->edits()),
                                         {studio.style(), studio.padding(), studio.aspect()});
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    studio.accept();
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(studio.quickState(), QString("done"));
    QVERIFY(QFileInfo::exists(studio.savedPath()));
    const QImage saved(studio.savedPath());
    QCOMPARE(saved.size(), expected.size());
    QVERIFY(saved.size() != QSize(80, 100)); // A decorative finish still applies.
    for (int y = 0; y < saved.height(); ++y)
      for (int x = 0; x < saved.width(); ++x)
        QCOMPARE(saved.pixelColor(x, y), expected.pixelColor(x, y));
    QCOMPARE(contents(clipboard()), contents(studio.savedPath()));
    QVERIFY(saved.textKeys().isEmpty());
    QCOMPARE(studio.originalsCount(), 1);
    QVERIFY(!studio.drafts().isEmpty());
  }
  void pendingFinishIsNotOverriddenByCopy() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.chooseFinish(1); // Queued behind rendering.
    QVERIFY(studio.rendering());
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("done"), 15000);
    QCOMPARE(contents(clipboard() + ".calls"), QByteArray("copy\n"));
    QVERIFY(QFileInfo::exists(studio.savedPath()));
    QCOMPARE(contents(clipboard()), contents(studio.savedPath()));
  }
  void copyDoesNotDropAPendingRetry() {
    qputenv("COPY_TEST_SECRET", "1");
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QTRY_COMPARE(studio.secretCount(), 1);
    studio.setKeepOriginals(true);
    // A file where the originals folder belongs makes the private backup fail
    // after the finished PNG is saved, leaving "Retry backup" to recover.
    const QString originals =
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) + "/originals";
    QVERIFY(QDir().mkpath(QFileInfo(originals).absolutePath()));
    QFile blocker(originals);
    QVERIFY(blocker.open(QIODevice::WriteOnly));
    blocker.close();
    studio.chooseFinish(0); // May queue behind the first render, so wait on the state.
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("failed"), 15000);
    QVERIFY(!studio.busy());
    QCOMPARE(studio.recoveryAction(), QString("Retry backup"));
    const QString saved = studio.savedPath();
    QVERIFY(QFileInfo::exists(saved));
    const QByteArray callsBefore = contents(clipboard() + ".calls");
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTest::qWait(350);
    QVERIFY(!studio.busy());
    QCOMPARE(dismissed.count(), 0);
    QCOMPARE(studio.quickState(), QString("failed"));
    QCOMPARE(studio.recoveryAction(), QString("Retry backup"));
    QCOMPARE(studio.savedPath(), saved);
    QCOMPARE(contents(clipboard() + ".calls"), callsBefore);
    // Changing the preference or finish must not discard an outstanding backup.
    studio.setAutoSaveScreenshots(false);
    studio.setStyle(1);
    QCOMPARE(studio.style(), 0);
    studio.chooseFinish(1);
    studio.copyQuick();
    studio.openEditor();
    studio.hideSecrets();
    QCOMPARE(studio.secretCount(), 1);
    QVERIFY(studio.marks()->edits().isEmpty());
    QCOMPARE(studio.quickState(), QString("failed"));
    QCOMPARE(studio.recoveryAction(), QString("Retry backup"));
    QCOMPARE(studio.savedPath(), saved);
    QCOMPARE(contents(clipboard() + ".calls"), callsBefore);
    QVERIFY(blocker.remove());
    studio.chooseFinish(0); // The already-requested save is completed, even with the setting off.
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("done"), 15000);
    QCOMPARE(studio.savedPath(), saved);
    QVERIFY(QFileInfo::exists(originals));
  }
  void pendingSavedCopyCannotBeReplacedByCopyOnly() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    qputenv("COPY_TEST_FAIL", "1");
    studio.chooseFinish(0);
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("failed"), 15000);
    QCOMPARE(studio.recoveryAction(), QString("Retry copy"));
    const QString saved = studio.savedPath();
    studio.copyQuick();
    QCOMPARE(studio.savedPath(), saved);
    QCOMPARE(studio.quickState(), QString("failed"));
    qunsetenv("COPY_TEST_FAIL");
    studio.setAutoSaveScreenshots(false);
    studio.chooseFinish(0);
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("done"), 15000);
    QCOMPARE(studio.savedPath(), saved);
    QCOMPARE(contents(clipboard()), contents(saved));
  }
  void copyRejectsOversizedCanvasAndCanRecover() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    QImage tall(160, 12000, QImage::Format_ARGB32_Premultiplied);
    tall.fill(QColor("#446688"));
    studio.scrollFinished(tall, false, true);
    studio.setAspect(1); // Small source, but a square finish would exceed 144 megapixels.
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 15000);
    studio.copyQuick();
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("copy-failed"), 15000);
    QVERIFY(studio.status().contains("80 megapixels"));
    QVERIFY(!QFileInfo::exists(clipboard()));
    QVERIFY(!QDir(studio.outputDirectory()).exists());
    QVERIFY(studio.savedPath().isEmpty());
    studio.setAspect(0);
    studio.copyQuick();
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("copied"), 15000);
    QVERIFY(!QImage(clipboard()).isNull());
  }
  void missingClipboardToolStaysOpen() {
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    const QString stub = temp.filePath("bin/wl-copy");
    QVERIFY(QFile::remove(stub));
    QVERIFY(QMetaObject::invokeMethod(&studio, "copyQuick"));
    QTRY_VERIFY_WITH_TIMEOUT(!studio.busy(), 15000);
    QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), stub));
    QCOMPARE(studio.quickState(), QString("copy-failed"));
    QVERIFY(studio.status().contains("installed"));
    QVERIFY(studio.status().contains("Ctrl+C to retry"));
    QVERIFY(studio.savedPath().isEmpty());
    QVERIFY(!QFileInfo::exists(clipboard()));
  }
  void noticeSaysWhetherTheScreenshotWasSaved() {
    ImageStore store;
    Studio copiedOnly(&store, false);
    QVERIFY(copiedOnly.finishNotice().summary.isEmpty()); // Nothing happened yet.
    prepare(copiedOnly);
    qputenv("COPY_TEST_FAIL", "1");
    QVERIFY(QMetaObject::invokeMethod(&copiedOnly, "copyQuick"));
    QTRY_VERIFY_WITH_TIMEOUT(!copiedOnly.busy(), 15000);
    QVERIFY(copiedOnly.finishNotice().summary.isEmpty()); // No stale success.
    qunsetenv("COPY_TEST_FAIL");
    QVERIFY(QMetaObject::invokeMethod(&copiedOnly, "copyQuick"));
    QTRY_COMPARE_WITH_TIMEOUT(copiedOnly.quickState(), QString("copied"), 15000);
    const auto copied = copiedOnly.finishNotice();
    QCOMPARE(copied.summary, QString("Screenshot copied"));
    QCOMPARE(copied.body, QString("Copied to clipboard"));
    // The preview looks like a saved screenshot's, but lives in the private
    // runtime folder (RAM on most systems), never under HOME.
    const QString runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    QVERIFY2(copied.image.startsWith(runtime + "/"), qPrintable(copied.image));
    QVERIFY(!copied.image.startsWith(QDir::homePath() + "/"));
    QCOMPARE(contents(copied.image), contents(clipboard()));
    QCOMPARE(QFileInfo(copied.image).permissions() & (QFile::ReadGroup | QFile::ReadOther),
             QFileDevice::Permissions());
    // A second copy replaces the preview instead of piling up files.
    const QString firstPreview = copied.image;
    Studio again(&store, false);
    prepare(again);
    QVERIFY(QMetaObject::invokeMethod(&again, "copyQuick"));
    QTRY_COMPARE_WITH_TIMEOUT(again.quickState(), QString("copied"), 15000);
    QCOMPARE(again.finishNotice().image, firstPreview);
    QCOMPARE(QDir(QFileInfo(firstPreview).absolutePath()).entryList(QDir::Files).size(), 1);

    Studio saved(&store, false);
    prepare(saved);
    saved.chooseFinish(0);
    QTRY_COMPARE_WITH_TIMEOUT(saved.quickState(), QString("done"), 15000);
    const auto finished = saved.finishNotice();
    QCOMPARE(finished.summary, QString("Screenshot copied"));
    QCOMPARE(finished.body,
             "Saved in " + QFileInfo(saved.savedPath()).absolutePath().replace(QDir::homePath(), "~"));
    QCOMPARE(finished.image, saved.savedPath());

    Studio cancelled(&store, false);
    prepare(cancelled);
    cancelled.dismissQuick();
    QVERIFY(cancelled.finishNotice().summary.isEmpty());
  }
  void copyWithoutNotificationDoesNotWriteAPreview_data() {
    QTest::addColumn<bool>("enabled");
    QTest::addColumn<bool>("available");
    QTest::newRow("disabled") << false << true;
    QTest::newRow("unavailable") << true << false;
    QTest::newRow("disabled-and-unavailable") << false << false;
  }
  void copyWithoutNotificationDoesNotWriteAPreview() {
    QFETCH(bool, enabled);
    QFETCH(bool, available);
    const QString helper = temp.filePath("bin/notify-send");
    if (!available)
      QVERIFY(QFile::remove(helper));
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setNotifications(enabled);
    const auto runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    const auto before = filesUnder(runtime);
    studio.copyQuick();
    QTRY_COMPARE_WITH_TIMEOUT(studio.quickState(), QString("copied"), 15000);
    QVERIFY(studio.finishNotice().image.isEmpty());
    QCOMPARE(filesUnder(runtime), before);
    if (!available)
      QVERIFY(QFile::link(QCoreApplication::applicationFilePath(), helper));
  }
  void copiesRawPixelsWithoutSaving_data() {
    QTest::addColumn<bool>("keepOriginals");
    QTest::addColumn<bool>("automatic");
    for (bool keepOriginals : {false, true})
      for (bool automatic : {false, true})
        QTest::newRow(qPrintable(QString("originals-%1-automatic-%2").arg(keepOriginals).arg(automatic)))
            << keepOriginals << automatic;
  }
  void copiesRawPixelsWithoutSaving() {
    QFETCH(bool, keepOriginals);
    QFETCH(bool, automatic);
    ImageStore store;
    Studio studio(&store, false);
    prepare(studio);
    studio.setStyle(8); // Raw: the copy is exactly the source pixels.
    QTRY_VERIFY_WITH_TIMEOUT(!studio.rendering(), 15000);
    studio.setKeepOriginals(keepOriginals);
    if (automatic)
      studio.setAutoSaveScreenshots(false);
    QSettings().sync();
    const auto before = filesUnder(QDir::homePath());
    QSignalSpy dismissed(&studio, &Studio::dismissRequested);
    if (automatic) {
      studio.chooseFinish(8);
    } else
      studio.copyQuick();
    QTRY_COMPARE_WITH_TIMEOUT(dismissed.count(), 1, 15000);
    QCOMPARE(studio.quickState(), QString("copied"));
    QVERIFY(!studio.busy());
    QVERIFY(studio.savedPath().isEmpty());
    QVERIFY(studio.recoveryAction().isEmpty());
    const QByteArray png = contents(clipboard());
    QVERIFY(png.startsWith("\x89PNG\r\n\x1a\n"));
    const QImage copied = QImage::fromData(png, "png");
    QCOMPARE(copied.size(), captureImage().size());
    const QImage source = captureImage();
    for (int y = 0; y < copied.height(); ++y)
      for (int x = 0; x < copied.width(); ++x)
        QCOMPARE(copied.pixelColor(x, y), source.pixelColor(x, y));
    QVERIFY(copied.textKeys().isEmpty());
    QVERIFY(!copied.colorSpace().isValid());
    studio.saveDraftNow(); // The real main also flushes drafts at shutdown.
    QTest::qWait(350);
    QVERIFY(studio.drafts().isEmpty());
    QCOMPARE(studio.originalsCount(), 0);
    QVERIFY(!QDir(studio.outputDirectory()).exists());
    QCOMPARE(filesUnder(QDir::homePath()), before);
  }

  void directKeepFinishAndFinishCardFlow() {
    QSettings().clear();
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ImageStore store;
    Studio studio(&store, false);
    studio.setOutputDirectory(QUrl::fromLocalFile(dir.path()));
    studio.setAutoSaveScreenshots(false);
    studio.setSkipChooser(true);
    studio.setStyle(2); // Deep

    // Default direct mode still copies Raw (backwards-compatible default).
    QVERIFY(!studio.directKeepFinish());
    studio.setDirectKeepFinish(true);
    QVERIFY(studio.directKeepFinish());

    // Unique runtime copy previews do not overwrite each other.
    const QString first = Studio::writeRuntimeCopyPng("PNG_A");
    const QString second = Studio::writeRuntimeCopyPng("PNG_B");
    QVERIFY(!first.isEmpty() && !second.isEmpty());
    QVERIFY(first != second);
    QVERIFY(QFileInfo::exists(first));
    QVERIFY(QFileInfo::exists(second));

    // Finish Card shows, updates finish in place, redacts secrets, and hands off to Edit.
    QuickAccessController card(&store);
    Studio::Snapshot snap;
    snap.original = captureImage();
    snap.options = Frame::Options{2, 0.05, 0};
    snap.name = "Region capture";
    snap.filePath = first;
    snap.saved = false;
    snap.secrets = {QRectF(0.1, 0.1, 0.2, 0.08)};
    snap.textRead = true;

    QVERIFY(card.show(snap));
    QVERIFY(card.active());
    QTRY_VERIFY_WITH_TIMEOUT(!card.busy(), 5000);
    QCOMPARE(card.style(), 2);
    QCOMPARE(card.secretCount(), 1);

    // Editing emits the snapshot and dismisses the card.
    QSignalSpy editSpy(&card, &QuickAccessController::editRequested);
    QSignalSpy dismissSpy(&card, &QuickAccessController::dismissed);
    card.edit();
    QCOMPARE(editSpy.count(), 1);
    QCOMPARE(dismissSpy.count(), 1);
    QVERIFY(!card.active());
  }
  void finishCardFailedHideSecretsDoesNotCommitOrLeaveDrag() {
    ImageStore store;
    QuickAccessController card(&store);
    card.setCopyHandler([](const QByteArray &, QString &err) {
      err = "simulated clipboard failure";
      return false;
    });
    Studio::Snapshot snap;
    snap.original = captureImage();
    snap.options = {0, 0.05, 0};
    snap.name = "SecretShot";
    snap.saved = false;
    snap.textRead = true;
    snap.secrets = {QRectF(0.1, 0.1, 0.3, 0.1)};
    QVERIFY(card.show(snap));
    QTRY_VERIFY_WITH_TIMEOUT(!card.busy(), 5000);
    QCOMPARE(card.secretCount(), 1);
    QVERIFY(!card.filePath().isEmpty());
    const QString initialPath = card.filePath();
    QVERIFY(QFileInfo::exists(initialPath));

    card.hideSecrets();
    QTRY_VERIFY_WITH_TIMEOUT(!card.busy(), 5000);
    // Edits must NOT have committed on failure, so secretCount stays 1 and the
    // stale unredacted runtime PNG is invalidated.
    QCOMPARE(card.secretCount(), 1);
    QVERIFY(card.filePath().isEmpty());
    QVERIFY(!QFileInfo::exists(initialPath));
    QVERIFY(card.statusNote().contains("simulated clipboard failure"));
    card.dismiss();
  }
  void finishCardDismissedWorkerNeverPublishesClipboard() {
    ImageStore store;
    QuickAccessController card(&store);
    int copyCalls = 0;
    card.setCopyHandler([&](const QByteArray &, QString &) {
      ++copyCalls;
      return true;
    });
    Studio::Snapshot snap;
    snap.original = QImage(1600, 1000, QImage::Format_ARGB32_Premultiplied);
    snap.original.fill(QColor("#1e293b"));
    snap.options = {0, 0.05, 0};
    snap.name = "DismissRace";
    snap.saved = false;
    snap.textRead = true;
    QVERIFY(card.show(snap));
    QTRY_VERIFY_WITH_TIMEOUT(!card.busy(), 5000);
    card.selectStyle(2);
    // Dismiss immediately while background render is in flight.
    card.dismiss();
    QTest::qWait(400);
    QCOMPARE(copyCalls, 0);
  }
  void legacyFinishSettingsMigrateAwayFromDesktopAndEmber() {
    QSettings s;
    s.setValue("style", 6);
    s.remove("styleVersion");
    ImageStore store;
    Studio studio(&store, false);
    QCOMPARE(studio.style(), 1);
    QCOMPARE(QSettings().value("styleVersion").toInt(), 2);
  }
};

int main(int argc, char **argv) {
  if (QFileInfo(QString::fromLocal8Bit(argv[0])).fileName() == "hyprctl") {
    // The active display, for an immediate capture. Nothing else answers.
    if (argc == 3 && QByteArray(argv[1]) == "-j" && QByteArray(argv[2]) == "monitors") {
      std::fprintf(stdout, "[{\"name\":\"%s\",\"focused\":true}]\n",
                   qgetenv("HYPRCTL_TEST_MONITOR").constData());
      return 0;
    }
    return 1;
  }
  if (QFileInfo(QString::fromLocal8Bit(argv[0])).fileName() == "tesseract") {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly))
      return 2;
    const QImage image = QImage::fromData(input.readAll());
    if (qEnvironmentVariableIsSet("COPY_TEST_TEXT")) {
      if (image.isNull()) return 3;
      const QString marker = qEnvironmentVariable("COPY_TEST_FIRST_READ_FAIL");
      if (!marker.isEmpty()) {
        QFile first(marker);
        if (first.open(QIODevice::WriteOnly | QIODevice::NewOnly)) {
          first.close();
          QElapsedTimer waiting;
          waiting.start();
          while (!QFileInfo::exists(marker + ".release") && waiting.elapsed() < 5000)
            QThread::msleep(10);
          return 1;
        }
      }
      QThread::msleep(marker.isEmpty() ? 200 : 1500);
      if (image.height() > 110 && qGray(image.pixel(40, 40)) > 80)
        std::fputs("5\t1\t1\t1\t1\t1\t20\t20\t200\t40\t99\t"
                   "ghp_R8x2KqLm4Vn7Pz9Wt3Ys6Bd1Fh5Jc0Ae2Gk\n", stdout);
      std::fprintf(stdout, "5\t1\t1\t1\t2\t1\t20\t%d\t200\t40\t99\tPublic status\n",
                   image.height() > 110 ? 120 : 10);
      return 0;
    }
    if (qEnvironmentVariableIsSet("COPY_TEST_SECRET"))
      std::fputs("5\t1\t1\t1\t1\t1\t10\t10\t100\t20\t99\t"
                 "ghp_R8x2KqLm4Vn7Pz9Wt3Ys6Bd1Fh5Jc0Ae2Gk\n", stdout);
    return 0;
  }
  if (argc > 1 && QByteArray(argv[1]) == "--type")
    return clipboardStub(argc, argv);
  QTemporaryDir home, runtime;
  if (!home.isValid() || !runtime.isValid())
    return 2;
  qputenv("XDG_RUNTIME_DIR", QFile::encodeName(runtime.path()));
  qputenv("HOME", QFile::encodeName(home.path()));
  qputenv("XDG_CONFIG_HOME", QFile::encodeName(home.filePath("config")));
  qputenv("XDG_DATA_HOME", QFile::encodeName(home.filePath("data")));
  qputenv("XDG_CACHE_HOME", QFile::encodeName(home.filePath("cache")));
  qputenv("QT_QPA_PLATFORM", "offscreen");
  qputenv("QT_QUICK_BACKEND", "software");
  // Desktop platform themes such as gtk3 try to open a display.
  qunsetenv("QT_QPA_PLATFORMTHEME");
  qunsetenv("WAYLAND_DISPLAY");
  qunsetenv("HYPRLAND_INSTANCE_SIGNATURE");
  QGuiApplication app(argc, argv);
  QCoreApplication::setOrganizationName("Omaframe-test");
  QCoreApplication::setApplicationName("QuickCopy");
  QuickCopyTest test;
  return QTest::qExec(&test, argc, argv);
}
#include "quick-copy-test.moc"
