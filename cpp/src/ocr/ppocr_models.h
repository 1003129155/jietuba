#pragma once
#include "core/updater_process.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <optional>
#include <deque>
#include <functional>
#include <utility>

namespace jietuba {
// PP-OCR models in models/ next to the executable, the built-in download catalog, importing
// and removal. The rules live in ppocr_rust::models (shared with the reference); this side
// finds the folder and converts JSON. Downloads go through the updater helper.
namespace ppocr_models {
QString models_root();
// Tests point models/ at a temporary folder; empty restores the default.
void set_models_root_for_test(const QString &root);
// Where the full package puts its embedded ONNX Runtime when models/ cannot be written:
// %LOCALAPPDATA%/Jietuba/runtime/<arch>/onnxruntime.dll.
QString fallback_runtime_path();
// 返回已经通过版本检查的路径；两个位置都不可用时返回空串。
QString supported_runtime_path();
// The ONNX Runtime this build loads: models/onnxruntime.dll, or the fallback copy when only that one
// is usable. Downloads still go to models/, so with neither usable this is the models/ path.
QString runtime_path();
QJsonObject catalog();
QString formula_dir();
bool formula_installed();
std::optional<QJsonObject> catalog_entry(const QString &catalog_id);
// The catalog's ONNX Runtime for this architecture; nullopt when the catalog has none.
std::optional<QJsonObject> runtime_entry();
// Installed models, the default one (empty id) first.
QJsonArray installed(const QString &root = models_root());
// An installed model by id; nullopt when it is not installed.
std::optional<QJsonObject> resolve(const QString &model_id);
// The installed model Auto uses: by catalog priority, models added by hand last; nullopt when
// none is installed.
std::optional<QJsonObject> auto_choice();
// Copies and validates user-chosen files; throws std::runtime_error, leaving nothing behind.
QJsonObject import_model(const QString &name, const QString &det, const QString &rec, const QString &dict = {});
// Throws std::runtime_error; the default model (empty id) removes its two files from models/.
void remove(const QString &model_id);
void clean_staging();
}

class ModelUpdaterProcess : public UpdaterProcess {
    Q_OBJECT
public:
    using UpdaterProcess::UpdaterProcess;
    // True while the run downloads the ONNX Runtime instead of a model, so errors name it.
    bool runtime = false;
    QString error_text(const QJsonObject &payload) const override;
};

// Downloads one catalog model, or the catalog's ONNX Runtime (catalog id "runtime").
// progress reports bytes over all files; stopped follows every run, finished or not.
class ModelDownload : public QObject {
    Q_OBJECT
public:
    static inline const QString RUNTIME = "runtime";
    explicit ModelDownload(QObject *parent = nullptr);
    ~ModelDownload() override;
    bool busy() const;
    QString catalog_id() const { return catalog_id_; }
    bool start(const QString &catalog_id);
    void cancel();
    void shutdown();
    // Tests replace the helper process.
    void set_runner(UpdaterProcess *runner);
signals:
    void progress(qint64 received, qint64 total);
    void finished(const QJsonObject &model);
    void failed(const QString &reason);
    void stopped();
private:
    void on_event(const QString &event, const QString &transaction, const QJsonObject &data);
    void on_failed(const QString &reason);
    void on_finished();
    void remove_request();
    UpdaterProcess *runner_ = nullptr;
    QString request_;
    QString catalog_id_;
    QString error_;
};

class ModelDownloads : public QObject {
    Q_OBJECT
public:
    explicit ModelDownloads(QObject *parent = nullptr);
    ModelDownload *download() const { return download_; }
    bool busy() const { return download_->busy(); }
    QString catalog_id() const { return busy() ? download_->catalog_id() : QString(); }
    QString name() const { return name_; }
    QString error() const { return error_; }
    bool ready() const { return ready_; }
    bool start_failed() const { return start_failed_; }
    void notify_removed() {
        ready_ = false;
        emit models_changed();
    }
    struct Progress {
        qint64 received, total;
        std::optional<double> speed;
    };
    std::optional<Progress> last_progress() const { return last_progress_; }
    bool start(const QString &catalog_id);
    void cancel();
    void shutdown();
    void set_clock_for_test(std::function<double()> clock) { clock_ = std::move(clock); }
signals:
    void changed();
    void progress();
    void models_changed();
private:
    void on_progress(qint64 received, qint64 total);
    void on_downloaded(const QJsonObject &model);
    void on_failed(const QString &reason);
    void on_stopped();
    ModelDownload *download_;
    QString name_, error_;
    bool ready_ = false;
    bool start_failed_ = false;
    bool runtime_next_ = false;
    bool shutting_down_ = false;
    bool cancelled_ = false;
    std::optional<Progress> last_progress_;
    std::deque<std::pair<double, qint64>> samples_;
    std::function<double()> clock_;
};

// Owned by the application, independent of settings and model manager windows.
ModelDownloads *model_downloads();
}
