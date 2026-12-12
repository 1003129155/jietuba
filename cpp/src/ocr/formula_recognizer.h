#pragma once
#include <QImage>
#include <QThreadPool>
#include <QThreadStorage>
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
    explicit FormulaRecognizer(QObject *parent = nullptr, int idle_ms = 30000, int timeout_ms = 30000, Open open = {});
    ~FormulaRecognizer() override;
    bool recognize(const QImage &image, Result done);
    bool busy() const { return bool(done_); }
    bool working() const { return busy() || pool_.activeThreadCount() > 0; }
    void cancel();

private:
    void abort(bool report);
    void shutdown();
    QThreadStorage<std::shared_ptr<Engine>> engine_;
    QThreadPool pool_;
    QTimer timeout_;
    Open open_;
    Result done_;
    std::shared_ptr<std::atomic_bool> cancelled_;
    std::weak_ptr<Engine> cached_;
};

FormulaRecognizer &formula_recognizer();
bool formula_recognition_active();
void set_formula_recognizer_for_test(FormulaRecognizer *service);
}
