#include "recording-mute.hpp"
#include <QMetaObject>
#include <QThread>
#include <QTimer>
#include <array>
#include <pulse/pulseaudio.h>

namespace {
class PulseMuteWorker final : public QObject {
  Q_OBJECT
signals:
  void failed(int channel, quint64 generation, bool attemptedMuted);

public:
  pa_threaded_mainloop *loop = nullptr;
  pa_context *context = nullptr;
  quint64 generation = 0;
  QByteArray pidString;
  std::array<QString, 2> sourceNames{};
  std::array<uint32_t, 2> sourceIndices{PA_INVALID_INDEX, PA_INVALID_INDEX};
  std::array<bool, 2> desiredMuted{false, false};
  std::array<bool, 2> hasPendingToggle{false, false};
  std::array<bool, 2> appliedOnce{false, false};
  int pendingSourceLookups = 0;
  bool contextReady = false;
  QTimer connectTimeout;

  struct MuteReq {
    PulseMuteWorker *owner = nullptr;
    int channel = -1;
    quint64 generation = 0;
    bool muted = false;
  };
  struct SourceLookup {
    PulseMuteWorker *owner = nullptr;
    int channel = -1;
    quint64 generation = 0;
  };

  PulseMuteWorker() {
    connectTimeout.setSingleShot(true);
    connect(&connectTimeout, &QTimer::timeout, this, [this] {
      if (!loop || !context)
        return;
      pa_threaded_mainloop_lock(loop);
      const bool ready = contextReady;
      const quint64 gen = generation;
      std::array<bool, 2> pending = hasPendingToggle;
      std::array<bool, 2> desired = desiredMuted;
      pa_threaded_mainloop_unlock(loop);
      if (!ready) {
        for (int ch = 0; ch < 2; ++ch)
          if (pending[ch])
            emit failed(ch, gen, desired[ch]);
        shutdown();
      }
    });
  }

  void shutdown() {
    connectTimeout.stop();
    if (!loop)
      return;
    pa_threaded_mainloop_lock(loop);
    contextReady = false;
    pendingSourceLookups = 0;
    sourceIndices = {PA_INVALID_INDEX, PA_INVALID_INDEX};
    desiredMuted = {false, false};
    hasPendingToggle = {false, false};
    appliedOnce = {false, false};
    pidString.clear();
    if (context) {
      pa_context_set_subscribe_callback(context, nullptr, nullptr);
      pa_context_set_state_callback(context, nullptr, nullptr);
      pa_context_disconnect(context);
      pa_context_unref(context);
      context = nullptr;
    }
    pa_threaded_mainloop_unlock(loop);
    pa_threaded_mainloop_stop(loop);
    pa_threaded_mainloop_free(loop);
    loop = nullptr;
  }

  void open(qint64 pid, const QString &micSource, const QString &soundSource,
            quint64 nextGeneration) {
    shutdown();
    generation = nextGeneration;
    sourceNames = {micSource, soundSource};
    if (pid <= 0 || (micSource.isEmpty() && soundSource.isEmpty()))
      return;
    pidString = QByteArray::number(pid);
    loop = pa_threaded_mainloop_new();
    if (!loop)
      return;
    context = pa_context_new(pa_threaded_mainloop_get_api(loop),
                             "Omaframe recording audio mute");
    if (!context || pa_threaded_mainloop_start(loop) < 0) {
      if (context) {
        pa_context_unref(context);
        context = nullptr;
      }
      pa_threaded_mainloop_free(loop);
      loop = nullptr;
      return;
    }
    pa_threaded_mainloop_lock(loop);
    pa_context_set_state_callback(context, contextState, this);
    const int rc =
        pa_context_connect(context, nullptr, PA_CONTEXT_NOAUTOSPAWN, nullptr);
    pa_threaded_mainloop_unlock(loop);
    if (rc < 0)
      shutdown();
    else
      connectTimeout.start(3000);
  }

