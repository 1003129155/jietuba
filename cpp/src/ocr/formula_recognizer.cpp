#include "ocr/formula_recognizer.h"
#include "core/logger.h"
#include "core/native.h"
#include "core/platform_utils.h"
#include "ocr/ppocr_models.h"
#include <QCoreApplication>
#include <QPointer>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace jietuba {
namespace {
constexpr int MaxSide = 2048;
QPointer<FormulaRecognizer> instance;

FormulaRecognizer::Engine open_formula() {
    char error[1024]{};
    const auto runtime = ppocr_models::supported_runtime_path();
    if (runtime.isEmpty()) {
        log_error(T("公式模型加载失败: {e}", {{"e", "ONNX Runtime"}}), "OCR");
        return {};
    }
    if (!jb_ppocr_init_runtime(runtime.toUtf8(), error, sizeof(error))) {
        log_error(T("公式模型加载失败: {e}", {{"e", QString::fromUtf8(error)}}), "OCR");
        return {};
    }
    std::shared_ptr<void> model(jb_formula_open(ppocr_models::formula_dir().toUtf8(), error, sizeof(error)), [](void *handle) {
        if (!handle) return;
        jb_formula_close(handle);
#ifdef Q_OS_WIN
        // 模型卸载后，默认堆可能保留数十 MiB 空闲页。仅在工作线程释放会话时归还。
        HEAP_OPTIMIZE_RESOURCES_INFORMATION info{HEAP_OPTIMIZE_RESOURCES_CURRENT_VERSION, 0};
        HeapSetInformation(GetProcessHeap(), HeapOptimizeResources, &info, sizeof(info));
#endif
    });
    if (!model) {
        log_error(T("公式模型加载失败: {e}", {{"e", QString::fromUtf8(error)}}), "OCR");
        return {};
    }
    return [model](const QImage &image, const std::atomic_bool &cancelled) -> QString {
        QImage rgb = image;
        if (rgb.width() > MaxSide || rgb.height() > MaxSide)
            rgb = rgb.scaled(MaxSide, MaxSide, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        rgb = rgb.convertToFormat(QImage::Format_RGB888);
        if (rgb.bytesPerLine() != ((rgb.width() * 3 + 3) & ~3)) rgb = rgb.copy();
        QByteArray reply(65536, Qt::Uninitialized);
        char detail[1024]{};
        const auto stop = [](const void *p) { return static_cast<const std::atomic_bool *>(p)->load(); };
        if (rgb.isNull() || !jb_formula_recognize(model.get(), rgb.constBits(), rgb.width(), rgb.height(), int(rgb.bytesPerLine()),
                                                  stop, &cancelled, reply.data(), reply.size(), detail, sizeof(detail))) {
            if (!cancelled.load()) log_warning(T("公式识别失败: {e}", {{"e", QString::fromUtf8(detail)}}), "OCR");
            return {};
        }
        return QString::fromUtf8(reply.constData());
    };
}
}

FormulaRecognizer::FormulaRecognizer(QObject *parent, int idle_ms, int timeout_ms, Open open)
    : QObject(parent), open_(open ? std::move(open) : Open(open_formula)) {
    // 专属单线程复用推理会话。空闲退出时 Qt 一并销毁该线程的本地模型。
    pool_.setObjectName("JietubaFormula");
    pool_.setMaxThreadCount(1);
    pool_.setExpiryTimeout(idle_ms);
    timeout_.setSingleShot(true);
    timeout_.setInterval(timeout_ms);
    connect(&timeout_, &QTimer::timeout, this, [this] {
        failure_ = Failure::Recognition;
        abort(true);
    });
    connect(model_downloads(), &ModelDownloads::models_changed, this, [this] {
        if ((busy() || !cached_.expired()) && !ppocr_models::formula_installed()) {
            failure_ = Failure::Model;
            abort(true);
        }
    });
    connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit, this, &FormulaRecognizer::shutdown);
}

FormulaRecognizer::~FormulaRecognizer() { shutdown(); }

void FormulaRecognizer::shutdown() {
    timeout_.stop();
    done_ = {};
    if (cancelled_) cancelled_->store(true);
    pool_.clear();
    pool_.waitForDone();
}

void FormulaRecognizer::cancel() {
    if (busy()) abort(false);
}

void FormulaRecognizer::abort(bool report) {
    timeout_.stop();
    auto done = std::exchange(done_, {});
    cancelled_->store(true);
    pool_.clear(); // 新选区最多排在当前正在取消的一次推理之后。
    pool_.start([this] { engine_.localData().reset(); });
    cached_.reset();
    if (report && done) done({});
}

bool FormulaRecognizer::recognize(const QImage &image, Result done) {
    if (busy() || image.isNull() || !done) return false;
    done_ = std::move(done);
    auto stop = cancelled_ = std::make_shared<std::atomic_bool>(false);
    timeout_.start();
    pool_.start([this, stop, image] {
        auto &engine = engine_.localData();
        QString latex;
        auto failure = Failure::Recognition;
        try {
            if (!engine && !stop->load()) {
                auto opened = open_();
                if (!opened) failure = Failure::Model;
                if (opened) engine.reset(new Engine(std::move(opened)), [this](Engine *session) {
                    delete session;
                    // 卸载也会重新触碰内存页。回到主线程复用收缩定时器，跳过已开始的新会话。
                    QMetaObject::invokeMethod(this, [this] {
                        if (!busy() && cached_.expired()) request_trim_working_set();
                    }, Qt::QueuedConnection);
                });
            }
            if (engine && !stop->load()) latex = (*engine)(image, *stop);
        } catch (const std::exception &e) {
            engine.reset();
            failure = Failure::Model;
            log_error(T("公式识别失败: {e}", {{"e", QString::fromUtf8(e.what())}}), "OCR");
        }
        QMetaObject::invokeMethod(this, [this, stop, latex, failure, cached = std::weak_ptr<Engine>(engine)] {
            if (stop != cancelled_) return; // 新选区已接管，丢弃旧回调。
            request_trim_working_set(); // 与文字 OCR 共用空闲收缩与抓屏忙时延期机制。
            if (stop->load()) return;
            cached_ = cached; // 弱引用随线程退出失效，移除模型时无需唤醒已退出的线程。
            timeout_.stop();
            failure_ = latex.isEmpty() ? failure : Failure::None;
            std::exchange(done_, {})(latex);
        }, Qt::QueuedConnection);
    });
    return true;
}

void set_formula_recognizer_for_test(FormulaRecognizer *service) { instance = service; }

FormulaRecognizer &formula_recognizer() {
    if (!instance) instance = new FormulaRecognizer(QCoreApplication::instance());
    return *instance;
}

// 普通截图和工作集检查不应为未使用的公式识别创建线程池。
bool formula_recognition_active() { return instance && instance->working(); }
}
