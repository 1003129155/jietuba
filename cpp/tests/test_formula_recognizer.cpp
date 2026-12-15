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
    void each_request_loads_and_unloads_the_model() {
        Counts counts;
        FormulaRecognizer service(nullptr, 5000, fake(counts));
        QStringList replies;
        QList<int> closed_at_reply;
        auto receive = [&](QString text) {
            QVERIFY(QThread::isMainThread());
            replies << text;
            closed_at_reply << counts.closed.load();
        };
        QVERIFY(!service.recognize({}, receive));
        QCOMPARE(counts.opened.load(), 0);
        QVERIFY(service.recognize(frame(), receive));
        QVERIFY(!service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 1);
        QVERIFY(service.recognize(frame(), receive));
        QTRY_COMPARE(replies.size(), 2);
        QCOMPARE(replies.first(), QStringLiteral("e^{i\\pi} + 1 = 0"));
        QCOMPARE(counts.opened.load(), 2);
        QCOMPARE(closed_at_reply, (QList<int>{1, 2})); // 回调前模型已卸载。
        QVERIFY(!counts.ran_on_gui.load());
    }

    void exceptions_release_the_session_and_allow_retry() {
        Counts counts;
        int attempts = 0;
        FormulaRecognizer service(nullptr, 5000, [&]() -> FormulaRecognizer::Engine {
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
            QCOMPARE(counts.closed.load(), i == 1 ? 0 : i - 1);
        }
        QCOMPARE(counts.opened.load(), 2);
    }

    void failure_tells_a_missing_model_from_an_unrecognized_image() {
        bool loads = false;
        FormulaRecognizer service(nullptr, 5000, [&]() -> FormulaRecognizer::Engine {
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

    void each_completion_trims_after_the_model_is_unloaded() {
        Counts counts;
        std::atomic_int trims{}, closed_at_trim{-1};
        set_trim_for_test([&] {
            closed_at_trim = counts.closed.load();
            ++trims;
        });
        const auto restore = qScopeGuard([] { set_trim_for_test({}); });
        FormulaRecognizer service(nullptr, 5000, fake(counts));
        for (int i = 1; i <= 2; ++i) {
            QVERIFY(service.recognize(frame(), [](QString) {}));
            QTRY_COMPARE(trims.load(), i);
            QCOMPARE(closed_at_trim.load(), i);
        }
    }

    void cancel_timeout_remove_and_retry() {
        QTemporaryDir models;
        QVERIFY(models.isValid());
        ppocr_models::set_models_root_for_test(models.path());
        const auto restore = qScopeGuard([] { ppocr_models::set_models_root_for_test({}); });
        Counts counts;
        FormulaRecognizer service(nullptr, 1000, fake(counts));
        QStringList replies;
        auto receive = [&](QString text) { replies << text; };
        emit model_downloads()->models_changed(); // 空闲时移除模型无事可做。
        QVERIFY(service.failure() == FormulaRecognizer::Failure::None);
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
        QCOMPARE(counts.closed.load(), counts.opened.load());
    }

    void shutdown_joins_inflight_inference() {
        Counts counts;
        bool delivered = false;
        {
            FormulaRecognizer service(nullptr, 5000, fake(counts));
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