  void setMuted(int channel, bool muted, quint64 reqGeneration) {
    if (channel < 0 || channel > 1)
      return;
    if (!loop || !context) {
      if (reqGeneration == generation)
        emit failed(channel, reqGeneration, muted);
      return;
    }
    pa_threaded_mainloop_lock(loop);
    if (reqGeneration != generation) {
      pa_threaded_mainloop_unlock(loop);
      return;
    }
    desiredMuted[channel] = muted;
    hasPendingToggle[channel] = true;
    const bool ready = contextReady && pendingSourceLookups == 0;
    if (ready)
      scheduleApplyLocked();
    pa_threaded_mainloop_unlock(loop);
  }

private:
  // Called with `loop` locked.
  void scheduleApplyLocked() {
    if (!context || !contextReady)
      return;
    if (pa_operation *op = pa_context_get_source_output_info_list(
            context, sourceOutputList, this))
      pa_operation_unref(op);
  }

  // Called with `loop` locked.
  void applyToOutputLocked(const pa_source_output_info *info) {
    if (!info || !info->proplist || pidString.isEmpty())
      return;
    const char *ownerPid =
        pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_ID);
    if (!ownerPid || pidString != ownerPid)
      return;
    int channel = -1;
    if (sourceIndices[0] != PA_INVALID_INDEX && info->source == sourceIndices[0])
      channel = 0;
    else if (sourceIndices[1] != PA_INVALID_INDEX &&
             info->source == sourceIndices[1])
      channel = 1;
    else if (sourceNames[0].isEmpty() != sourceNames[1].isEmpty()) {
      // Single active audio source: any capture stream owned by GSR's PID is
      // that source even if PipeWire remapped a virtual source node index.
      channel = sourceNames[0].isEmpty() ? 1 : 0;
    }
    if (channel < 0)
      return;
    const bool want = desiredMuted[channel];
    // Always reconcile the stream against `want` (even when `want == false`),
    // so PipeWire/WirePlumber stream-restore cannot leave a new recording stuck
    // muted from a previous session.
    const bool alreadyMatches = (info->mute != 0) == want;
    appliedOnce[channel] = true;
    hasPendingToggle[channel] = false;
    if (alreadyMatches)
      return;
    auto *req = new MuteReq{this, channel, generation, want};
    pa_operation *op = pa_context_set_source_output_mute(
        context, info->index, want ? 1 : 0, muteComplete, req);
    if (!op) {
      delete req;
      emit failed(channel, generation, want);
    } else {
      pa_operation_unref(op);
    }
  }

  // Called with `loop` locked.
  void querySourcesLocked() {
    pendingSourceLookups = 0;
    for (int ch = 0; ch < 2; ++ch) {
      if (sourceNames[ch].isEmpty())
        continue;
      ++pendingSourceLookups;
      const QByteArray name = sourceNames[ch].toUtf8();
      auto *lookup = new SourceLookup{this, ch, generation};
      pa_operation *op = pa_context_get_source_info_by_name(
          context, name.constData(), sourceInfo, lookup);
      if (!op) {
        delete lookup;
        --pendingSourceLookups;
      } else {
        pa_operation_unref(op);
      }
    }
    if (pendingSourceLookups == 0)
      scheduleApplyLocked();
  }

  static void contextState(pa_context *ctx, void *userdata) {
    auto *self = static_cast<PulseMuteWorker *>(userdata);
    const auto state = pa_context_get_state(ctx);
    if (state == PA_CONTEXT_READY) {
      self->contextReady = true;
      const quint64 gen = self->generation;
      QMetaObject::invokeMethod(
          self,
          [self, gen] {
            if (self->generation == gen)
              self->connectTimeout.stop();
          },
          Qt::QueuedConnection);
      pa_context_set_subscribe_callback(ctx, subscribeEvent, self);
      if (pa_operation *op = pa_context_subscribe(
              ctx,
              pa_subscription_mask_t(PA_SUBSCRIPTION_MASK_SOURCE_OUTPUT |
                                     PA_SUBSCRIPTION_MASK_SOURCE),
              nullptr, nullptr))
        pa_operation_unref(op);
      self->querySourcesLocked();
    } else if (state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED) {
      const quint64 gen = self->generation;
      for (int ch = 0; ch < 2; ++ch) {
        if (self->hasPendingToggle[ch]) {
          self->hasPendingToggle[ch] = false;
          emit self->failed(ch, gen, self->desiredMuted[ch]);
        }
      }
      QMetaObject::invokeMethod(
          self,
          [self, gen] {
            if (self->generation == gen)
              self->shutdown();
          },
          Qt::QueuedConnection);
    }
  }

