#pragma once
#include <QObject>
#include <QString>
#include <memory>

// Mutes or unmutes only the recorder process's own PulseAudio/PipeWire capture
// streams (`source-output`s), leaving system speakers, microphones, and other
// apps completely untouched. Channel 0 = microphone, channel 1 = computer sound.
class RecordingMuteBackend : public QObject {
  Q_OBJECT
public:
  using QObject::QObject;
  virtual void open(qint64 pid, const QString &micSource,
                    const QString &soundSource, quint64 generation) = 0;
  virtual void setMuted(int channel, bool muted, quint64 generation) = 0;
  virtual void close() = 0;
signals:
  void failed(int channel, quint64 generation, bool attemptedMuted);
};

std::unique_ptr<RecordingMuteBackend> pulseRecordingMuteBackend();
