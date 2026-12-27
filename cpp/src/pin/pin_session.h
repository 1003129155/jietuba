#pragma once
#include "pin/pin_state.h"
#include <QImage>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QThreadPool>
#include <QTimer>
#include <memory>
#include <optional>

namespace jietuba {
class AnimationFile;
class PinWindow;
class ToolSettingsManager;

// Keeps the open pins in a folder while "Restore Pins on Start" is on, and opens them again at the next
// start. The files are current at any moment, since another start of the program ends this process without
// asking: a pin is written shortly after it opens and after each change, and its files go once it is closed.
// A pin closed because the program ends keeps them.
class PinSession : public QObject {
    Q_OBJECT
public:
    struct Delays {
        // A pin closed again within this leaves nothing on the disk.
        int first = 1500;
        // From a change to writing it, with whatever else changed meanwhile.
        int change = 1000;
        // From closing a pin to removing its files; the program ending comes before this.
        int closed = 300;
        // From a write that failed to trying again, unless a change comes first.
        int retry = 60000;
    };
    explicit PinSession(ToolSettingsManager *config, QObject *parent = nullptr);
    PinSession(ToolSettingsManager *config, const QString &folder, Delays delays, QObject *parent = nullptr);
    ~PinSession() override;
    static QString default_folder();
    // At start-up, once: opens the pins of the last run and follows the pins from here on. With the switch
    // off, files left from when it was on are removed.
    void start();
    // Follows the switch after settings were saved.
    void apply_setting();
    // The program is ending: writes what is not written yet and waits for it.
    void finish();
    // Pins of the last run still to be opened.
    bool restoring() const { return restoring_; }
    bool following() const { return following_; }
signals:
    void restored(int count);

private:
    class Tracked;
    struct Loaded;
    struct Save {
        QString id;
        PinState state;
        // What goes into the media file, once.
        QImage image;
        std::shared_ptr<const AnimationFile> animation;
    };
    struct Closed {
        QString id;
        // What was not written yet when it closed.
        std::optional<Save> unsaved;
    };
    void follow();
    void stop_following();
    void track(PinWindow *pin, const QString &id, qint64 raised);
    void on_closing(Tracked *tracked);
    static Save read(const Tracked &tracked);
    void write(Save save);
    // A pin's files have been written, or could not be.
    void written(const QString &id, bool ok);
    void remove_closed();
    void restore();
    void load(const QString &id, PinState state);
    void arrive(std::shared_ptr<Loaded> loaded);
    void open_next();
    void open(Loaded &loaded);

    ToolSettingsManager *config_;
    QString folder_;
    Delays delays_;
    // One thread, so the files change in the order asked for.
    QThreadPool files_;
    QThreadPool loaders_;
    QList<Tracked *> tracked_;
    QList<Closed> closed_;
    QTimer closed_timer_;
    bool following_ = false;
    bool restoring_ = false;
    bool finished_ = false;
    // Told in the log once, until a write succeeds again.
    bool write_failed_ = false;
    // The pin being opened is not a new one.
    bool opening_ = false;
    // Of the last run's pins, those not opened yet, and of these the ones loaded.
    int waiting_ = 0;
    QList<std::shared_ptr<Loaded>> ready_;
    struct Opened {
        QPointer<PinWindow> pin;
        qint64 raised;
    };
    QList<Opened> opened_;
};
}