  static void sourceInfo(pa_context *, const pa_source_info *info, int eol,
                         void *userdata) {
    auto *lookup = static_cast<SourceLookup *>(userdata);
    auto *self = lookup->owner;
    if (eol) {
      if (lookup->generation == self->generation &&
          self->pendingSourceLookups > 0) {
        if (--self->pendingSourceLookups == 0)
          self->scheduleApplyLocked();
      }
      delete lookup;
      return;
    }
    if (info && lookup->generation == self->generation &&
        lookup->channel >= 0 && lookup->channel < 2)
      self->sourceIndices[lookup->channel] = info->index;
  }

  static void sourceOutputList(pa_context *,
                               const pa_source_output_info *info, int eol,
                               void *userdata) {
    if (eol || !info)
      return;
    static_cast<PulseMuteWorker *>(userdata)->applyToOutputLocked(info);
  }

  static void subscribeEvent(pa_context *ctx, pa_subscription_event_type_t t,
                             uint32_t idx, void *userdata) {
    auto *self = static_cast<PulseMuteWorker *>(userdata);
    const auto facility = t & PA_SUBSCRIPTION_EVENT_FACILITY_MASK;
    const auto opType = t & PA_SUBSCRIPTION_EVENT_TYPE_MASK;
    if (facility == PA_SUBSCRIPTION_EVENT_SOURCE &&
        (opType == PA_SUBSCRIPTION_EVENT_NEW ||
         opType == PA_SUBSCRIPTION_EVENT_CHANGE)) {
      self->querySourcesLocked();
      return;
    }
    if (facility == PA_SUBSCRIPTION_EVENT_SOURCE_OUTPUT &&
        (opType == PA_SUBSCRIPTION_EVENT_NEW ||
         opType == PA_SUBSCRIPTION_EVENT_CHANGE)) {
      if (pa_operation *op = pa_context_get_source_output_info(
              ctx, idx, sourceOutputList, self))
        pa_operation_unref(op);
    }
  }

  static void muteComplete(pa_context *, int success, void *userdata) {
    auto *req = static_cast<MuteReq *>(userdata);
    if (!success)
      emit req->owner->failed(req->channel, req->generation, req->muted);
    delete req;
  }
};

class PulseRecordingMuteBackend final : public RecordingMuteBackend {
  QThread *thread = new QThread;
  PulseMuteWorker *worker = new PulseMuteWorker;

public:
  PulseRecordingMuteBackend() {
    connect(worker, &PulseMuteWorker::failed, this,
            &RecordingMuteBackend::failed, Qt::QueuedConnection);
    worker->connectTimeout.setParent(worker);
    worker->moveToThread(thread);
    connect(thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
  }
  ~PulseRecordingMuteBackend() override {
    disconnect(this, nullptr, nullptr, nullptr);
    QMetaObject::invokeMethod(
        worker,
        [w = worker, t = thread] {
          w->shutdown();
          t->quit();
        },
        Qt::QueuedConnection);
  }
  void open(qint64 pid, const QString &micSource, const QString &soundSource,
            quint64 generation) override {
    QMetaObject::invokeMethod(
        worker,
        [w = worker, pid, micSource, soundSource, generation] {
          w->open(pid, micSource, soundSource, generation);
        },
        Qt::QueuedConnection);
  }
  void setMuted(int channel, bool muted, quint64 generation) override {
    QMetaObject::invokeMethod(
        worker,
        [w = worker, channel, muted, generation] {
          w->setMuted(channel, muted, generation);
        },
        Qt::QueuedConnection);
  }
  void close() override {
    QMetaObject::invokeMethod(worker, [w = worker] { w->shutdown(); },
                              Qt::QueuedConnection);
  }
};
} // namespace

std::unique_ptr<RecordingMuteBackend> pulseRecordingMuteBackend() {
  return std::make_unique<PulseRecordingMuteBackend>();
}

#include "recording-mute.moc"
