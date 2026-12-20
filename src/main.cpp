#include "capture-dismissal.hpp"
#include "capture-request.hpp"
#include "file-picker.hpp"
#include "navigation.hpp"
#include "omarchy-theme.hpp"
#include "pins.hpp"
#include "quick-access.hpp"
#include "recording.hpp"
#include "shortcuts.hpp"
#include "studio.hpp"
#include "history.hpp"
#include "video.hpp"
#include "window-targets.hpp"
#include <LayerShellQt/Window>
#include <QCommandLineParser>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFont>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QPalette>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickWindow>
#include <QScreen>
#include <QSettings>
#include <QStandardPaths>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QtConcurrent>
#include <algorithm>
#include <cstdio>
#include <memory>

int main(int argc, char **argv) {
  QElapsedTimer startup;
  startup.start();
  const bool profile = qEnvironmentVariableIsSet("OMAFRAME_PROFILE_STARTUP");
  auto mark = [&](const char *phase) {
    if (profile)
      fprintf(stderr, "startup %lld ms: %s\n", startup.elapsed(), phase);
  };
  QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  qInstallMessageHandler(
      [](QtMsgType, const QMessageLogContext &, const QString &message) {
        fprintf(stderr, "%s\n", qPrintable(message));
      });
  QGuiApplication app(argc, argv);
  mark("GUI application ready");
  app.setOrganizationName("Omaframe");
  app.setApplicationName("Omaframe");
  app.setApplicationVersion(QStringLiteral(OMAFRAME_VERSION));
  app.setDesktopFileName("io.github.btsouth.omaframe");
  app.setQuitOnLastWindowClosed(false);
  QThreadPool::globalInstance()->setMaxThreadCount(
      std::clamp(QThread::idealThreadCount(), 2, 6));
  QCommandLineParser parser;
  parser.setApplicationDescription(
      "Screenshots and screen recordings for Omarchy. With no option, "
      "select an area, window or display to capture.");
  parser.addHelpOption();
  parser.addVersionOption();
  parser.addOption(
      {"record",
       "Select an area, window or display to record, or stop the current "
       "Omaframe recording."});
  parser.addOption({"stop-recording",
                    "Stop an Omaframe recording; fail if none is active."});
  parser.addOption(
      {"pause-recording", "Pause the current Omaframe recording."});
  parser.addOption(
      {"resume-recording", "Resume the current Omaframe recording."});
  parser.addOption({"toggle-recording-pause",
                    "Pause or resume the current Omaframe recording."});
  parser.addOption({"toggle-recording-mic",
                    "Mute or unmute the microphone during an active recording."});
  parser.addOption({"toggle-recording-sound",
                    "Mute or unmute computer sound during an active recording."});
  parser.addOption({"history", "Open saved captures and editable drafts."});
  parser.addOption({"clipboard", "Open an image currently on the clipboard."});
  parser.addOption({"studio", "Open the Omaframe window."});
  parser.addOption({"capture", "Capture a region immediately."});
  parser.addOption(
      {"delay", "Wait N seconds before taking a screenshot (0..30).", "N"});
  QCommandLineOption rememberedDelay("delayed-capture",
                                     "Use the remembered screenshot delay.");
  rememberedDelay.setFlags(QCommandLineOption::HiddenFromHelp);
  parser.addOption(rememberedDelay);
  parser.addOption({"direct",
                    "Finish this screenshot without the finish chooser."});
  parser.addOption({"chooser",
                    "End this screenshot in the finish chooser."});
  parser.addOption({"repeat", "Capture the last selected screen area again."});
  parser.addOption({"screen", "Capture the active monitor immediately."});
  parser.addOption({"scroll",
                    "Click a window to capture as one tall scrolling "
                    "image."});
  parser.addPositionalArgument("file", "Image or video to open.", "[file]");
  parser.process(app);
  int delaySeconds = -1;
  QString delayError;
  if (!CaptureRequest::cliDelay(parser, delaySeconds, delayError)) {
    fprintf(stderr, "%s\n", qPrintable(delayError));
    return 1;
  }
  CaptureRequest::ChooserOverride chooserOverride;
  QString chooserError;
  if (!CaptureRequest::cliOverride(parser, chooserOverride, chooserError)) {
    fprintf(stderr, "%s\n", qPrintable(chooserError));
    return 1;
  }
  if (parser.isSet("delayed-capture")) {
    if (parser.isSet("delay") || !parser.positionalArguments().isEmpty() ||
        parser.isSet("studio") || parser.isSet("history") ||
        parser.isSet("clipboard") || parser.isSet("screen") ||
        parser.isSet("repeat") || parser.isSet("scroll") ||
        parser.isSet("record") || parser.isSet("stop-recording") ||
        parser.isSet("pause-recording") || parser.isSet("resume-recording") ||
        parser.isSet("toggle-recording-pause") ||
        parser.isSet("toggle-recording-mic") ||
        parser.isSet("toggle-recording-sound")) {
      fprintf(stderr, "The delayed shortcut is for screenshot capture only.\n");
      return 1;
    }
    const int remembered =
        QSettings().value("screenshot/delaySeconds", 3).toInt();
    delaySeconds = remembered == 5 || remembered == 10 ? remembered : 3;
  }
  if (parser.isSet("clipboard")) {
    if (!parser.positionalArguments().isEmpty() || parser.isSet("studio") ||
        parser.isSet("history") || parser.isSet("screen") ||
        parser.isSet("repeat") || parser.isSet("scroll") ||
        parser.isSet("record") || parser.isSet("delay") ||
        parser.isSet("delayed-capture") || parser.isSet("stop-recording") ||
        parser.isSet("pause-recording") || parser.isSet("resume-recording") ||
        parser.isSet("toggle-recording-pause") ||
        parser.isSet("toggle-recording-mic") ||
        parser.isSet("toggle-recording-sound")) {
      fprintf(stderr, "The --clipboard option cannot be combined with other capture or mode options.\n");
      return 1;
    }
  }
  const bool captureStartup =
      parser.positionalArguments().isEmpty() && !parser.isSet("studio") &&
      !parser.isSet("history") && !parser.isSet("clipboard");
  const QString file =
      parser.positionalArguments().isEmpty()
          ? QString()
          : QFileInfo(parser.positionalArguments().first()).absoluteFilePath();
  const QString command =
      parser.isSet("stop-recording")           ? "stop-recording"
      : parser.isSet("pause-recording")        ? "pause-recording"
      : parser.isSet("resume-recording")       ? "resume-recording"
      : parser.isSet("toggle-recording-pause") ? "toggle-recording-pause"
      : parser.isSet("toggle-recording-mic")   ? "toggle-recording-mic"
      : parser.isSet("toggle-recording-sound") ? "toggle-recording-sound"
      : parser.isSet("record")                 ? "record"
      : !file.isEmpty()                        ? "open"
      : parser.isSet("clipboard")              ? "clipboard"
      : parser.isSet("history")                ? "history"
      : parser.isSet("studio")                 ? "studio"
      : parser.isSet("repeat")                 ? "repeat"
      : parser.isSet("screen")                 ? "screen"
      : parser.isSet("scroll")                 ? "scroll"
                                               : "capture";
  const bool recordingControl =
      command == "stop-recording" || command == "pause-recording" ||
      command == "resume-recording" || command == "toggle-recording-pause" ||
      command == "toggle-recording-mic" || command == "toggle-recording-sound";
  const QString socketName =
      QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation) +
      "/omaframe-" +
      QString::fromLatin1(QCryptographicHash::hash(qgetenv("WAYLAND_DISPLAY"),
                                                   QCryptographicHash::Sha256)
                              .toHex()
                              .left(12));
  const QString detachSocketName = socketName + ".detach";
  bool detachedCapture = false;
  QLockFile lock(socketName + ".lock");
  std::unique_ptr<QLockFile> detachLock;
  if (!lock.tryLock(0)) {
    QLocalSocket client;
    client.connectToServer(socketName);
    if (!client.waitForConnected(1500)) {
      fprintf(stderr, "Omaframe is already starting. Try again in a moment.\n");
      return 1;
    }
    QJsonObject request{{"command", command},
                        {"file", file},
                        {"delaySeconds", delaySeconds}};
    if (chooserOverride != CaptureRequest::ChooserOverride::Default)
      request.insert("chooser", CaptureRequest::chooserName(chooserOverride));
    client.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    client.waitForBytesWritten(1000);
    if (client.bytesAvailable() == 0 && !client.waitForReadyRead(4000))
      return 1;
    const QByteArray reply = client.readAll().trimmed();
    if (reply != "detach")
      return reply == "ok" ? 0 : 1;
    // The primary Omaframe window is actively editing a video or image. Run
    // this screenshot in an independent short-lived instance so the open
    // editor stays untouched and visible (allowing screenshots of Omaframe).
    detachLock = std::make_unique<QLockFile>(socketName + ".detach.lock");
    if (!detachLock->tryLock(0)) {
      // Another detached capture already owns the screen (selecting, scrolling,
      // or counting down). Forward the request so a repeated shortcut cancels
      // an active countdown, and report busy otherwise.
      QLocalSocket detachClient;
      detachClient.connectToServer(detachSocketName);
      if (detachClient.waitForConnected(1000)) {
        detachClient.write(
            QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
        detachClient.waitForBytesWritten(1000);
        if (detachClient.bytesAvailable() > 0 ||
            detachClient.waitForReadyRead(2000)) {
          if (detachClient.readAll().trimmed() == "ok")
            return 0;
        }
      }
      fprintf(stderr,
              "Omaframe is already capturing. Finish or cancel the current "
              "screenshot first.\n");
      return 1;
    }
    detachedCapture = true;
  }
  if (recordingControl)
    return 1;
  QLocalServer server;
  if (!detachedCapture) {
    QLocalServer::removeServer(socketName);
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(socketName))
      return 1;
  }
  QLocalServer detachServer;
  if (detachedCapture) {
    QLocalServer::removeServer(detachSocketName);
    detachServer.setSocketOptions(QLocalServer::UserAccessOption);
    detachServer.listen(detachSocketName);
  }
  auto releaseDetach = [&] {
    if (detachServer.isListening()) {
      detachServer.close();
      QLocalServer::removeServer(detachSocketName);
    }
    if (detachLock)
      detachLock->unlock();
  };
  auto *store = new ImageStore;
  // The studio opens on its own start screen. The sample image is optional.
  Studio studio(store, false, captureStartup);
  studio.setDetachedCapture(detachedCapture);
  QObject::connect(&app, &QCoreApplication::aboutToQuit, &studio,
                   &Studio::saveDraftNow);
  // The engine owns both stores once they are added.
  auto *videoMarks = new ImageStore;
  Video video(nullptr, captureStartup);
  Navigation navigation;
  auto *historyImages = new HistoryImages;
  CaptureHistoryModel history(historyImages);
  QObject::connect(&studio, &Studio::outputDirectoryChanged, &history, &CaptureHistoryModel::foldersChanged);
  QObject::connect(&video, &Video::outputDirectoryChanged, &history, &CaptureHistoryModel::foldersChanged);
  QObject::connect(&history, &CaptureHistoryModel::deleteDraft, &app, [&](const QString &kind, const QString &id) {
    if (kind == "video") video.deleteDraft(id);
    else studio.deleteDraft(id);
  });
  video.setImageStore(videoMarks);
  Recorder recorder;
  AudioLevels audioLevels;
  QObject::connect(&recorder, &Recorder::changed, &audioLevels, [&] {
    audioLevels.configure(recorder.audioPreview(), recorder.audioSession(),
                          recorder.pausePending() ? "pending" : recorder.state(),
                          recorder.micAudio(), recorder.desktopAudio());
  });
  ShortcutSetup shortcuts;
  // Setting up the recording shortcut also gives the recorder its stop key.
  QObject::connect(&shortcuts, &ShortcutSetup::changed, &recorder, [&] {
    if (shortcuts.available() && !shortcuts.checking()) {
      recorder.setStopKey(shortcuts.recordKey());
      recorder.setPauseKey(shortcuts.pauseKey());
    }
  });
  QObject::connect(&studio, &Studio::videoRequested, &video, &Video::open);
  // Chrome follows the live Omarchy theme and the `monospace` font alias,
  // like the Omarchy shell. Rendered output keeps its own palette.
  OmarchyTheme theme;
  app.setFont(QFont(theme.fontFamily(), 10));
  // Stock controls in every window (tooltips, dialogs, text fields, scroll
  // bars) read the application palette, so keep it in step with the theme.
  auto applyPalette = [&theme] {
    const QColor bg = theme.alpha(theme.background(), 1), text = theme.text();
    QPalette palette;
    palette.setColor(QPalette::Window, bg);
    palette.setColor(QPalette::WindowText, text);
    palette.setColor(QPalette::Base, theme.well());
    palette.setColor(QPalette::AlternateBase, theme.mix(theme.well(), text, 0.04));
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::Button, theme.mix(bg, text, 0.08));
    palette.setColor(QPalette::ButtonText, text);
    palette.setColor(QPalette::Highlight, theme.accent());
    palette.setColor(QPalette::HighlightedText, theme.onAccent());
    palette.setColor(QPalette::Light, theme.mix(bg, text, 0.06));
    palette.setColor(QPalette::Mid, theme.mix(bg, text, 0.18));
    palette.setColor(QPalette::Dark, theme.mix(bg, text, 0.3));
    palette.setColor(QPalette::PlaceholderText, theme.faint());
    palette.setColor(QPalette::ToolTipBase, bg);
    palette.setColor(QPalette::ToolTipText, text);
    palette.setColor(QPalette::Link, theme.accent());
    palette.setColor(QPalette::Disabled, QPalette::Text, theme.faint());
    palette.setColor(QPalette::Disabled, QPalette::WindowText, theme.faint());
    palette.setColor(QPalette::Disabled, QPalette::ButtonText, theme.faint());
    QGuiApplication::setPalette(palette);
  };
  applyPalette();
  auto syncDesktopBackdrop = [&theme, &studio, &video] {
    const Frame::DesktopBackdrop next{theme.wallpaperPath(), theme.background(),
                                      theme.accent(), true};
    if (next == Frame::desktopBackdrop())
      return;
    Frame::setDesktopBackdrop(next);
    studio.refreshDesktopBackdrop();
    video.refreshDesktopBackdrop();
  };
  syncDesktopBackdrop();
  QObject::connect(&theme, &OmarchyTheme::changed, &app, [&] {
    applyPalette();
    syncDesktopBackdrop();
  });
  FilePicker filePicker([&] { return studio.outputDirectory(); },
                        [&] { return video.outputDirectory(); });
  QQmlApplicationEngine engine;
  engine.addImageProvider("frames", store);
  engine.addImageProvider("history", historyImages);
  engine.rootContext()->setContextProperty("history", &history);
  engine.addImageProvider("videomarks", videoMarks);
  engine.rootContext()->setContextProperty("theme", &theme);
  engine.rootContext()->setContextProperty("studio", &studio);
  engine.rootContext()->setContextProperty("video", &video);
  engine.rootContext()->setContextProperty("navigation", &navigation);
  engine.rootContext()->setContextProperty("recorder", &recorder);
  engine.rootContext()->setContextProperty("audioLevels", &audioLevels);
  engine.rootContext()->setContextProperty("shortcuts", &shortcuts);
  engine.rootContext()->setContextProperty("filePicker", &filePicker);
  engine.rootContext()->setContextProperty("captureAtStartup", captureStartup);
  // Pinned screenshots keep this process running until the last one closes.
  auto *pinImages = new PinImages;
  engine.addImageProvider("pins", pinImages);
  PinBoard pins(pinImages, [&] { return studio.outputDirectory(); });
  // Floating post-capture Finish Card.
  QuickAccessController quickCard(store);
  quickCard.setEngine(&engine);
  engine.rootContext()->setContextProperty("quickCard", &quickCard);
  // Screenshot notifications still waiting for a click to edit.
  int pendingNotices = 0;
  pins.setEngine(&engine);
  engine.rootContext()->setContextProperty("pins", &pins);
  QObject::connect(&pins, &PinBoard::saved, &history, &CaptureHistoryModel::foldersChanged);
  QObject::connect(&quickCard, &QuickAccessController::trashed, &history,
                   &CaptureHistoryModel::foldersChanged);
  // The capture path only creates a selection surface. Load the chooser
  // after selection, and the full editor only when explicitly requested.
  QQuickWindow *window = nullptr;
  QQuickWindow *chooser = nullptr;
  QQuickWindow *recordSetup = nullptr;
  QQuickWindow *recordControl = nullptr;
  QQuickWindow *scrollControl = nullptr;
  QQuickWindow *captureCountdown = nullptr;
  bool quickRecordingReview = false, reviewReturnsToStudio = false;
  bool delayedEditorOrigin = false;
  QObject::connect(&video, &Video::opening, &app,
                   [&] { quickRecordingReview = false; });
  QObject::connect(&studio, &Studio::sourceChanged, &app,
                   [&] { quickRecordingReview = false; });
  auto ensureWindow = [&]() -> bool {
    studio.ensureStartupMetadata();
    video.ensureStartupMetadata();
    if (window)
      return true;
    const auto count = engine.rootObjects().size();
    engine.load(QUrl("qrc:/qml/Main.qml"));
    if (engine.rootObjects().size() == count)
      return false;
    window = qobject_cast<QQuickWindow *>(engine.rootObjects().last());
    return window != nullptr;
  };
  QObject::connect(&video, &Video::frameGrabbed, &app,
                   [&](const QImage &image, const QString &name) {
                     if (!studio.openImage(image, name))
                       return;
                     if (ensureWindow()) {
                       window->setProperty("videoMode", false);
                       window->setProperty("editing", false);
                       window->show();
                       window->requestActivate();
                     }
                   });
  auto ensureChooser = [&]() -> bool {
    if (chooser)
      return true;
    const auto count = engine.rootObjects().size();
    engine.load(QUrl("qrc:/qml/FinishChooser.qml"));
    if (engine.rootObjects().size() == count)
      return false;
    chooser = qobject_cast<QQuickWindow *>(engine.rootObjects().last());
    return chooser != nullptr;
  };
  auto requestNavigation = [&](const QString &cmd, const QUrl &path = QUrl(),
                               int seconds = -1,
                               CaptureRequest::ChooserOverride override = {}) {
    const QString chooser = CaptureRequest::chooserName(override);
    if (window)
      QMetaObject::invokeMethod(window, "requestCaptureNavigation",
                                Q_ARG(QVariant, cmd), Q_ARG(QVariant, path),
                                Q_ARG(QVariant, seconds), Q_ARG(QVariant, chooser));
    else
      navigation.request(cmd, path, seconds, chooser);
  };
  QList<QQuickWindow *> selections;
  std::unique_ptr<QQmlComponent> selectionComponent;
  auto screenFor = [](const QString &name) {
    for (auto *screen : QGuiApplication::screens())
      if (screen->name() == name)
        return screen;
    return QGuiApplication::primaryScreen();
  };
  // A quick edit or a recording review is a short task. Float it at a
  // comfortable size on the display it came from instead of squeezing it
  // into a tile. Hyprland only; other compositors keep their own placement.
  // Omarchy keeps image and video tools opaque; Omaframe's editor is one, so
  // the window behind never shows through a screenshot being edited. A quick
  // edit or review also floats at a comfortable size on its display.
  auto adjustWindow = [&](QQuickWindow *surface, bool floating) {
    if (!surface)
      return;
    const qint64 pid = QCoreApplication::applicationPid();
    const QString title = surface->title();
    (void)QtConcurrent::run([pid, title, floating] {
      auto hyprctl = [](const QStringList &args) {
        QProcess p;
        p.start("hyprctl", args);
        if (!p.waitForFinished(800)) {
          p.kill();
          p.waitForFinished(100);
          return QByteArray();
        }
        return p.exitCode() == 0 ? p.readAllStandardOutput() : QByteArray();
      };
      auto dispatch = [&](const QString &lua, const QStringList &legacy) {
        const QByteArray out = hyprctl({"dispatch", lua});
        if (out.isEmpty() || out.trimmed() != "ok")
          hyprctl(QStringList{"dispatch"} + legacy);
      };
      for (int attempt = 0; attempt < 30; ++attempt) {
        const auto clients = QJsonDocument::fromJson(
            WindowTargets::hyprlandQuery("j/clients", {"-j", "clients"}, 800))
                                 .array();
        for (const auto &value : clients) {
          const auto client = value.toObject();
          if (client.value("pid").toInteger() != pid ||
              client.value("title").toString() != title)
            continue;
          // Size it for the display Hyprland put it on, which is where the
          // user is working, minus the space its bar reserves.
          int width = 1320, height = 760;
          QString workspace;
          for (const auto &item : QJsonDocument::fromJson(
                   WindowTargets::hyprlandQuery("j/monitors", {"-j", "monitors"},
                                                800))
                                      .array()) {
            const auto m = item.toObject();
            if (m.value("id").toInt(-1) != client.value("monitor").toInt(-2))
              continue;
            workspace = QString::number(m.value("activeWorkspace").toObject().value("id").toInt());
            const double scale = std::max(0.1, m.value("scale").toDouble(1));
            int w = m.value("width").toInt(), h = m.value("height").toInt();
            if (m.value("transform").toInt() % 2)
              std::swap(w, h);
            const auto reserved = m.value("reserved").toArray();
            const int usableW = qRound(w / scale) - (reserved.size() == 4 ? reserved[0].toInt() + reserved[2].toInt() : 0);
            const int usableH = qRound(h / scale) - (reserved.size() == 4 ? reserved[1].toInt() + reserved[3].toInt() : 0);
            width = std::min(1560, qRound(usableW * 0.86));
            height = std::min(1020, qRound(usableH * 0.88));
          }
          const QString target = "address:" + client.value("address").toString();
          dispatch(QString("hl.dsp.window.set_prop({ window = \"%1\", prop = \"opaque\", value = \"on\" })")
                       .arg(target),
                   {"setprop", target, "opaque", "1"});
          if (!floating)
            return;
          // A window that opens while a special workspace is shown (Omarchy's
          // screensaver, a scratchpad) would stay hidden there once it closes.
          if (client.value("workspace").toObject().value("name").toString().startsWith("special:") &&
              !workspace.isEmpty() && workspace != "0") {
            dispatch(QString("hl.dsp.window.move({ window = \"%1\", workspace = \"%2\" })")
                         .arg(target, workspace),
                     {"movetoworkspace", workspace + "," + target});
            dispatch(QString("hl.dsp.focus({ window = \"%1\" })").arg(target),
                     {"focuswindow", target});
          }
          if (!client.value("floating").toBool())
            dispatch(QString("hl.dsp.window.float({ window = \"%1\", action = \"enable\" })")
                         .arg(target),
                     {"setfloating", target});
          dispatch(QString("hl.dsp.window.resize({ window = \"%1\", x = %2, y = %3 })")
                       .arg(target).arg(width).arg(height),
                   {"resizewindowpixel", QString("exact %1 %2,%3").arg(width).arg(height).arg(target)});
          dispatch(QString("hl.dsp.window.center({ window = \"%1\" })").arg(target),
                   {"centerwindow"});
          return;
        }
        QThread::msleep(50);
      }
    });
  };
  auto notify = [](const QString &summary, const QString &body,
                   const QString &image) {
    if (!QSettings().value("notifications", true).toBool() ||
        QStandardPaths::findExecutable("notify-send").isEmpty())
      return;
    // Without an installed icon, daemons show a placeholder; send none.
    const QString icon =
        !image.isEmpty() ? image
                         : QStandardPaths::locate(
                               QStandardPaths::GenericDataLocation,
                               "icons/hicolor/scalable/apps/omaframe.svg");
    QStringList args{"--app-name=Omaframe"};
    if (!icon.isEmpty())
      args << "--icon" << icon;
    QProcess::startDetached("notify-send", args << summary << body);
  };
  // Recording review ends like a quick screenshot: the video goes on the
  // clipboard, the window closes (or returns to the studio when the recording
  // started there), and a notification says where the file is. A failed copy
  // or export keeps the review open. Videos opened in the studio stay open.
  auto finishReview = [&] {
    const bool original = window && window->property("videoUnchanged").toBool() &&
                          !window->property("videoSavedCurrent").toBool();
    if (navigation.saving() || !quickRecordingReview || !window ||
        !video.copyFile(original))
      return;
    const bool edited = !original && !video.savedPath().isEmpty();
    quickRecordingReview = false;
    const QString folder =
        QFileInfo(original || video.savedPath().isEmpty()
                      ? video.source().toLocalFile()
                      : video.savedPath())
            .absolutePath()
            .replace(QDir::homePath(), "~");
    notify(edited ? "Edited video copied" : "Video copied", "Saved in " + folder,
           QString());
    if (reviewReturnsToStudio) {
      reviewReturnsToStudio = false;
      window->setProperty("recordingReview", false);
      window->setProperty("aiRecordingReview", false);
      window->setProperty("videoMode", false);
      return;
    }
    window->close();
  };
  QObject::connect(&video, &Video::originalAccepted, &app,
                   [&](const QUrl &) { finishReview(); });
  QObject::connect(&video, &Video::exported, &app,
                   [&](const QUrl &) {
                     // QML records the saved edit signature before a normal
                     // quick review closes. Save-and-continue owns its exit.
                     if (!navigation.saving())
                       QTimer::singleShot(0, &app, finishReview);
                   });
  auto placeLayer = [](QQuickWindow *surface, QScreen *screen,
                       const QString &scope) {
    if (!screen)
      return;
    auto *layer = LayerShellQt::Window::get(surface);
    layer->setScope(scope);
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setExclusiveZone(-1);
    layer->setAnchors(LayerShellQt::Window::Anchors::fromInt(
        LayerShellQt::Window::AnchorTop | LayerShellQt::Window::AnchorBottom |
        LayerShellQt::Window::AnchorLeft | LayerShellQt::Window::AnchorRight));
    layer->setKeyboardInteractivity(
        LayerShellQt::Window::KeyboardInteractivityExclusive);
    surface->setScreen(screen);
    layer->setScreen(screen);
    surface->setGeometry(screen->geometry());
  };
  auto clearSelections = [&] {
    for (auto *selection : selections) {
      selection->hide();
      selection->deleteLater();
    }
    selections.clear();
  };
  auto hideCaptureSurfaces = [&] {
    quickCard.dismiss();
    if (window)
      window->hide();
    if (chooser)
      chooser->hide();
    clearSelections();
  };
  // The recorder hides only its own surfaces. A screenshot can be in progress
  // during a recording, and clearing its selector here would strand it.
  auto hideRecorderSurfaces = [&] {
    if (recordSetup)
      recordSetup->hide();
    if (recordControl)
      recordControl->hide();
  };
  auto hideAll = [&] {
    hideCaptureSurfaces();
    if (recordSetup)
      recordSetup->hide();
    if (recordControl)
      recordControl->hide();
  };
  auto showStudioWindow = [&] {
    if (!ensureWindow()) {
      app.exit(1);
      return;
    }
    const bool wasVisible = window->isVisible();
    window->show();
    window->requestActivate();
    if (!wasVisible)
      adjustWindow(window, false);
  };
  QObject::connect(&navigation, &Navigation::confirmationRequested, &app,
                   showStudioWindow);
  // A finished or cancelled capture returns to the studio if it started
  // there, and otherwise ends this short-lived process.
  auto endQuickTask = [&] {
    if (recorder.active()) {
      studio.leaveQuickMode();
      return;
    }
    recorder.reset();
    if (studio.takeReturnToStudio()) {
      studio.leaveQuickMode();
      showStudioWindow();
      return;
    }
    if (pins.count() || pendingNotices || quickCard.active()) {
      // Stay for the pins, Finish Card, or a notification that can still be
      // clicked, ready for the next shortcut like a fresh start.
      studio.leaveQuickMode();
      studio.closeImage();
      return;
    }
    QTimer::singleShot(0, &app, &QCoreApplication::quit);
  };
  auto showChooser = [&] {
    if (window)
      window->hide();
    if (!ensureChooser()) {
      app.exit(1);
      return;
    }
    clearSelections();
    placeLayer(chooser, screenFor(studio.captureMonitor()),
               "omaframe-finishes");
    chooser->show();
    chooser->requestActivate();
  };
  auto showRecordSetup = [&] {
    hideRecorderSurfaces();
    if (!studio.quickMode())
      hideCaptureSurfaces();
    if (!recordSetup) {
      QQmlComponent component(&engine, QUrl("qrc:/qml/RecordSetup.qml"));
      recordSetup = qobject_cast<QQuickWindow *>(component.create());
      if (!recordSetup) {
        app.exit(1);
        return;
      }
    }
    auto *screen = screenFor(studio.captureMonitor());
    if (!screen) {
      app.exit(1);
      return;
    }
    shortcuts.refresh();
    auto *layer = LayerShellQt::Window::get(recordSetup);
    layer->setScope("omaframe-record-setup");
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setExclusiveZone(-1);
    layer->setAnchors(LayerShellQt::Window::Anchors::fromInt(0));
    layer->setKeyboardInteractivity(
        LayerShellQt::Window::KeyboardInteractivityOnDemand);
    recordSetup->setScreen(screen);
    layer->setScreen(screen);
    recordSetup->resize(std::min(620, screen->geometry().width()),
                        std::min(recordSetup->property("wantedHeight").toInt(),
                                 screen->geometry().height()));
    recordSetup->show();
    recordSetup->requestActivate();
  };
  QObject::connect(&recorder, &Recorder::setupRequested, &app, showRecordSetup);
  QObject::connect(&recorder, &Recorder::hideRequested, &app,
                   hideRecorderSurfaces);
  QObject::connect(&recorder, &Recorder::selectionRequested, &app, [&] {
    studio.setRecordingSelection(true);
    studio.capture(true);
  });
  QObject::connect(&studio, &Studio::recordModeEntered, &app,
                   [&] { recorder.prepare(false); });
  QObject::connect(&studio, &Studio::recordOptionsRequested, &app,
                   [&] { recorder.showSetup(); });
  QObject::connect(&studio, &Studio::recordRegionSelected, &recorder,
                   [&](const QString &monitor, const QRectF &area) {
                     recorder.regionSelected(monitor, area, true);
                   });
  QObject::connect(&recorder, &Recorder::controlRequested, &app, [&] {
    const auto placement = recorder.visibleControl();
    auto *screen = screenFor(placement.display);
    if (placement.bounds.isEmpty() || !screen ||
        screen->name() != placement.display) {
      recorder.layoutChanged();
      return;
    }
    if (!recordControl) {
      QQmlComponent component(&engine, QUrl("qrc:/qml/RecordingControl.qml"));
      recordControl = qobject_cast<QQuickWindow *>(component.create());
      if (!recordControl) {
        recorder.stop();
        return;
      }
    }
    auto *layer = LayerShellQt::Window::get(recordControl);
    layer->setScope("omaframe-record-control");
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setExclusiveZone(-1);
    layer->setKeyboardInteractivity(
        LayerShellQt::Window::KeyboardInteractivityNone);
    layer->setAnchors(LayerShellQt::Window::Anchors::fromInt(
        LayerShellQt::Window::AnchorTop | LayerShellQt::Window::AnchorLeft));
    const auto origin =
        placement.bounds.topLeft() - screen->geometry().topLeft();
    layer->setMargins(QMargins(origin.x(), origin.y(), 0, 0));
    recordControl->setScreen(screen);
    layer->setScreen(screen);
    recordControl->resize(placement.bounds.size());
    recordControl->show();
  });
  // The scrolling capture's progress control appears only after the first
  // frame is taken, at the place Studio reserved for it: outside the capture
  // when there was room, otherwise just inside its top, which Plan.coverTop
  // keeps out of the stitch.
  auto showScrollControl = [&](const QString &monitor, const QRect &bounds) {
    auto *screen = screenFor(monitor);
    if (!screen || bounds.isEmpty()) {
      studio.scrollCapture()->cancel();
      return;
    }
    if (!scrollControl) {
      QQmlComponent component(&engine, QUrl("qrc:/qml/ScrollControl.qml"));
      scrollControl = qobject_cast<QQuickWindow *>(component.create());
      if (!scrollControl) {
        studio.scrollCapture()->cancel();
        return;
      }
    }
    auto *layer = LayerShellQt::Window::get(scrollControl);
    layer->setScope("omaframe-scroll-control");
    layer->setLayer(LayerShellQt::Window::LayerOverlay);
    layer->setExclusiveZone(-1);
    // Exclusive keyboard layers also capture pointer events on Hyprland,
    // which would swallow the page's wheel events after the first frame.
    layer->setKeyboardInteractivity(
        LayerShellQt::Window::KeyboardInteractivityOnDemand);
    layer->setAnchors(LayerShellQt::Window::Anchors::fromInt(
        LayerShellQt::Window::AnchorTop | LayerShellQt::Window::AnchorLeft));
    const QPoint origin = bounds.topLeft() - screen->geometry().topLeft();
    layer->setMargins(QMargins(origin.x(), origin.y(), 0, 0));
    scrollControl->setScreen(screen);
    layer->setScreen(screen);
    scrollControl->resize(bounds.size());
    scrollControl->show();
    scrollControl->requestActivate();
  };
  QObject::connect(&studio, &Studio::scrollRequested, &app, showScrollControl);
  QObject::connect(&studio, &Studio::scrollEnded, &app, [&] {
    if (scrollControl)
      scrollControl->hide();
    releaseDetach();
  });
  auto openReview = [&](const QUrl &path, bool returnsToStudio, bool forAi) {
    hideAll();
    studio.leaveQuickMode();
    reviewReturnsToStudio = returnsToStudio;
    if (!ensureWindow()) {
      app.exit(1);
      return;
    }
    video.open(path);
    quickRecordingReview = true;
    window->setProperty("recordingReview", true);
    window->setProperty("aiRecordingReview", forAi);
    window->show();
    window->requestActivate();
    adjustWindow(window, true);
  };
  bool pendingReviewReturnsToStudio = false;
  bool pendingReviewForAi = false;
  auto requestReview = [&](const QUrl &path, bool returnsToStudio, bool forAi) {
    pendingReviewReturnsToStudio = returnsToStudio;
    pendingReviewForAi = forAi;
    requestNavigation("review", path);
  };
  // A recording stopped while a screenshot is being selected, finished or
  // edited opens its review once that screenshot is done.
  QUrl pendingReview;
  bool queuedReviewForAi = false;
  QObject::connect(&recorder, &Recorder::completed, &app,
                   [&](const QUrl &path) {
                     const bool forAi = recorder.takeRecordForAi();
                     if (studio.quickMode()) {
                       pendingReview = path;
                       queuedReviewForAi = forAi;
                       notify("Recording saved",
                              "Its review opens when you finish this screenshot.",
                              QString());
                       return;
                     }
                     requestReview(path, studio.takeReturnToStudio(), forAi);
                   });
  QObject::connect(&recorder, &Recorder::dismissRequested, &app, [&] {
    hideRecorderSurfaces();
    if (studio.quickMode())
      return;
    hideCaptureSurfaces();
    endQuickTask();
  });
  for (auto *screen : QGuiApplication::screens())
    QObject::connect(screen, &QScreen::geometryChanged, &recorder,
                     [&](const QRect &) { recorder.layoutChanged(); });
  QObject::connect(
      &app, &QGuiApplication::screenAdded, &recorder, [&](QScreen *screen) {
        recorder.layoutChanged();
        QObject::connect(screen, &QScreen::geometryChanged, &recorder,
                         [&](const QRect &) { recorder.layoutChanged(); });
      });
  QObject::connect(&app, &QGuiApplication::screenRemoved, &recorder,
                   [&](QScreen *) { recorder.layoutChanged(); });
  CaptureDismissal::Boundary dismissal(&app);
  // This runs on every launch, so only log: a delayed capture retries the
  // restore itself and reports a real failure to the user.
  dismissal.recover([](bool success) {
    if (!success)
      qWarning("Could not restore Omaframe's dismissal animations at startup.");
  });
  QObject::connect(
      &studio, &Studio::delayHideRequested, &app, [&](quint64 generation) {
        delayedEditorOrigin = true;
        if (!shortcuts.checking())
          shortcuts.refresh();
        dismissal.begin(
            generation, QGuiApplication::primaryScreen(),
            [&] {
              hideCaptureSurfaces();
              if (window)
                window->destroy();
              if (chooser)
                chooser->destroy();
            },
            [&, generation](bool success) {
              studio.delayDesktopCleared(generation, success);
            });
      });
  QObject::connect(&studio, &Studio::delayBadgeRequested, &app, [&] {
    const auto generation = studio.delayGeneration();
    dismissal.placeBadge(generation, [&, generation](QScreen *screen) {
      if (!studio.currentDelay(generation))
        return;
      if (!captureCountdown) {
        QQmlComponent component(&engine, QUrl("qrc:/qml/CaptureCountdown.qml"));
        captureCountdown = qobject_cast<QQuickWindow *>(component.create());
      }
      if (!captureCountdown || !screen) {
        studio.cancelDelayedCapture();
        return;
      }
      auto *layer = LayerShellQt::Window::get(captureCountdown);
      layer->setScope(CaptureDismissal::scope);
      layer->setLayer(LayerShellQt::Window::LayerOverlay);
      layer->setExclusiveZone(-1);
      layer->setAnchors(LayerShellQt::Window::AnchorTop);
      layer->setKeyboardInteractivity(
          LayerShellQt::Window::KeyboardInteractivityNone);
      layer->setMargins(QMargins(0, 64, 0, 0));
      captureCountdown->setScreen(screen);
      layer->setScreen(screen);
      captureCountdown->setMask(QRegion(270, 16, 60, 32));
      captureCountdown->show();
    });
  });
  QObject::connect(
      &studio, &Studio::delayClearRequested, &app, [&](quint64 generation) {
        if (!captureCountdown) {
          studio.delayBadgeCleared(generation, false);
          return;
        }
        dismissal.clear(generation, captureCountdown,
                        [&, generation](bool success) {
                          studio.delayBadgeCleared(generation, success);
                        });
      });
  QObject::connect(&studio, &Studio::delayCancelled, &app, [&] {
    releaseDetach();
    delayedEditorOrigin = false;
    if (captureCountdown) {
      captureCountdown->hide();
      captureCountdown->destroy();
    }
    hideCaptureSurfaces();
    const bool returning = studio.takeReturnToStudio();
    studio.leaveQuickMode();
    const bool quitting = !returning && pendingReview.isEmpty() && !recorder.active() &&
                          !pins.count() && !pendingNotices && !quickCard.active();
    const auto request = studio.beginDelayCleanup();
    dismissal.cancel([&, quitting, request](bool restored) {
      studio.finishDelayCleanup(request, restored);
      if (quitting && studio.currentCaptureRequest(request) && !studio.busy() &&
          !video.busy() && !studio.quickMode() && !studio.delayedCapture() &&
          !recorder.active() &&
          !(window && window->isVisible()))
        QTimer::singleShot(0, &app, &QCoreApplication::quit);
    });
    if (!pendingReview.isEmpty() && !recorder.active()) {
      const QUrl review = pendingReview;
      const bool forAi = queuedReviewForAi;
      pendingReview.clear();
      queuedReviewForAi = false;
      requestReview(review, returning, forAi);
    } else if (returning)
      showStudioWindow();
  });
  QObject::connect(&studio, &Studio::delayFailed, &app, [&] {
    notify("Screenshot cancelled",
           "Could not clear the screenshot surfaces or restore their animations safely.", {});
    // Keep the failure visible even when desktop notifications are disabled.
    showStudioWindow();
  });
  QObject::connect(&studio, &Studio::hideStudio, &app, hideCaptureSurfaces);
  QObject::connect(&studio, &Studio::selectionDone, &app, [&] {
    clearSelections();
    if (!studio.scrollSelection() && !studio.delayedCapture())
      releaseDetach();
  });
  QObject::connect(&studio, &Studio::chooserRequested, &app, showChooser);
  QObject::connect(&studio, &Studio::captureFailed, &app, showChooser);
  QObject::connect(&studio, &Studio::showStudio, &app, showStudioWindow);
  QObject::connect(&studio, &Studio::editorRequested, &app, [&] {
    if (chooser)
      chooser->hide();
    const bool wasVisible = window && window->isVisible();
    if (!ensureWindow()) {
      app.exit(1);
      return;
    }
    window->setProperty("editing", true);
    window->setProperty("videoMode", false);
    window->setScreen(screenFor(studio.captureMonitor()));
    window->show();
    window->requestActivate();
    if (!wasVisible)
      adjustWindow(window, studio.quickMode());
  });
  // Quit once nothing of Omaframe is left: no window, pin, capture,
  // recording or notification waiting for a click.
  auto quitIfIdle = [&] {
    QTimer::singleShot(0, &app, [&] {
      const auto windows = QGuiApplication::allWindows();
      const bool open = std::any_of(windows.cbegin(), windows.cend(), [](QWindow *w) {
        return w->isVisible() && w->title() != PinBoard::overlayTitle &&
               w->title() != "Omaframe finish card";
      });
      if (!open && !pins.count() && !quickCard.active() && !pendingNotices &&
          !studio.quickMode() && !studio.busy() && !studio.delayedCapture() &&
          !studio.pinningSnapshot() && !video.busy() && !recorder.active() &&
          pendingReview.isEmpty())
        QCoreApplication::quit();
    });
  };
  QObject::connect(&quickCard, &QuickAccessController::dismissed, &app, quitIfIdle);
  quickCard.setEditHandler([&](const Studio::Snapshot &snap) {
    return studio.reopen(snap);
  });
  QObject::connect(&studio, &Studio::snapshotPinFinished, &app,
                   [&](bool ok) {
                     if (!ok)
                       quitIfIdle();
                   });
  QObject::connect(&quickCard, &QuickAccessController::pinRequested, &app,
                   [&](const Studio::Snapshot &snap, bool withFinish) {
                     studio.pinSnapshot(snap, withFinish);
                   });
  quickCard.setSyncDraftHandler([&](const Studio::Snapshot &snap) {
    const bool ok = studio.syncSnapshotDraft(snap);
    if (ok)
      history.refresh();
    return ok;
  });
  QObject::connect(&studio, &Studio::sourceChanged, &app, [&] {
    if (studio.hasImage()) {
      quickRecordingReview = false;
      if (quickCard.active())
        quickCard.dismiss();
    }
  });
  // A finished screenshot's notification opens it in the editor again when
  // clicked, as it was: its marks and finish still editable, not the flat
  // PNG. Omaframe waits for that while the notification is up, at most a
  // minute.
  auto notifyEditable = [&](const Studio::Notice &notice) {
    if (!QSettings().value("notifications", true).toBool() ||
        QStandardPaths::findExecutable("notify-send").isEmpty())
      return;
    const auto snapshot = std::make_shared<Studio::Snapshot>(studio.snapshot());
    auto *process = new QProcess(&app);
    QStringList args{"--app-name=Omaframe", "--action=default=Edit"};
    if (!notice.image.isEmpty())
      args << "--icon" << notice.image;
    args << notice.summary << notice.body + ". Click to edit.";
    ++pendingNotices;
    auto done = std::make_shared<bool>(false);
    auto finish = [&, process, snapshot, done](bool clicked) {
      if (*done)
        return;
      *done = true;
      process->deleteLater();
      --pendingNotices;
      if (!clicked || !studio.reopen(*snapshot))
        quitIfIdle();
    };
    QObject::connect(process, &QProcess::finished, &app, [process, finish] {
      finish(process->readAllStandardOutput().trimmed() == "default");
    });
    QObject::connect(process, &QProcess::errorOccurred, &app,
                     [finish](QProcess::ProcessError error) {
                       if (error == QProcess::FailedToStart)
                         finish(false);
                     });
    QTimer::singleShot(60000, process, [process] { process->kill(); });
    process->start("notify-send", args);
  };
  QObject::connect(&studio, &Studio::dismissRequested, &app, [&] {
    releaseDetach();
    delayedEditorOrigin = false;
    // Read it before returning to the studio clears the quick state.
    const Studio::Notice notice = studio.finishNotice();
    const Studio::Snapshot snap = studio.snapshot();
    const auto notifyScreenshot = [&] {
      if (notice.summary.isEmpty())
        return;
      if (studio.finishCard() && !recorder.active() && quickCard.show(snap))
        return;
      notifyEditable(notice);
    };
    hideCaptureSurfaces();
    const bool returning = !recorder.active() && studio.takeReturnToStudio();
    if (!pendingReview.isEmpty() && !recorder.active()) {
      const QUrl review = pendingReview;
      const bool forAi = queuedReviewForAi;
      pendingReview.clear();
      queuedReviewForAi = false;
      notifyScreenshot();
      requestReview(review, returning, forAi);
      return;
    }
    if (returning) {
      studio.leaveQuickMode();
      recorder.reset();
      showStudioWindow();
      return;
    }
    notifyScreenshot();
    endQuickTask();
  });
  QObject::connect(
      &studio, &Studio::selectionReady, &app, [&](const QStringList &names) {
        delayedEditorOrigin = false;
        mark("capture pixels ready");
        if (!selectionComponent)
          selectionComponent = std::make_unique<QQmlComponent>(
              &engine, QUrl("qrc:/qml/Selection.qml"));
        for (const auto &name : names) {
          auto *screen = screenFor(name);
          if (!screen || screen->name() != name) {
            studio.cancelSelection();
            return;
          }
          auto *selection = qobject_cast<QQuickWindow *>(
              selectionComponent->createWithInitialProperties(
                  {{"monitorName", name}}));
          if (!selection) {
            studio.cancelSelection();
            return;
          }
          selections.append(selection);
          placeLayer(selection, screenFor(name), "omaframe-selection");
          if (profile) {
            auto firstFrame = std::make_shared<bool>(true);
            QObject::connect(selection, &QQuickWindow::frameSwapped, &app,
                             [&, firstFrame] {
                               if (*firstFrame) {
                                 *firstFrame = false;
                                 mark("selector frame presented");
                               }
                             });
          }
          selection->show();
        }
      });
  QObject::connect(&app, &QGuiApplication::screenRemoved, &studio,
                   [&](QScreen *) {
                     if (studio.quickState() == "selecting")
                       studio.cancelSelection();
                   });
  QObject::connect(&studio, &Studio::pinRequested, &app,
                   [&](const QImage &image, const QString &monitor, const QRectF &area,
                       double displayWidth) {
                     // Without a capture area, it opens where the editor is.
                     // The window knows the display's fractional scale; the
                     // screen only knows it rounded up.
                     if (area.isEmpty() && window && window->isVisible() && window->screen()) {
                       pins.add(image, window->screen()->name(), {}, window->devicePixelRatio());
                       return;
                     }
                     auto *screen = screenFor(monitor);
                     const double logical = screen ? screen->geometry().width() : 0;
                     pins.add(image, monitor, area,
                              logical > 0 && displayWidth > 0 ? displayWidth / logical : 0);
                   });
  QObject::connect(&history, &CaptureHistoryModel::pin, &app, [&](const QImage &image) {
    const bool here = window && window->isVisible() && window->screen();
    pins.add(image, here ? window->screen()->name() : QString(), {},
             here ? window->devicePixelRatio() : 0);
  });
  // The last pin closed. Quit when nothing else of Omaframe is open, as a
  // finished capture would have.
  QObject::connect(&pins, &PinBoard::emptied, &app, quitIfIdle);
  QObject::connect(&history, &CaptureHistoryModel::navigate, &app,
                   [&](const QString &cmd, const QUrl &path) {
                     requestNavigation(cmd, path);
                   });
  QObject::connect(&navigation, &Navigation::proceed, &app,
                   [&](const QString &cmd, const QUrl &path, int seconds,
                       const QString &chooser) {
                     if (window && !(cmd == "capture" && seconds > 0)) {
                       if (cmd != "open" && cmd != "clipboard")
                         window->setProperty("historyMode", false);
                       // Keep the current editor alive while an open,
                       // clipboard read, or in-app capture is still running.
                       // Cancelling a capture returns to the open video.
                       const bool keepVideoUntilSuccess =
                           cmd == "open" || cmd == "clipboard" ||
                           cmd == "review" || cmd == "video-draft" ||
                           cmd == "capture" || cmd == "screen" ||
                           cmd == "repeat" || cmd == "scroll" ||
                           cmd == "record";
                       if (!keepVideoUntilSuccess) {
                         window->setProperty("videoMode", false);
                         window->setProperty("recordingReview", false);
                         window->setProperty("aiRecordingReview", false);
                       }
                     }
                     if (!(cmd == "capture" && seconds > 0) &&
                         cmd != "open" && cmd != "clipboard" &&
                         cmd != "capture" && cmd != "screen" &&
                         cmd != "repeat" && cmd != "scroll" &&
                         cmd != "record")
                       quickRecordingReview = false;
                     if (cmd == "quit" &&
                         (pins.count() || pendingNotices || quickCard.active())) {
                       // Closing the window leaves the pins on screen, and a
                       // screenshot notification clickable.
                       studio.closeImage();
                       if (window)
                         window->hide();
                     } else if (cmd == "quit") {
                       if (window)
                         window->setProperty("closingApproved", true);
                       QTimer::singleShot(0, &app, &QCoreApplication::quit);
                     } else if (cmd == "history") {
                       mark("history requested");
                       studio.closeImage();
                       showStudioWindow();
                       if (window) window->setProperty("historyMode", true);
                     } else if (cmd == "home") {
                       studio.closeImage();
                       if (window)
                         window->setProperty("operationStatus", "");
                       showStudioWindow();
                     } else if (cmd == "record")
                       studio.captureVideo();
                     else if (cmd == "capture" || cmd == "screen" ||
                              cmd == "repeat") {
                       auto override = CaptureRequest::ChooserOverride::Default;
                       CaptureRequest::parseChooser(chooser, override);
                       studio.setChooserOverride(override);
                       if (cmd == "repeat")
                         studio.repeatLastArea();
                       else if (cmd == "capture" && seconds > 0)
                         studio.delayCapture(seconds);
                       else
                         studio.capture(cmd == "capture");
                     } else if (cmd == "scroll")
                       studio.captureScroll();
                     else if (cmd == "review")
                       openReview(path, pendingReviewReturnsToStudio,
                                  pendingReviewForAi);
                     else if (cmd == "video-draft") {
                       video.resumeDraft(path.toString());
                       showStudioWindow();
                     } else if (cmd == "image-draft") {
                       studio.resumeDraft(path.toString());
                       showStudioWindow();
                     } else if (cmd == "open") {
                       if (!ensureWindow()) {
                         app.exit(1);
                         return;
                       }
                       studio.open(path);
                       showStudioWindow();
                     } else if (cmd == "clipboard") {
                       if (!ensureWindow()) {
                         app.exit(1);
                         return;
                       }
                       studio.openClipboard();
                       showStudioWindow();
                     }
                   });
  QObject::connect(&detachServer, &QLocalServer::newConnection, &app, [&] {
    while (auto *client = detachServer.nextPendingConnection()) {
      QObject::connect(client, &QLocalSocket::disconnected, client,
                       &QObject::deleteLater);
      QObject::connect(client, &QLocalSocket::readyRead, &app, [&, client] {
        if (client->bytesAvailable() > 16384) {
          client->abort();
          return;
        }
        if (!client->canReadLine())
          return;
        const auto request =
            QJsonDocument::fromJson(client->readLine()).object();
        QString cmd;
        int seconds;
        CaptureRequest::ChooserOverride override;
        if (!CaptureRequest::decode(request, cmd, seconds, override)) {
          client->write("invalid\n");
          client->disconnectFromServer();
          return;
        }
        const auto handling =
            CaptureRequest::handle(cmd, studio.delayedCapture(), true);
        if (handling == CaptureRequest::Handling::Cancel) {
          client->write("ok\n");
          client->disconnectFromServer();
          studio.cancelDelayedCapture();
          return;
        }
        client->write("busy\n");
        client->disconnectFromServer();
      });
    }
  });
  QObject::connect(&server, &QLocalServer::newConnection, &app, [&] {
    while (auto *client = server.nextPendingConnection()) {
      QObject::connect(client, &QLocalSocket::disconnected, client,
                       &QObject::deleteLater);
      QObject::connect(client, &QLocalSocket::readyRead, &app, [&, client] {
        if (client->bytesAvailable() > 16384) {
          client->abort();
          return;
        }
        if (!client->canReadLine())
          return;
        const auto request =
            QJsonDocument::fromJson(client->readLine()).object();
        QString cmd;
        int seconds;
        CaptureRequest::ChooserOverride override;
        if (!CaptureRequest::decode(request, cmd, seconds, override)) {
          client->write("invalid\n");
          client->disconnectFromServer();
          return;
        }
        if (CaptureRequest::dispatchControl(
                cmd, recorder.active(),
                [&](const QString &control) {
                  QObject::connect(&recorder, &Recorder::pauseFinished, client,
                                   [client](bool success) {
                                     client->write(success ? "ok\n" : "unhandled\n");
                                     client->disconnectFromServer();
                                   });
                  const bool paused = control == "pause-recording" ||
                      (control == "toggle-recording-pause" && recorder.state() != "paused");
                  if (!recorder.setPaused(paused)) {
                    client->write("unhandled\n");
                    client->disconnectFromServer();
                  }
                },
                [&] {
                  const bool handled = recorder.active();
                  client->write(handled ? "ok\n" : "unhandled\n");
                  client->disconnectFromServer();
                  if (handled)
                    recorder.stop();
                },
                [&](const QString &control) {
                  const bool handled =
                      control == "toggle-recording-mic"
                          ? recorder.toggleLiveMicMuted()
                          : recorder.toggleLiveSoundMuted();
                  client->write(handled ? "ok\n" : "unhandled\n");
                  client->disconnectFromServer();
                }))
          return;
        const bool editorOpen =
            window && window->isVisible() &&
            (window->property("videoMode").toBool() || studio.hasImage());
        if (CaptureRequest::shouldDetachScreenshot(
                cmd, editorOpen, recorder.active(), studio.quickMode(),
                studio.delayedCapture())) {
          client->write("detach\n");
          client->disconnectFromServer();
          return;
        }
        const auto handling = CaptureRequest::handle(
            cmd, studio.delayedCapture(), studio.busy() || video.busy());
        if (handling != CaptureRequest::Handling::Proceed) {
          client->write(
              handling == CaptureRequest::Handling::Cancel ? "ok\n" : "busy\n");
          client->disconnectFromServer();
          if (handling == CaptureRequest::Handling::Cancel)
            studio.cancelDelayedCapture();
          return;
        }
        client->write("ok\n");
        client->disconnectFromServer();
        if (recorder.active()) {
          if (!studio.busy() && !video.busy() && !studio.quickMode()) {
            if (cmd == "repeat")
              requestNavigation(cmd, {}, seconds, override);
            else if (cmd == "capture" || cmd == "screen" || cmd == "scroll")
              requestNavigation(cmd, {}, seconds, override);
          }
          return;
        }
        if (studio.busy() || video.busy())
          return;
        if (studio.quickMode()) {
          // The recording shortcut switches an open selector to video.
          if (cmd == "record" && studio.quickState() == "selecting") {
            studio.recordInstead();
            return;
          }
          if (scrollControl && scrollControl->isVisible())
            scrollControl->requestActivate();
          else if (chooser && chooser->isVisible())
            chooser->requestActivate();
          else if (window && window->isVisible())
            window->requestActivate();
          return;
        }
        if (cmd == "open")
          requestNavigation(
              cmd, QUrl::fromLocalFile(request.value("file").toString()));
        else if (cmd == "record" || cmd == "repeat" || cmd == "capture" ||
                 cmd == "screen" || cmd == "scroll" || cmd == "history" ||
                 cmd == "clipboard")
          requestNavigation(cmd, {}, seconds, override);
        else
          showStudioWindow();
      });
    }
  });
  if (!captureStartup) {
    if (!ensureWindow())
      return 1;
    adjustWindow(window, false);
  }
  if (command == "history") QTimer::singleShot(0, &app, [&] { requestNavigation("history"); });
  if (!captureStartup && command != "history") {
    auto folders = History::previousFolders();
    folders.append(video.outputDirectory());
    folders.removeDuplicates();
    (void)QtConcurrent::run([folders] {
      for (const auto &folder : folders) Recording::recoverParts(folder);
    });
  }
  if (!file.isEmpty())
    studio.open(QUrl::fromLocalFile(file));
  else if (command == "clipboard")
    studio.openClipboard();
  if (captureStartup)
    QTimer::singleShot(0, &studio, [&] {
      if (command == "record")
        studio.captureVideo();
      else if (command == "scroll")
        studio.captureScroll();
      else if (command == "repeat") {
        studio.setChooserOverride(chooserOverride);
        studio.repeatLastArea();
      } else {
        mark("capture requested");
        studio.setChooserOverride(chooserOverride);
        if (delaySeconds > 0)
          studio.delayCapture(delaySeconds);
        else
          studio.capture(command != "screen");
      }
    });
  const int result = app.exec();
  clearSelections();
  delete recordSetup;
  delete recordControl;
  delete scrollControl;
  delete captureCountdown;
  return result;
}
