#include "ocr/ppocr_models.h"
#include "core/constants.h"
#include "core/i18n.h"
#include "core/logger.h"
#include "core/native.h"
#include "ocr/ocr_manager.h"
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QTemporaryFile>
#include <QElapsedTimer>
#include <QPointer>
#include <algorithm>
#include <limits>
#include <memory>
#include <stdexcept>

namespace jietuba {
namespace {
QByteArray native_path(const QString &path) { return QDir::toNativeSeparators(path).toUtf8(); }

// Takes a string returned by the jb_ppocr_models_* functions.
QJsonDocument take_json(char *text) {
    if (!text) return {};
    const auto document = QJsonDocument::fromJson(QByteArray(text));
    jb_ppocr_text_free(text);
    return document;
}

QString tr_models(const char *text) { return QCoreApplication::translate("ModelUpdaterProcess", text); }

// The catalog's name for this build's ONNX Runtime.
constexpr const char *ARCH =
#if !defined(Q_OS_WIN)
    "macos-arm64";
#elif defined(_M_ARM64)
    "arm64";
#else
    "x64";
#endif

QJsonArray discover(const QString &root) { return take_json(jb_ppocr_models_discover(native_path(root).constData())).array(); }

std::optional<QJsonObject> resolve_in(const QString &root, const QString &model_id) {
    const auto document = take_json(jb_ppocr_models_resolve(native_path(root).constData(), model_id.toUtf8().constData()));
    if (!document.isObject()) return std::nullopt;
    return document.object();
}

bool formula_in(const QString &root) { return !root.isEmpty() && jb_ppocr_formula_installed(native_path(root).constData()); }

QString formula_id() { return ppocr_models::catalog().value("formula").toObject().value("id").toString(); }
}

namespace ppocr_models {
namespace {
QString &test_root() {
    static QString root;
    return root;
}

QString &test_bundled_root() {
    static QString root;
    return root;
}
}

QString models_root() {
    if (!test_root().isEmpty()) return test_root();
#ifdef Q_OS_WIN
    return QDir(QCoreApplication::applicationDirPath()).filePath("models");
#else
    return QDir(get_app_data_dir()).filePath("models");
#endif
}

void set_models_root_for_test(const QString &root) { test_root() = root; }

QString bundled_models_root() {
    if (!test_bundled_root().isEmpty()) return test_bundled_root();
#ifdef Q_OS_WIN
    return {};
#else
    return QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../Resources/models");
#endif
}

void set_bundled_models_root_for_test(const QString &root) { test_bundled_root() = root; }

QString fallback_runtime_path() {
#ifdef Q_OS_WIN
    return QDir(get_app_data_dir()).filePath(QString("runtime/%1/onnxruntime.dll").arg(ARCH));
#else
    return QDir::cleanPath(QCoreApplication::applicationDirPath() + "/../Frameworks/" + RUNTIME_FILE);
#endif
}

QString choose_runtime(const QString &own, const QString &shipped, bool shipped_only, const std::function<bool(const QString &)> &usable) {
    const auto fits = [&](const QString &path) { return QFileInfo::exists(path) && (usable ? usable(path) : ppocr_runtime_supported(path)); };
    if (shipped_only && QFileInfo::exists(shipped)) return fits(shipped) ? shipped : QString();
    if (fits(own)) return own;
    return fits(shipped) ? shipped : QString();
}

QString supported_runtime_path() {
    return choose_runtime(QDir(models_root()).filePath(RUNTIME_FILE), fallback_runtime_path(), ON_MAC);
}

QString runtime_path() {
    const QString path = supported_runtime_path();
    if (!path.isEmpty()) return path;
    // Loaded even when unusable, so that the user's folder is never read in its place.
    return runtime_downloadable() ? QDir(models_root()).filePath(RUNTIME_FILE) : fallback_runtime_path();
}

bool runtime_downloadable() { return !ON_MAC || !QFileInfo::exists(fallback_runtime_path()); }

QJsonObject catalog() { return take_json(jb_ppocr_models_catalog()).object(); }

QString formula_dir() {
    static const QString id = formula_id();
    return QDir(formula_bundled() ? bundled_models_root() : models_root()).filePath(id);
}

bool formula_installed() { return formula_in(models_root()) || formula_in(bundled_models_root()); }

bool formula_bundled() { return !formula_in(models_root()) && formula_in(bundled_models_root()); }

std::optional<QJsonObject> catalog_entry(const QString &catalog_id) {
    const auto entries = catalog();
    const auto formula = entries.value("formula").toObject();
    if (formula.value("id").toString() == catalog_id) return formula;
    for (const auto &value : entries.value("models").toArray())
        if (value.toObject().value("id").toString() == catalog_id) return value.toObject();
    return std::nullopt;
}

std::optional<QJsonObject> runtime_entry() {
    for (const auto &value : catalog().value("runtimes").toArray())
        if (value.toObject().value("arch").toString() == ARCH) return value.toObject();
    return std::nullopt;
}

QJsonArray installed(const QString &root, const QString &bundled) {
    const QJsonArray own = discover(root);
    if (bundled.isEmpty()) return own;
    const auto key = [](const QJsonValue &model) { return model.toObject().value("id").toString().toLower(); };
    QVector<QJsonValue> models(own.begin(), own.end());
    for (const auto &value : discover(bundled)) {
        if (std::any_of(models.begin(), models.end(), [&](const QJsonValue &model) { return key(model) == key(value); })) continue;
        QJsonObject model = value.toObject();
        model.insert("bundled", true);
        models.append(model);
    }
    // The default model's empty id sorts first, the others by name as within one folder.
    std::stable_sort(models.begin(), models.end(), [&](const QJsonValue &a, const QJsonValue &b) { return key(a) < key(b); });
    QJsonArray result;
    for (const auto &model : models) result.append(model);
    return result;
}

std::optional<QJsonObject> resolve(const QString &model_id) {
    if (auto own = resolve_in(models_root(), model_id)) return own;
    if (bundled_models_root().isEmpty()) return std::nullopt;
    auto model = resolve_in(bundled_models_root(), model_id);
    if (model) model->insert("bundled", true);
    return model;
}

std::optional<QJsonObject> auto_choice() {
    if (bundled_models_root().isEmpty()) {
        const auto document = take_json(jb_ppocr_models_auto_choice(native_path(models_root()).constData()));
        if (!document.isObject()) return std::nullopt;
        return document.object();
    }
    // As the core chooses within one folder: the lowest catalog priority, models added by hand last.
    std::optional<QJsonObject> best;
    qint64 best_priority = 0;
    for (const auto &value : installed()) {
        const QJsonObject model = value.toObject();
        const auto entry = catalog_entry(model.value("catalog_id").toString());
        const qint64 priority = entry && entry->contains("priority") ? entry->value("priority").toInteger() : std::numeric_limits<qint64>::max();
        if (best && priority >= best_priority) continue;
        best = model;
        best_priority = priority;
    }
    return best;
}

QJsonObject import_model(const QString &name, const QString &det, const QString &rec, const QString &dict) {
    char error[1024] = {};
    const QByteArray dict_path = native_path(dict);
    char *text = jb_ppocr_models_import(native_path(models_root()).constData(), name.toUtf8().constData(), native_path(det).constData(), native_path(rec).constData(),
                                        dict.isEmpty() ? nullptr : dict_path.constData(), error, sizeof error);
    if (!text) throw std::runtime_error(error);
    return take_json(text).object();
}

void remove(const QString &model_id) {
    const auto model = resolve(model_id);
    if ((model && model->value("bundled").toBool()) || (!model && model_id == formula_id() && formula_bundled()))
        throw std::runtime_error("程序自带的模型不能删除");
    char error[1024] = {};
    if (!jb_ppocr_models_remove(native_path(models_root()).constData(), model_id.toUtf8().constData(), error, sizeof error)) throw std::runtime_error(error);
}

void clean_staging() {
    if (QDir(models_root()).exists()) jb_ppocr_models_clean_staging(native_path(models_root()).constData());
}
}

QString ModelUpdaterProcess::error_text(const QJsonObject &payload) const {
    const QString code = payload.value("code").toString();
    log_warning(T("模型下载报错 {code}: {message}", {{"code", payload.value("code").toVariant().toString()}, {"message", payload.value("message").toVariant().toString()}}), "OCR");
    if (code == "network" || code == "source")
        return runtime ? tr_models("Could not download ONNX Runtime. Check your network connection and try again.")
                       : tr_models("Could not download the model. Check your network connection and try again.");
    if (code == "hash" || code == "size")
        return runtime ? tr_models("The downloaded ONNX Runtime file is damaged. Try again.") : tr_models("The downloaded model file is damaged. Try again.");
    if (code == "permission") return tr_models("No permission to write to the models folder.");
    if (code == "cancelled" || code == "timeout") return tr_models("The download was cancelled.");
    QString text = runtime ? tr_models("The ONNX Runtime download stopped with an error (%1).") : tr_models("The model download stopped with an error (%1).");
    return text.replace("%1", code.isEmpty() ? QStringLiteral("unknown") : code);
}

ModelDownload::ModelDownload(QObject *parent) : QObject(parent) { set_runner(new ModelUpdaterProcess(this)); }

ModelDownload::~ModelDownload() { remove_request(); }

void ModelDownload::set_runner(UpdaterProcess *runner) {
    if (runner_ && runner_->parent() == this) runner_->deleteLater();
    runner_ = runner;
    connect(runner_, &UpdaterProcess::event_received, this, &ModelDownload::on_event);
    connect(runner_, &UpdaterProcess::failed, this, &ModelDownload::on_failed);
    connect(runner_, &UpdaterProcess::finished, this, &ModelDownload::on_finished);
}

bool ModelDownload::busy() const { return runner_->busy(); }

bool ModelDownload::start(const QString &catalog_id) {
    if (busy()) return false;
    QJsonArray files;
    if (catalog_id == RUNTIME) {
        const auto runtime = ppocr_models::runtime_entry();
        if (!runtime) return false;
        files.append(runtime->value("file"));
    } else {
        const auto entry = ppocr_models::catalog_entry(catalog_id);
        if (!entry) return false;
        files = entry->value("files").toArray();
    }
    QTemporaryFile request(QDir(QDir::tempPath()).filePath("jietuba-model-XXXXXX.json"));
    if (!request.open()) return false;
    const QByteArray data = QJsonDocument(QJsonObject{{"staging", catalog_id}, {"files", files}}).toJson(QJsonDocument::Compact);
    if (request.write(data) != data.size() || !request.flush()) return false;
    request.setAutoRemove(false);
    request.close();
    request_ = request.fileName();
    catalog_id_ = catalog_id;
    error_.clear();
    if (auto *process = qobject_cast<ModelUpdaterProcess *>(runner_)) process->runtime = catalog_id == RUNTIME;
    const QString install_exe = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
    if (!runner_->start("download-model", {"--install-exe", install_exe, "--model-file", QDir::toNativeSeparators(request_)}, 3600000)) {
        remove_request();
        return false;
    }
    return true;
}

void ModelDownload::cancel() { runner_->cancel(); }

void ModelDownload::shutdown() {
    runner_->shutdown();
    remove_request();
}

void ModelDownload::on_event(const QString &event, const QString &, const QJsonObject &data) {
    if (event == "progress") {
        emit progress(data.value("received").toVariant().toLongLong(), data.value("total").toVariant().toLongLong());
    } else if (event == "downloaded") {
        char error[1024] = {};
        const QByteArray root = native_path(ppocr_models::models_root());
        if (catalog_id_ == RUNTIME) {
            if (!jb_ppocr_models_finish_runtime_download(root.constData(), error, sizeof error)) return on_failed(QString::fromUtf8(error));
            emit finished(QJsonObject{{"id", RUNTIME}});
            return;
        }
        char *text = jb_ppocr_models_finish_download(root.constData(), catalog_id_.toUtf8().constData(), error, sizeof error);
        if (!text) return on_failed(QString::fromUtf8(error));
        emit finished(take_json(text).object());
    }
}

void ModelDownload::on_failed(const QString &reason) {
    if (!error_.isEmpty()) return;
    error_ = reason;
    emit failed(reason);
}

void ModelDownload::on_finished() {
    remove_request();
    emit stopped();
}

void ModelDownload::remove_request() {
    if (request_.isEmpty()) return;
    QFile::remove(request_);
    request_.clear();
}

ModelDownloads::ModelDownloads(QObject *parent) : QObject(parent), download_(new ModelDownload(this)) {
    auto timer = std::make_shared<QElapsedTimer>();
    timer->start();
    clock_ = [timer] { return timer->nsecsElapsed() / 1e9; };
    connect(download_, &ModelDownload::progress, this, &ModelDownloads::on_progress);
    connect(download_, &ModelDownload::finished, this, &ModelDownloads::on_downloaded);
    connect(download_, &ModelDownload::failed, this, &ModelDownloads::on_failed);
    connect(download_, &ModelDownload::stopped, this, &ModelDownloads::on_stopped);
}

bool ModelDownloads::start(const QString &catalog_id) {
    if (busy() || shutting_down_) return false;
    const auto entry = catalog_id == ModelDownload::RUNTIME ? ppocr_models::runtime_entry() : ppocr_models::catalog_entry(catalog_id);
    if (!entry) return false;
    name_ = catalog_id == ModelDownload::RUNTIME ? "ONNX Runtime" : entry->value("name").toString();
    error_.clear();
    ready_ = runtime_next_ = cancelled_ = false;
    start_failed_ = false;
    last_progress_.reset();
    samples_.clear();
    const bool started = download_->start(catalog_id);
    start_failed_ = !started;
    emit changed();
    return started;
}

void ModelDownloads::cancel() {
    cancelled_ = true;
    runtime_next_ = false;
    download_->cancel();
}

void ModelDownloads::shutdown() {
    shutting_down_ = true;
    runtime_next_ = false;
    download_->shutdown();
}

void ModelDownloads::on_progress(qint64 received, qint64 total) {
    if (total <= 0) return;
    const double now = clock_();
    if (!samples_.empty() && received < samples_.back().second) samples_.clear();
    samples_.emplace_back(now, received);
    while (samples_.size() > 2 && now - samples_.front().first > 3.0) samples_.pop_front();
    const auto [start, start_received] = samples_.front();
    std::optional<double> speed;
    if (now - start >= 0.5) speed = (received - start_received) / (now - start);
    last_progress_ = Progress{received, total, speed};
    emit progress();
}

void ModelDownloads::on_downloaded(const QJsonObject &) {
    ready_ = true;
    runtime_next_ = !cancelled_ && error_.isEmpty() && download_->catalog_id() != ModelDownload::RUNTIME && ppocr_models::runtime_entry() && ppocr_models::runtime_downloadable() &&
                    ppocr_models::supported_runtime_path().isEmpty();
    emit changed();
    emit models_changed();
}

void ModelDownloads::on_failed(const QString &reason) {
    error_ = reason;
    runtime_next_ = false;
    emit changed();
}

void ModelDownloads::on_stopped() {
    last_progress_.reset();
    const bool runtime_next = std::exchange(runtime_next_, false);
    if (runtime_next && !shutting_down_) start(ModelDownload::RUNTIME);
    else emit changed();
}

ModelDownloads *model_downloads() {
    static QPointer<ModelDownloads> downloads;
    if (!downloads) {
        downloads = new ModelDownloads(QCoreApplication::instance());
        QObject::connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, downloads, &ModelDownloads::shutdown);
    }
    return downloads;
}
}
