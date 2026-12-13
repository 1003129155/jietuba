#include "ocr/formula_recognizer.h"
#include "ocr/ppocr_models.h"
#include "core/platform_utils.h"
#include <QSemaphore>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

using namespace jietuba;

namespace {
struct Counts {
    std::atomic_int opened{}, closed{}, calls{}, cancelled{};
    std::atomic_bool ran_on_gui{};
    QSemaphore entered;
};

FormulaRecognizer::Open fake(Counts &c) {
    return [&c]() -> FormulaRecognizer::Engine {
        ++c.opened;
        // 最后一个持有者析构时计数，验证真正释放了会话。
        auto handle = std::shared_ptr<Counts>(&c, [](Counts *counts) { ++counts->closed; });
        return [handle](const QImage &image, const std::atomic_bool &cancelled) -> QString {
            ++handle->calls;
            if (QThread::isMainThread()) handle->ran_on_gui = true;
            if (image.pixelColor(0, 0) == Qt::red) {
                handle->entered.release();
                while (!cancelled.load()) QThread::msleep(2);
                ++handle->cancelled;
                return "stale";
            }
            return QStringLiteral("e^{i\\pi} + 1 = 0");
        };
    };
}

QImage frame(Qt::GlobalColor color = Qt::white) {
    QImage image(3, 2, QImage::Format_ARGB32);
    image.fill(color);
    return image;
}
}

class FormulaTests : public QObject {
    Q_OBJECT
private slots:
    void reuse_unload_and_reopen() {
        Counts counts;
        FormulaRecognizer service(nullptr, 400, 5000, fake(counts));
        QStringList replies;
        auto receive = [&](QString text) {
            QVERIFY(QThread::isMainThread());
            replies << text;
        };
        QVERIFY(!service.recognize({}, receive));
        QCOMPARE(counts.opened.load(), 0);
        QVERIFY(service.recognize(frame(), receive));
        QVERIFY(!service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 1);
        QVERIFY(service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 2);
        QCOMPARE(replies.first(), QStringLiteral("e^{i\\pi} + 1 = 0"));
        QCOMPARE(counts.opened.load(), 1);
        QTRY_COMPARE(counts.closed.load(), 1);
        QVERIFY(service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 3);
        QCOMPARE(counts.opened.load(), 2);
        QVERIFY(!counts.ran_on_gui.load());
    }

    void exceptions_release_the_session_and_allow_retry() {
        Counts counts;
        int attempts = 0;
        FormulaRecognizer service(nullptr, 30000, 5000, [&]() -> FormulaRecognizer::Engine {
            if (++attempts == 1) throw std::runtime_error("open failed");
            auto engine = fake(counts)();
            if (attempts == 2)
                return [engine](const QImage &, const std::atomic_bool &) -> QString { throw std::runtime_error("inference failed"); };
            return engine;
        });
        QStringList replies;
        for (int i = 1; i <= 3; ++i) {
            QVERIFY(service.recognize(frame(), [&](QString result) { replies << result; }));
            QTRY_COMPARE(replies.size(), i);
            QVERIFY(!service.busy());
            QCOMPARE(replies.last().isEmpty(), i < 3);
            QVERIFY(service.failure() == (i < 3 ? FormulaRecognizer::Failure::Model : FormulaRecognizer::Failure::None));
            QCOMPARE(counts.closed.load(), i == 1 ? 0 : 1);
        }
        QCOMPARE(counts.opened.load(), 2);
    }

    void failure_tells_a_missing_model_from_an_unrecognized_image() {
        bool loads = false;
        FormulaRecognizer service(nullptr, 30000, 5000, [&]() -> FormulaRecognizer::Engine {
            if (!loads) return {};
            return [](const QImage &, const std::atomic_bool &) { return QString(); };
        });
        int replies = 0;
        QVERIFY(service.recognize(frame(), [&](QString) { ++replies; }));
        QTRY_COMPARE(replies, 1);
        QVERIFY(service.failure() == (FormulaRecognizer::Failure::Model));
        loads = true;
        QVERIFY(service.recognize(frame(), [&](QString) { ++replies; }));
        QTRY_COMPARE(replies, 2);
        QVERIFY(service.failure() == (FormulaRecognizer::Failure::Recognition));
    }

