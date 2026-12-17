#pragma once
#include <QImage>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <functional>
#include <memory>

namespace jietuba {
class FormulaRecognizer : public QObject {
public:
    using Result = std::function<void(QString latex)>; // 失败时返回空串。
    using Engine = std::function<QString(const QImage &, const std::atomic_bool &)>;
    using Open = std::function<Engine()>;
    // 结果为空的原因：模型打不开或已移除；或这张图没认出公式，超时也算这一类。
    enum class Failure { None, Model, Recognition };
    explicit FormulaRecognizer(QObject *parent = nullptr, int timeout_ms = 30000, Open open = {});
    ~FormulaRecognizer() override;
    bool recognize(const QImage &image, Result done);
    bool busy() const { return bool(done_); }
    bool working() const { return busy() || pool_.activeThreadCount() > 0; }
    void cancel();
    // 最近一次回调时的结果；回调里读取。
    Failure failure() const { return failure_; }

private:
    void abort(bool report);
    void shutdown();
    QThreadPool pool_;
    QTimer timeout_;
    Open open_;
    Result done_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    Failure failure_ = Failure::None;
};

FormulaRecognizer &formula_recognizer();
bool formula_recognition_active();
void set_formula_recognizer_for_test(FormulaRecognizer *service);
}
