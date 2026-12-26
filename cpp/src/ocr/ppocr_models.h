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
// PP-OCR models in models/, the built-in download catalog, importing and removal. The rules of
// one folder live in ppocr_rust::models (shared with the reference); this side finds the folders
// and converts JSON. Downloads go through the updater helper.
// On Windows models/ is next to the executable. A macOS app bundle cannot be written, so there
// models/ is in the app data folder and the bundle may ship a second, read-only one: both are
// listed, the writable one wins, and only it is ever changed.
namespace ppocr_models {
// ONNX Runtime's file name in models/.
#ifdef Q_OS_WIN
constexpr const char *RUNTIME_FILE = "onnxruntime.dll";
#else
constexpr const char *RUNTIME_FILE = "libonnxruntime.dylib";
#endif
// The models/ folder that downloads, imports and removals change.
QString models_root();
// Tests point models/ at a temporary folder; empty restores the default.
void set_models_root_for_test(const QString &root);
// The models/ folder shipped inside the program; empty where there is none apart from models_root().
QString bundled_models_root();
// Tests stand in for the shipped folder; empty restores the default.
void set_bundled_models_root_for_test(const QString &root);
// The second place ONNX Runtime is looked for. Windows: where the full package puts its embedded
// DLL when models/ cannot be written, %LOCALAPPDATA%/Jietuba/runtime/<arch>/onnxruntime.dll.
// macOS: the library shipped in the bundle's Frameworks folder.
QString fallback_runtime_path();
// Which of the two libraries to load, empty when neither will do. With shipped_only, a file at
// shipped rules own out, usable or not. usable defaults to the version check.
QString choose_runtime(const QString &own, const QString &shipped, bool shipped_only,
                       const std::function<bool(const QString &)> &usable = {});
// 返回已经通过版本检查的路径；没有可用的时返回空串。
// macOS 上程序包自带运行库时只认它：用户目录任何程序都能写，载入的库会继承本程序的系统授权。
QString supported_runtime_path();
// The path to load or to report missing; the models/ one while nothing is usable.
QString runtime_path();
// False where a downloaded runtime would never be loaded.
bool runtime_downloadable();
QJsonObject catalog();
// The formula model's folder: the installed one, else where a download puts it.
QString formula_dir();
bool formula_installed();
// Only the shipped folder has the formula model, so it cannot be removed.
bool formula_bundled();
std::optional<QJsonObject> catalog_entry(const QString &catalog_id);
// The catalog's ONNX Runtime for this architecture; nullopt when the catalog has none.
std::optional<QJsonObject> runtime_entry();
// Installed models, the default one (empty id) first. A shipped one carries "bundled": true.
QJsonArray installed(const QString &root = models_root(), const QString &bundled = bundled_models_root());
// An installed model by id; nullopt when it is not installed.
std::optional<QJsonObject> resolve(const QString &model_id);
// The installed model Auto uses: by catalog priority, models added by hand last; nullopt when
// none is installed.
std::optional<QJsonObject> auto_choice();
// Copies and validates user-chosen files; throws std::runtime_error, leaving nothing behind.
QJsonObject import_model(const QString &name, const QString &det, const QString &rec, const QString &dict = {});
// Throws std::runtime_error; the default model (empty id) removes its two files from models/.
// A shipped model cannot be removed.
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