    void removal_releases_warm_model_and_leaves_expired_worker_asleep() {
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const auto restore = qScopeGuard([] { ppocr_models::set_models_root_for_test({}); });
        Counts counts;
        QPointer<QThread> worker;
        FormulaRecognizer service(nullptr, 500, 5000, [&] {
            worker = QThread::currentThread();
            return fake(counts)();
        });
        QVERIFY(service.recognize(frame(), [](QString) {}));
        QTRY_VERIFY(!service.busy());
        emit model_downloads()->models_changed();
        QTRY_COMPARE(counts.closed.load(), 1);
        QVERIFY(service.recognize(frame(), [](QString) {}));
        QTRY_VERIFY(!service.busy());
        QVERIFY(worker && worker->wait(5000));
        QCOMPARE(counts.closed.load(), 2);
        // Qt 复用过期的池线程对象。已卸载时，通知不应让它再次启动。
        QSignalSpy restarted(worker, &QThread::started);
        emit model_downloads()->models_changed();
        QVERIFY(!worker->isRunning());
        QCOMPARE(restarted.size(), 0);
    }

    void completion_and_idle_unload_each_request_a_working_set_trim() {
        auto trimmed = std::make_shared<std::atomic_int>(0);
        set_trim_for_test([trimmed] { ++*trimmed; });
        const auto restore = qScopeGuard([] { set_trim_for_test({}); });
        Counts counts;
        FormulaRecognizer service(nullptr, 3500, 5000, fake(counts));
        QVERIFY(service.recognize(frame(), [](QString) {}));
        QTRY_VERIFY(!service.busy());
        QTRY_COMPARE(trimmed->load(), 1);
        QCOMPARE(counts.closed.load(), 0); // 收缩工作集不卸载热模型。
        QTRY_COMPARE(counts.closed.load(), 1);
        QTRY_COMPARE(trimmed->load(), 2); // 无需再次截图，卸载后也会收缩。
        QCOMPARE(counts.opened.load(), 1);
    }

    void cancel_timeout_remove_and_retry() {
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const auto restore = qScopeGuard([] { ppocr_models::set_models_root_for_test({}); });
        Counts counts;
        FormulaRecognizer service(nullptr, 5000, 1000, fake(counts));
        QStringList replies;
        auto receive = [&](QString text) { replies << text; };
        QVERIFY(service.recognize(frame(Qt::red), receive));
        QVERIFY(counts.entered.tryAcquire(1, 5000));
        service.cancel();
        QVERIFY(service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 1);
        QCOMPARE(counts.cancelled.load(), 1);
        QVERIFY(service.recognize(frame(Qt::red), receive));
        QVERIFY(counts.entered.tryAcquire(1, 5000));
        QTRY_COMPARE(replies.size(), 2);
        QVERIFY(replies.last().isEmpty());
        QVERIFY(service.failure() == (FormulaRecognizer::Failure::Recognition));
        QVERIFY(service.recognize(frame(Qt::red), receive));
        QVERIFY(counts.entered.tryAcquire(1, 5000));
        emit model_downloads()->models_changed();
        QTRY_COMPARE(counts.cancelled.load(), 3);
        QCOMPARE(replies.size(), 3);
        QVERIFY(replies.last().isEmpty());
        QVERIFY(service.failure() == (FormulaRecognizer::Failure::Model));
        QTRY_COMPARE(counts.closed.load(), counts.opened.load());
        QVERIFY(!replies.contains("stale"));
        QVERIFY(service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 4);
        QVERIFY(!replies.last().isEmpty());
    }

    void shutdown_joins_inflight_inference() {
        Counts counts;
        bool delivered = false;
        {
            FormulaRecognizer service(nullptr, 30000, 5000, fake(counts));
            QVERIFY(service.recognize(frame(Qt::red), [&](QString) { delivered = true; }));
            QVERIFY(counts.entered.tryAcquire(1, 5000));
        }
        QCOMPARE(counts.cancelled.load(), 1);
        QCOMPARE(counts.closed.load(), 1);
        QCoreApplication::processEvents();
        QVERIFY(!delivered);
    }
};

QTEST_GUILESS_MAIN(FormulaTests)
#include "test_formula_recognizer.moc"
