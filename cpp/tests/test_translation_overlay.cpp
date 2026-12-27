#include "scripted_translation.h"
#include "canvas/items/background_item.h"
#include "canvas/scene.h"
#include "canvas/export.h"
#include "ocr/ocr_manager.h"
#include "settings/tool_settings.h"
#include "app/action.h"
#include "translation/overlay_translation.h"
#include "canvas/overlay_translation_session.h"
#include "translation/overlay_translation_worker.h"
#include "translation/registry.h"
#include "app/overlay_translation_indicator.h"
#include "ui/translation_sweep.h"
#include <QColor>
#include <QGraphicsView>
#include <QDir>
#include <QFont>
#include <QFontDatabase>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QtMath>
#include <atomic>
#include <mutex>
#include <cmath>

using namespace jietuba;

namespace {
// The overlay picks its own face; the fake page below draws in Arial so the two are not the
// same font and an unchanged pixel really means unchanged.
QString page_family() {
    static const QString family = [] {
        const int id = QFontDatabase::addApplicationFont(QDir(qEnvironmentVariable("WINDIR")).filePath("Fonts/arial.ttf"));
        return QFontDatabase::applicationFontFamilies(id).value(0);
    }();
    return family;
}

OcrLine line(const QString &text, const QRectF &box) {
    OcrLine item;
    item.text = text;
    item.box = {box.topLeft(), box.topRight(), box.bottomRight(), box.bottomLeft()};
    return item;
}

OcrResult result_of(const QVector<OcrLine> &lines) {
    OcrResult result;
    result.code = 100;
    result.data = lines;
    return result;
}

OverlayTextBlock block_of(const QString &source, const QString &translated, const QRectF &rect, double line_height, int lines = 1) {
    OverlayTextBlock block;
    block.source = source;
    block.translated = translated;
    block.rect = rect;
    block.line_height = line_height;
    block.lines = lines;
    return block;
}

OverlayTextBlock line_block(const QString &source, const QString &translated, const QRectF &rect) {
    auto block = block_of(source, translated, rect, rect.height());
    block.line_texts = {source};
    block.line_rects = {rect};
    return block;
}

bool inks_meet(const OverlayPaintedBlock &a, const OverlayPaintedBlock &b) {
    const auto others = overlay_text_ink(b);
    for (const auto &one : overlay_text_ink(a))
        for (const auto &two : others)
            if (one.intersects(two)) return true;
    return false;
}

// A page of one colour with the given lines already written on it, so the overlay has real
// background and ink to sample.
QImage page(const QSize &size, const QColor &background, const QColor &ink, const QVector<QPair<QString, QRectF>> &texts) {
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(background);
    QPainter painter(&image);
    painter.setPen(ink);
    for (const auto &text : texts) {
        QFont font(page_family());
        font.setPixelSize(std::max(4, static_cast<int>(std::lround(text.second.height() * 0.72))));
        painter.setFont(font);
        painter.drawText(text.second, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextWordWrap, text.first);
    }
    return image;
}

// Every block planned the way the session does, each keeping clear of the translations before it,
// drawn on a transparent layer as large as source. Null when nothing was drawn; painted gets the count.
QImage layer_of(const QImage &source, const QVector<OverlayTextBlock> &blocks, const QString &target_lang, int *painted = nullptr) {
    QVector<OverlayPaintedBlock> planned;
    QVector<QRectF> ink;
    for (int index = 0; index < blocks.size(); ++index) {
        if (const auto entry = plan_overlay_block(source, blocks, index, target_lang, ink)) {
            planned.append(*entry);
            ink += overlay_text_ink(*entry);
        }
    }
    if (painted) *painted = planned.size();
    if (planned.isEmpty()) return {};
    QImage layer(source.size(), QImage::Format_ARGB32_Premultiplied);
    layer.fill(Qt::transparent);
    paint_overlay_blocks(layer, planned);
    return layer;
}

// The layer laid over the source the way applying it does, for comparing against the source.
QImage composited(const QImage &source, const QImage &layer) {
    QImage result = source;
    QPainter painter(&result);
    painter.drawImage(QPoint(0, 0), layer);
    return result;
}

int differing_pixels(const QImage &left, const QImage &right, const QRect &area) {
    int count = 0;
    for (int y = area.top(); y < area.bottom(); ++y)
        for (int x = area.left(); x < area.right(); ++x)
            if (left.pixel(x, y) != right.pixel(x, y)) ++count;
    return count;
}

// What the scene shows, layer and all.
QImage rendered(CanvasScene &scene) {
    QImage image(scene.sceneRect().size().toSize(), QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    scene.render(&painter, QRectF(image.rect()), scene.sceneRect());
    return image;
}
}

class TranslationOverlayTests : public QObject {
    Q_OBJECT
private slots:
    void wrapsALineIntoItsParagraph() {
        const auto blocks = group_overlay_blocks(result_of({
            line("The quick brown fox", QRectF(10, 10, 300, 14)),
            line("jumps over the lazy dog", QRectF(10, 26, 280, 14)),
            line("and keeps running.", QRectF(12, 42, 260, 14)),
        }));
        QCOMPARE(blocks.size(), 1);
        QCOMPARE(blocks[0].lines, 3);
        // One text for the translation request, lines kept apart.
        // One text, read as the sentence it is; the lines themselves are kept beside it.
        QCOMPARE(blocks[0].source, QString("The quick brown fox jumps over the lazy dog and keeps running."));
        QCOMPARE(blocks[0].line_texts, QStringList({"The quick brown fox", "jumps over the lazy dog", "and keeps running."}));
        QCOMPARE(blocks[0].line_rects.size(), 3);
        // The paragraph covers all three lines.
        QCOMPARE(blocks[0].rect, QRectF(10, 10, 300, 46));
        QCOMPARE(blocks[0].line_height, 14.0);
    }

    void tiltedTextFollowsItsOriginalAngleAndLeavesAnIconAlone() {
        const QRectF local(0, 0, 148, 24);
        QTransform placement;
        placement.translate(48, 44);
        placement.rotate(30);
        auto tilted = line("Settings", local);
        for (auto &point : tilted.box) point = placement.map(point);
        auto blocks = group_overlay_blocks(result_of({tilted}));
        QCOMPARE(blocks.size(), 1);
        blocks[0].translated = QStringLiteral("Préférences");

        const QRect icon(131, 54, 19, 13);
        QVERIFY(blocks[0].rect.contains(icon));
        QImage source(225, 155, QImage::Format_ARGB32_Premultiplied);
        source.fill(Qt::white);
        {
            QPainter painter(&source);
            painter.fillRect(icon, QColor(181, 52, 85));
            painter.setWorldTransform(placement);
            QFont font(page_family());
            font.setPixelSize(22);
            painter.setFont(font);
            painter.drawText(local, Qt::AlignLeft | Qt::AlignVCenter, tilted.text);
        }
        const auto plan = plan_overlay_block(source, blocks, 0, "FR");
        QVERIFY(plan.has_value());
        const auto forward = plan->text_to_image.map(QPointF(1, 0)) - plan->text_to_image.map(QPointF(0, 0));
        QVERIFY(std::abs(qRadiansToDegrees(std::atan2(forward.y(), forward.x())) - 30) < 0.1);
        QVERIFY(!plan->background_region.intersects(icon));
        const auto layer = layer_of(source, blocks, "FR");
        QVERIFY(!layer.isNull());
        const auto rendered = composited(source, layer);
        QCOMPARE(differing_pixels(rendered, source, icon), 0);
        QVERIFY(differing_pixels(rendered, source, blocks[0].rect.toAlignedRect()) > 50);
    }

    void joinsLinesTheWayTheirScriptReads() {
        // No space where the script has none, and a word the line end hyphenated is whole again.
        auto blocks = group_overlay_blocks(result_of({
            line(QString::fromUtf8("截图后可以直接"), QRectF(10, 10, 200, 14)),
            line(QString::fromUtf8("在图片上标注。"), QRectF(10, 26, 200, 14)),
        }));
        QCOMPARE(blocks.size(), 1);
        QCOMPARE(blocks[0].source, QString::fromUtf8("截图后可以直接在图片上标注。"));
        blocks = group_overlay_blocks(result_of({
            line("Release the mouse to con-", QRectF(10, 10, 300, 14)),
            line("firm the selection", QRectF(10, 26, 220, 14)),
        }));
        QCOMPARE(blocks.size(), 1);
        QCOMPARE(blocks[0].source, QString("Release the mouse to confirm the selection"));
    }

    void readsADoubleColumnPageColumnByColumn() {
        // A newspaper layout: the same row holds the end of one column and the start of the
        // next. Read row by row, the two half-sentences travel as neighbours.
        const auto blocks = group_overlay_blocks(result_of({
            line("Right top", QRectF(500, 10, 300, 14)),
            line("Left top", QRectF(10, 10, 300, 14)),
            line("Right bottom", QRectF(500, 60, 300, 14)),
            line("Left bottom", QRectF(10, 60, 300, 14)),
        }));
        QCOMPARE(blocks.size(), 4);
        QCOMPARE(blocks[0].source, QString("Left top"));
        QCOMPARE(blocks[1].source, QString("Left bottom"));
        QCOMPARE(blocks[2].source, QString("Right top"));
        QCOMPARE(blocks[3].source, QString("Right bottom"));
    }

    void aFullWidthHeadingStaysAboveTheColumns() {
        // The heading crosses the gutter, so it is not sorted into either column: it keeps its
        // place at the top and the columns are read after it.
        const auto blocks = group_overlay_blocks(result_of({
            line("Left one", QRectF(10, 60, 300, 14)),
            line("Left two", QRectF(10, 110, 300, 14)),
            line("Right one", QRectF(500, 60, 300, 14)),
            line("Right two", QRectF(500, 110, 300, 14)),
            line("Installation", QRectF(10, 10, 780, 24)),
        }));
        QCOMPARE(blocks.size(), 5);
        QCOMPARE(blocks[0].source, QString("Installation"));
        QCOMPARE(blocks[1].source, QString("Left one"));
        QCOMPARE(blocks[2].source, QString("Left two"));
        QCOMPARE(blocks[3].source, QString("Right one"));
        QCOMPARE(blocks[4].source, QString("Right two"));
    }

    void dropsLinesThatCannotBePlaced() {
        OcrLine blank;
        blank.text = "   ";
        blank.box = {QPointF(10, 10), QPointF(110, 10), QPointF(110, 24), QPointF(10, 24)};
        OcrLine no_box;
        no_box.text = "nowhere";
        // The engine reports a line it has no position for as a single point.
        OcrLine point;
        point.text = "point";
        point.box = {QPointF(5, 5)};
        const auto blocks = group_overlay_blocks(result_of({blank, no_box, point, line("real", QRectF(10, 40, 100, 14))}));
        QCOMPARE(blocks.size(), 1);
        QCOMPARE(blocks[0].source, QString("real"));
        QVERIFY(group_overlay_blocks(OcrResult{}).isEmpty());
    }

    // Too long for any room at a readable size: set as small as it has to be, broken between words
    // over rows of the label's own box, rather than left out.
    void aLabelFarTooLongIsSetSmallOverRowsOfItsOwnBox() {
        const auto source = page(QSize(320, 200), Qt::white, QColor(20, 20, 20), {{"Note", QRectF(10, 10, 260, 18)}});
        const QString far_too_long = QString("This note is much longer than the single word it replaces. ").repeated(6);
        const QVector<OverlayTextBlock> blocks{block_of("Note", far_too_long, QRectF(10, 10, 260, 18), 18)};
        const auto planned = plan_overlay_block(source, blocks, 0, "FR");
        QVERIFY(planned.has_value());
        // Below the 8 px every layout is first tried at.
        QVERIFY2(planned->font.pixelSize() < 8, qPrintable(QString::number(planned->font.pixelSize())));
        QVERIFY(planned->lines.size() > 1);
        QCOMPARE(planned->lines.join(' '), far_too_long.simplified());
        for (const auto &ink : overlay_text_ink(*planned)) {
            QVERIFY(planned->cover.adjusted(-1, -1, 1, 1).contains(ink.toAlignedRect()));
            QVERIFY(ink.right() < 320);
        }
        int painted = 0;
        QVERIFY(!layer_of(source, blocks, "FR", &painted).isNull());
        QCOMPARE(painted, 1);
    }

    // A paragraph the translator returned unchanged keeps its pixels under a neighbour's cover.
    void aNeighbouringTranslationCannotEraseAParagraphLeftAsItIs() {
        auto paragraph = block_of("First row and second row", "First row and second row", QRectF(14, 32, 160, 31), 15, 2);
        paragraph.line_rects = {QRectF(14, 32, 160, 15), QRectF(14, 48, 140, 15)};
        auto label = block_of("Save", "Save now", QRectF(14, 15, 130, 16), 16);
        const auto source = page(QSize(250, 100), Qt::white, Qt::black, {{label.source, label.rect}, {"First row", paragraph.line_rects[0]}, {"and second row", paragraph.line_rects[1]}});
        int painted = 0;
        const auto result = composited(source, layer_of(source, {label, paragraph}, "EN", &painted));
        QCOMPARE(painted, 1);
        QVERIFY(differing_pixels(result, source, label.rect.toAlignedRect()) > 0);
        QCOMPARE(differing_pixels(result, source, paragraph.rect.toAlignedRect().adjusted(0, 0, 1, 1)), 0);
    }

    // Recognition and the requests together: a paragraph the service refuses stays untranslated,
    // and the others are still translated.
    void theWorkerKeepsWhatTranslatedWhenOneParagraphFails() {
        const QVector<QPair<QString, QRectF>> texts{{"Settings", QRectF(20, 20, 220, 24)}, {"Cancel", QRectF(20, 90, 220, 24)}, {"Apply", QRectF(20, 160, 220, 24)}};
        const auto source = page(QSize(320, 220), Qt::white, Qt::black, texts);
        set_recognizer_for_test([&](const QImage &) {
            QVector<OcrLine> lines;
            for (const auto &text : texts) lines.append(line(text.first, text.second));
            return result_of(lines);
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        const auto service = scripted_service([](const QString &text) {
            if (text == "Cancel") return TranslationResult::failure(TranslationErrorCode::INVALID_REQUEST, "text refused");
            return translated_as(text == "Settings" ? QString::fromUtf8("设置") : QString::fromUtf8("应用"));
        });
        OverlayTranslationWorker worker(source, {{"target_lang", "zh-Hans"}}, service);
        QSignalSpy finished(&worker, &OverlayTranslationWorker::finished_signal);
        QSignalSpy progress(&worker, &OverlayTranslationWorker::progress_changed);
        worker.start();
        QVERIFY(worker.wait(10000));
        QCOMPARE(finished.count(), 1);
        QVERIFY2(finished.first().first().toBool(), qPrintable(worker.error_text()));
        QCOMPARE(worker.blocks().size(), 3);
        QCOMPARE(worker.blocks().at(0).translated, QString::fromUtf8("设置"));
        QCOMPARE(worker.blocks().at(1).translated, QString());
        QCOMPARE(worker.failed_blocks(), 1);
        QVERIFY2(worker.failure_notice().startsWith("1 "), qPrintable(worker.failure_notice()));
        QVERIFY(worker.failure_notice().endsWith("\ntext refused"));
        QCOMPARE(worker.translated_chars(), qint64(8 + 5));
        // The refused paragraph has nothing to repaint, the translated ones do.
        QVERIFY(plan_overlay_block(source, worker.blocks(), 0, "zh-Hans").has_value());
        QVERIFY(!plan_overlay_block(source, worker.blocks(), 1, "zh-Hans").has_value());
        QVERIFY(plan_overlay_block(source, worker.blocks(), 2, "zh-Hans").has_value());
        // The progress counts every paragraph, the failed one included.
        QCOMPARE(progress.last().at(0).toInt(), 3);
        QCOMPARE(progress.last().at(1).toInt(), 3);
    }

    void theWorkerFailsWhenNothingWasTranslated() {
        const QVector<QPair<QString, QRectF>> texts{{"Settings", QRectF(20, 20, 220, 24)}, {"Cancel", QRectF(20, 90, 220, 24)}};
        const auto source = page(QSize(320, 160), Qt::white, Qt::black, texts);
        set_recognizer_for_test([&](const QImage &) { return result_of({line("Settings", texts[0].second), line("Cancel", texts[1].second)}); });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        const auto run = [&](const TranslationScript &script) {
            OverlayTranslationWorker worker(source, {{"target_lang", "zh-Hans"}}, scripted_service(script));
            QSignalSpy finished(&worker, &OverlayTranslationWorker::finished_signal);
            worker.start();
            const bool reported = worker.wait(10000) && finished.count() == 1 && !finished.first().first().toBool();
            return reported ? worker.error_text() : QString("no failure reported");
        };
        QCOMPARE(run([](const QString &) { return TranslationResult::failure(TranslationErrorCode::AUTH_FAILED, "invalid key"); }), QString("invalid key"));
        QCOMPARE(run([](const QString &) { return TranslationResult::failure(TranslationErrorCode::INVALID_REQUEST, "text refused"); }), QString("text refused"));
        QCOMPARE(run([](const QString &) { return translated_as(QString()); }), QString("The translation service returned no text."));
    }

    // Numbers, dates, amounts, links and addresses read alike in every language: they are not
    // sent, and the capture keeps them as they are while the other paragraphs are translated.
    void theWorkerDoesNotSendParagraphsThatReadTheSameInEveryLanguage() {
        const QVector<QPair<QString, QRectF>> texts{{"Settings", QRectF(20, 10, 220, 24)},
                                                    {QString::fromUtf8("2026年12月9日"), QRectF(20, 50, 220, 24)},
                                                    {"12.50", QRectF(20, 90, 220, 24)},
                                                    {"https://example.org", QRectF(20, 130, 220, 24)},
                                                    {"hr@abc.com", QRectF(20, 170, 220, 24)}};
        const auto source = page(QSize(320, 210), Qt::white, Qt::black, texts);
        QVector<OverlayTextBlock> blocks;
        for (const auto &text : texts) blocks << line_block(text.first, QString(), text.second);
        QStringList asked;
        std::mutex mutex;
        const auto service = scripted_service([&](const QString &text) {
            const std::lock_guard lock(mutex);
            asked << text;
            return translated_as(QString::fromUtf8("设置"));
        });
        OverlayTranslationWorker worker(source, {{"target_lang", "zh-Hans"}}, service);
        worker.set_blocks(blocks);
        QSignalSpy finished(&worker, &OverlayTranslationWorker::finished_signal);
        QSignalSpy settled(&worker, &OverlayTranslationWorker::block_translated);
        worker.start();
        QVERIFY(worker.wait(10000));
        QCOMPARE(finished.count(), 1);
        QVERIFY2(finished.first().first().toBool(), qPrintable(worker.error_text()));
        QCOMPARE(asked, QStringList{"Settings"});
        QCOMPARE(worker.failed_blocks(), 0);
        QCOMPARE(worker.translated_chars(), qint64(8));
        QCOMPARE(settled.count(), 5);
        QCOMPARE(worker.blocks().at(0).translated, QString::fromUtf8("设置"));
        for (int index = 1; index < texts.size(); ++index) QCOMPARE(worker.blocks().at(index).translated, texts[index].first);
        // What was kept has nothing to repaint.
        QVERIFY(plan_overlay_block(source, worker.blocks(), 0, "zh-Hans").has_value());
        for (int index = 1; index < texts.size(); ++index) QVERIFY(!plan_overlay_block(source, worker.blocks(), index, "zh-Hans").has_value());
    }

    // Two labels with blank page between them both run on into it; the second keeps clear of the
    // first's translation, as painting them all does.
    void aTranslationKeepsClearOfThoseBeforeIt() {
        const QVector<OverlayTextBlock> blocks{line_block("Esc", "Touche d'echappement", QRectF(20, 30, 30, 16)),
                                               line_block("Tab", "Touche de tabulation", QRectF(200, 30, 30, 16)),
                                               line_block("OK", "OK", QRectF(300, 30, 30, 16))};
        QImage source(400, 80, QImage::Format_ARGB32_Premultiplied);
        source.fill(Qt::white);
        const auto first = plan_overlay_block(source, blocks, 0, "FR");
        const auto alone = plan_overlay_block(source, blocks, 1, "FR");
        const auto second = plan_overlay_block(source, blocks, 1, "FR", overlay_text_ink(*first));
        QVERIFY(first && alone && second);
        QVERIFY(inks_meet(*first, *alone));
        QVERIFY(!inks_meet(*first, *second));
        QVERIFY(second->font.pixelSize() < alone->font.pixelSize());

        int painted = 0;
        const auto whole = layer_of(source, blocks, "FR", &painted);
        QCOMPARE(painted, 2);
        QImage expected(source.size(), QImage::Format_ARGB32_Premultiplied);
        expected.fill(Qt::transparent);
        paint_overlay_blocks(expected, {*first, *second});
        QCOMPARE(whole, expected);
    }

    // The layer and what is recognized count the picture's pixels, the selection the screen's coordinates.
    void aDenseScreenIsTranslatedInItsOwnPixels() {
        auto source = page(QSize(640, 240), Qt::white, QColor(20, 20, 20), {{"Hello world", QRectF(10, 10, 260, 18)}});
        source.setDevicePixelRatio(2);
        CanvasScene scene(source, QRectF(30, 20, 320, 120));
        QImage layer(100, 40, QImage::Format_ARGB32_Premultiplied);
        const QColor green(9, 190, 120);
        layer.fill(green);
        scene.background->set_overlay(layer, QPoint(140, 30));
        const auto shown = ExportService(&scene).export_image(QRectF(30, 20, 320, 120)).convertToFormat(QImage::Format_RGB32);
        QCOMPARE(shown.size(), QSize(640, 240));
        const auto is_layer = [&](int x, int y) { return shown.pixelColor(x, y) == green; };
        QVERIFY(is_layer(140, 30) && is_layer(239, 69));
        QVERIFY(!is_layer(139, 30) && !is_layer(140, 29) && !is_layer(240, 69) && !is_layer(239, 70));

        QSize recognized;
        qreal recognized_ratio = 0;
        set_recognizer_for_test([&](const QImage &image) {
            recognized = image.size();
            recognized_ratio = image.devicePixelRatio();
            return result_of({line("Hello world", QRectF(10, 10, 260, 18))});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        OverlayTranslationSession session(&scene, nullptr);
        session.make_service = [] { return scripted_service([](const QString &text) { return translated_as(QString::fromUtf8("译") + text); }); };
        // 10 and 5 coordinates into the screen.
        QVERIFY(session.show(QRectF(40, 25, 150, 100)));
        QCOMPARE(session.region(), QRect(20, 10, 300, 200));
        QCOMPARE(session.waiting().rect, QRectF(40, 25, 150, 100));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(recognized, QSize(300, 200));
        QCOMPARE(recognized_ratio, 1.0);
    }

    // One capture, start to end: the layer over the selection, the original on demand, only
    // the failed paragraph asked for again, and another language without another recognition.
    void aSessionLaysTheTranslationOverTheSelection() {
        const QRectF selection(40, 30, 300, 200);
        const QRect settings_box(60, 50, 220, 24), cancel_box(60, 120, 220, 24);
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(settings_box)}, {"Cancel", QRectF(cancel_box)}});
        const auto plain = source.convertToFormat(QImage::Format_RGB32);
        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);

        std::atomic_int recognitions = 0;
        // Boxes are in the selection's own pixels.
        set_recognizer_for_test([&](const QImage &image) {
            ++recognitions;
            if (image.size() != QSize(300, 200)) return result_of({line("Whole page", QRectF(60, 50, 220, 24))});
            return result_of({line("Settings", QRectF(20, 20, 220, 24)), line("Cancel", QRectF(20, 90, 220, 24))});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        std::mutex mutex;
        QStringList asked;
        std::atomic_bool refuse_cancel = true;
        OverlayTranslationSession session(&scene, &config);
        session.make_service = [&] {
            return scripted_service([&](const QString &text) {
                const std::lock_guard lock(mutex);
                asked << text;
                if (text == "Cancel" && refuse_cancel) return TranslationResult::failure(TranslationErrorCode::INVALID_REQUEST, "text refused");
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        QCOMPARE(session.providers(), (QList<QPair<QString, QString>>{{"scripted", "Scripted"}}));
        QSignalSpy partly(&session, &OverlayTranslationSession::partly_failed);
        QSignalSpy shown(&session, &OverlayTranslationSession::shown_changed);
        QSignalSpy failed(&session, &OverlayTranslationSession::failed);

        QVERIFY(session.show(selection));
        QVERIFY(session.shown());
        QVERIFY(session.busy());
        QTRY_VERIFY(!session.busy());
        QVERIFY2(failed.isEmpty(), failed.isEmpty() ? "" : qPrintable(failed.first().first().toString()));
        QCOMPARE(shown.count(), 1);
        QCOMPARE(recognitions.load(), 1);
        QCOMPARE(session.region(), QRect(40, 30, 300, 200));
        QCOMPARE(partly.count(), 1);
        QVERIFY(partly.first().first().toString().endsWith("\ntext refused"));
        // The translated paragraph is repainted where it stands; the refused one, and the
        // picture underneath, are as they were.
        QVERIFY(differing_pixels(rendered(scene), plain, settings_box) > 0);
        QCOMPARE(differing_pixels(rendered(scene), plain, cancel_box), 0);
        QCOMPARE(scene.background->image().convertToFormat(source.format()), source);

        session.set_original_shown(true);
        QCOMPARE(differing_pixels(rendered(scene), plain, plain.rect()), 0);
        session.set_original_shown(false);
        QVERIFY(differing_pixels(rendered(scene), plain, settings_box) > 0);

        // Taken off and put back: only the paragraph that failed is asked for.
        session.hide();
        QVERIFY(!session.shown());
        QCOMPARE(differing_pixels(rendered(scene), plain, plain.rect()), 0);
        refuse_cancel = false;
        asked.clear();
        QVERIFY(session.show(selection));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(asked, QStringList({"Cancel"}));
        QCOMPARE(recognitions.load(), 1);
        QCOMPARE(partly.count(), 1);
        QVERIFY(differing_pixels(rendered(scene), plain, cancel_box) > 0);
        // Complete now: showing it again asks for nothing.
        asked.clear();
        session.hide();
        QVERIFY(session.show(selection));
        QVERIFY(!session.busy());
        QVERIFY(differing_pixels(rendered(scene), plain, settings_box) > 0);

        // Another language is saved and translates everything again, without recognizing again.
        // Whatever the default target is here, this one is another.
        const QString other_language = config.get_translation_target_lang() == "JA" ? "KO" : "JA";
        session.set_target_language(other_language);
        QVERIFY(session.busy());
        QCOMPARE(differing_pixels(rendered(scene), plain, plain.rect()), 0);
        QTRY_VERIFY(!session.busy());
        asked.sort();
        QCOMPARE(asked, QStringList({"Cancel", "Settings"}));
        QCOMPARE(config.get_translation_target_lang(), other_language);
        QCOMPARE(recognitions.load(), 1);
        session.set_target_language(other_language);
        QVERIFY(!session.busy());
        // So does another service.
        asked.clear();
        session.set_provider("other");
        QTRY_VERIFY(!session.busy());
        QCOMPARE(asked.size(), 2);
        QCOMPARE(config.get_translation_provider(), QString("other"));

        // Another selection starts over.
        QVERIFY(session.show(QRectF(0, 0, 400, 260)));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(recognitions.load(), 2);
        QCOMPARE(session.blocks().size(), 1);
        QVERIFY(!session.show(QRectF(900, 900, 50, 50)));
    }

    // Twenty selections in quick succession: never two recognitions at once, the runs asked for
    // in between are skipped, and the last selection is the one translated.
    void quickSelectionChangesRunOneAtATimeAndTheNewestWins() {
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(60, 50, 220, 24)}});
        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        std::atomic_int running = 0, most = 0, recognitions = 0, asked = 0;
        // The recognizer cannot be interrupted, like the real engines; it names the width it saw.
        set_recognizer_for_test([&](const QImage &image) {
            const int now = ++running;
            for (int seen = most.load(); now > seen && !most.compare_exchange_weak(seen, now);) {
            }
            ++recognitions;
            QThread::msleep(60);
            --running;
            return result_of({line(QString("Width %1").arg(image.width()), QRectF(10, 10, 120, 20))});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        OverlayTranslationSession session(&scene, nullptr);
        session.make_service = [&] {
            return scripted_service([&](const QString &text) {
                ++asked;
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        QSignalSpy busy(&session, &OverlayTranslationSession::busy_changed);
        for (int step = 0; step < 20; ++step) {
            QVERIFY(session.show(QRectF(10, 10, 200 + step * 5, 150)));
            QTest::qWait(8);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!session.busy(), 10000);
        QCOMPARE(most.load(), 1);
        // A run starts only when the one before has ended, with the newest selection, so the
        // recognitions follow how long they take rather than how many selections were asked for.
        QVERIFY2(recognitions.load() <= 10, qPrintable(QString::number(recognitions.load())));
        QCOMPARE(session.region(), QRect(10, 10, 295, 150));
        QCOMPARE(session.blocks().size(), 1);
        QCOMPARE(session.blocks().first().source, QString("Width 295"));
        QCOMPARE(session.blocks().first().translated, QString::fromUtf8("译Width 295"));
        // Only runs that got past recognition asked for anything.
        QVERIFY(asked.load() <= recognitions.load());
        // Busy once from the first selection to the end, not on and off at every change.
        QCOMPARE(busy.count(), 2);
        QCOMPARE(busy.first().first().toBool(), true);
        QCOMPARE(busy.last().first().toBool(), false);
    }

    // A paragraph met again, as when the selection moves a little, takes the translation it got
    // before: only what is new is asked for. Another language asks for everything again.
    void aParagraphMetAgainIsNotAskedForTwice() {
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(60, 50, 220, 24)}, {"Cancel", QRectF(60, 120, 220, 24)}, {"Apply", QRectF(60, 190, 220, 24)}});
        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        // The upper selection holds Settings and Cancel, the lower one Cancel and Apply.
        set_recognizer_for_test([](const QImage &image) {
            if (image.height() == 120) return result_of({line("Settings", QRectF(20, 20, 220, 24)), line("Cancel", QRectF(20, 90, 220, 24))});
            return result_of({line("Cancel", QRectF(20, 20, 220, 24)), line("Apply", QRectF(20, 90, 220, 24))});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        std::mutex mutex;
        QStringList asked;
        OverlayTranslationSession session(&scene, &config);
        session.make_service = [&] {
            return scripted_service([&](const QString &text) {
                const std::lock_guard lock(mutex);
                asked << text;
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        QVERIFY(session.show(QRectF(40, 30, 300, 120)));
        QTRY_VERIFY(!session.busy());
        asked.sort();
        QCOMPARE(asked, QStringList({"Cancel", "Settings"}));

        asked.clear();
        QVERIFY(session.show(QRectF(40, 100, 300, 130)));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(asked, QStringList({"Apply"}));
        QCOMPARE(session.blocks().size(), 2);
        QCOMPARE(session.blocks()[0].translated, QString::fromUtf8("译Cancel"));
        QCOMPARE(session.blocks()[1].translated, QString::fromUtf8("译Apply"));

        asked.clear();
        session.set_target_language(config.get_translation_target_lang() == "JA" ? "KO" : "JA");
        QTRY_VERIFY(!session.busy());
        asked.sort();
        QCOMPARE(asked, QStringList({"Apply", "Cancel"}));
    }

    // Another language chosen after a run's thread ended, before the session heard it end,
    // starts at once instead of waiting for an end that was already told.
    void anotherLanguageChosenAsARunEndsStillTranslates() {
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(60, 50, 220, 24)}});
        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        std::atomic<QThread *> worker = nullptr;
        set_recognizer_for_test([&worker](const QImage &) {
            worker = QThread::currentThread();
            return result_of({line("Settings", QRectF(20, 20, 220, 24))});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        std::mutex mutex;
        QStringList asked;
        OverlayTranslationSession session(&scene, &config);
        session.make_service = [&] {
            return scripted_service([&](const QString &text) {
                const std::lock_guard lock(mutex);
                asked << text;
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        QVERIFY(session.show(QRectF(40, 30, 300, 200)));
        // No events are processed here, so what the thread posts as it ends waits in the queue.
        QDeadlineTimer deadline(10000);
        while (!worker && !deadline.hasExpired()) QThread::msleep(1);
        QVERIFY(worker.load());
        QVERIFY(worker.load()->wait(10000));
        QVERIFY(session.busy());

        session.set_target_language(config.get_translation_target_lang() == "JA" ? "KO" : "JA");
        QTRY_VERIFY(!session.busy());
        QCOMPARE(asked, QStringList({"Settings", "Settings"}));
        QCOMPARE(session.blocks().size(), 1);
        QCOMPARE(session.blocks()[0].translated, QString::fromUtf8("译Settings"));
    }

    // Moving the selection takes the layer off at once, and the translation follows when the
    // drag ends; a change without a drag, as from the keyboard, follows after a short pause.
    // The translation stays on all along.
    void theTranslationFollowsTheSelection() {
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(60, 50, 220, 24)}});
        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        QTemporaryDir dir;
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        std::atomic_int recognitions = 0;
        set_recognizer_for_test([&](const QImage &image) {
            ++recognitions;
            return result_of({line(QString("Width %1").arg(image.width()), QRectF(10, 10, 160, 20))});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        ActionTools tools(&scene, &config);
        auto *session = tools.overlay_translation();
        session->make_service = [] { return scripted_service([](const QString &text) { return translated_as(QString::fromUtf8("译") + text); }); };
        QSignalSpy shown(session, &OverlayTranslationSession::shown_changed);
        QRectF first(20, 20, 300, 200);
        scene.selection_model->set_rect(first);
        QVERIFY(session->show(first));
        QTRY_VERIFY(!session->busy());
        QVERIFY(scene.background->overlay_visible());

        scene.selection_model->start_dragging();
        QRectF moved(30, 20, 300, 200);
        scene.selection_model->set_rect(moved);
        QVERIFY(!scene.background->overlay_visible());
        QVERIFY(!session->busy());
        // Held still mid-drag for longer than the pause: nothing runs until the drag ends.
        QTest::qWait(500);
        QVERIFY(!session->busy());
        QCOMPARE(recognitions.load(), 1);
        QRectF wider(30, 20, 340, 200);
        scene.selection_model->set_rect(wider);
        scene.selection_model->stop_dragging();
        QVERIFY(session->busy());
        QTRY_VERIFY(!session->busy());
        QCOMPARE(recognitions.load(), 2);
        QCOMPARE(session->region(), QRect(30, 20, 340, 200));
        QCOMPARE(session->blocks().first().source, QString("Width 340"));
        QVERIFY(scene.background->overlay_visible());

        QRectF nudged(31, 20, 340, 200);
        scene.selection_model->set_rect(nudged);
        QVERIFY(!session->busy());
        QTRY_COMPARE(recognitions.load(), 3);
        QTRY_VERIFY(!session->busy());
        QCOMPARE(session->region(), QRect(31, 20, 340, 200));
        QVERIFY(session->shown());
        QCOMPARE(shown.count(), 1);
    }

    void aSessionReportsWhatItCouldNotDo() {
        const auto source = page(QSize(320, 120), Qt::white, Qt::black, {{"Settings", QRectF(20, 20, 220, 24)}});
        CanvasScene scene(source, QRectF(0, 0, 320, 120));
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        OverlayTranslationSession session(&scene, nullptr);
        QSignalSpy failed(&session, &OverlayTranslationSession::failed);
        QSignalSpy nothing(&session, &OverlayTranslationSession::nothing_to_translate);

        // Text that comes back unchanged is already in the target language.
        set_recognizer_for_test([](const QImage &) { return result_of({line("Settings", QRectF(20, 20, 220, 24))}); });
        session.make_service = [] { return scripted_service([](const QString &text) { return translated_as(text); }); };
        QVERIFY(session.show(QRectF(0, 0, 320, 120)));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(nothing.count(), 1);
        QVERIFY(!scene.background->overlay_visible());

        // Nothing recognized: the session stays on, so another try is one click away.
        set_recognizer_for_test([](const QImage &) { return result_of({}); });
        QVERIFY(session.show(QRectF(0, 0, 160, 120)));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().first().toString(), QString("No text was recognized in the selection."));
        QVERIFY(session.shown());
        // A run that is taken off before it ends reports nothing.
        set_recognizer_for_test([](const QImage &) {
            QThread::msleep(150);
            return result_of({});
        });
        QVERIFY(session.show(QRectF(0, 0, 100, 100)));
        QVERIFY(session.busy());
        session.hide();
        QVERIFY(!session.busy());
        QTest::qWait(300);
        QCOMPARE(failed.count(), 1);
    }

    // A paragraph with no room for its translation keeps its original text without a word of notice,
    // and the others are still replaced.
    void aParagraphWithNoRoomIsLeftAsItIsAndTheOthersAreReplaced() {
        const QRectF selection(0, 0, 160, 80);
        // Running off the selection, the box leaves nowhere to paint.
        const QRectF edge(159, 16, 36, 14);
        const QRectF label(10, 50, 100, 16);
        const auto source = page(selection.size().toSize(), Qt::white, Qt::black, {{"Reset", edge}, {"Cancel", label}});
        CanvasScene scene(source, selection);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QSettings settings(dir.filePath("settings.ini"), QSettings::IniFormat);
        ToolSettingsManager config(settings);
        set_recognizer_for_test([&](const QImage &) { return result_of({line("Reset", edge), line("Cancel", label)}); });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        OverlayTranslationSession session(&scene, &config);
        session.make_service = [&] { return scripted_service([](const QString &text) { return translated_as(text == "Reset" ? QString("Réinitialiser tous les paramètres") : QString("Annuler")); }); };
        QSignalSpy failed(&session, &OverlayTranslationSession::failed);
        QSignalSpy partly(&session, &OverlayTranslationSession::partly_failed);
        QSignalSpy nothing(&session, &OverlayTranslationSession::nothing_to_translate);
        QVERIFY(session.show(selection));
        QTRY_VERIFY(!session.busy());
        QCOMPARE(session.planned().size(), 2);
        QVERIFY(!session.planned()[0].has_value());
        QVERIFY(session.planned()[1].has_value());
        QVERIFY(scene.background->overlay_visible());
        QCOMPARE(failed.count() + partly.count() + nothing.count(), 0);
    }

    // A zoomed pin shows its picture resampled under a compensating transform; the layer stays in
    // image pixels over its text, stretched until a copy resampled for that zoom is given.
    void aLayerStaysOverItsTextWhenTheBackgroundIsShownScaled() {
        QImage source(400, 200, QImage::Format_RGB32);
        source.fill(Qt::white);
        CanvasScene scene(source, QRectF(0, 0, 400, 200));
        QImage layer(400, 200, QImage::Format_ARGB32_Premultiplied);
        layer.fill(Qt::transparent);
        {
            QPainter painter(&layer);
            painter.fillRect(QRect(200, 100, 80, 40), Qt::red);
        }
        scene.background->set_overlay(layer, QPoint(0, 0));
        scene.background->set_display_pixmap(QPixmap::fromImage(source.scaled(200, 100)), QTransform::fromScale(2, 2));
        auto image = rendered(scene);
        QCOMPARE(image.pixelColor(240, 120), QColor(Qt::red));
        QCOMPARE(image.pixelColor(150, 50), QColor(Qt::white));
        QCOMPARE(image.pixelColor(320, 170), QColor(Qt::white));

        QImage half(200, 100, QImage::Format_ARGB32_Premultiplied);
        half.fill(Qt::transparent);
        {
            QPainter painter(&half);
            painter.fillRect(QRect(100, 50, 40, 20), Qt::blue);
        }
        scene.background->set_display_overlay(QPixmap::fromImage(half), QPoint(0, 0), QSize(200, 100));
        QCOMPARE(rendered(scene).pixelColor(240, 120), QColor(Qt::blue));
        // A copy for another size is not drawn, and a new layer drops it.
        scene.background->set_display_overlay(QPixmap::fromImage(half), QPoint(0, 0), QSize(100, 50));
        QCOMPARE(rendered(scene).pixelColor(240, 120), QColor(Qt::red));
        scene.background->set_display_overlay(QPixmap::fromImage(half), QPoint(0, 0), QSize(200, 100));
        scene.background->set_overlay(layer, QPoint(0, 0));
        QCOMPARE(rendered(scene).pixelColor(240, 120), QColor(Qt::red));
        // Drawn as it is again once the picture is shown at its own size.
        scene.background->set_display_pixmap(QPixmap::fromImage(source), QTransform());
        QCOMPARE(rendered(scene).pixelColor(240, 120), QColor(Qt::red));
        QCOMPARE(rendered(scene).pixelColor(150, 50), QColor(Qt::white));
    }

    // A picture whose text is read elsewhere is not recognized again: the session asks its own
    // recognizer and is busy until it answers. No paragraphs end the run with the reason given,
    // and an answer for a run already stopped is dropped.
    void aSessionCanTakeItsParagraphsFromElsewhere() {
        const QRect settings_box(60, 50, 220, 24);
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(settings_box)}});
        const auto plain = source.convertToFormat(QImage::Format_RGB32);
        std::atomic_int recognitions = 0;
        set_recognizer_for_test([&](const QImage &) {
            ++recognitions;
            return result_of({});
        });
        const auto restore = qScopeGuard([] { set_recognizer_for_test({}); });
        const auto blocks = group_overlay_blocks(result_of({line("Settings", QRectF(settings_box))}));
        const auto service = [] { return scripted_service([](const QString &text) { return translated_as(QString::fromUtf8("译") + text); }); };

        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        OverlayTranslationSession session(&scene, nullptr);
        session.make_service = service;
        OverlayTranslationSession::RecognizeDone answer;
        int asked = 0;
        session.recognize = [&](const OverlayTranslationSession::RecognizeDone &done) {
            ++asked;
            answer = done;
        };
        QVERIFY(session.show(scene.sceneRect()));
        QVERIFY(session.busy());
        QCOMPARE(asked, 1);
        QCOMPARE(session.waiting().rect, scene.sceneRect());
        answer(blocks, {});
        QTRY_VERIFY(!session.busy());
        QCOMPARE(recognitions.load(), 0);
        QVERIFY(differing_pixels(rendered(scene), plain, settings_box) > 0);

        CanvasScene empty_scene(source, QRectF(0, 0, 400, 260));
        OverlayTranslationSession empty(&empty_scene, nullptr);
        empty.make_service = service;
        empty.recognize = [](const OverlayTranslationSession::RecognizeDone &done) { done({}, "nothing here"); };
        QSignalSpy failed(&empty, &OverlayTranslationSession::failed);
        QVERIFY(empty.show(empty_scene.sceneRect()));
        QVERIFY(!empty.busy());
        QCOMPARE(failed.count(), 1);
        QCOMPARE(failed.first().first().toString(), QString("nothing here"));

        CanvasScene late_scene(source, QRectF(0, 0, 400, 260));
        OverlayTranslationSession late(&late_scene, nullptr);
        late.make_service = service;
        OverlayTranslationSession::RecognizeDone late_answer;
        late.recognize = [&](const OverlayTranslationSession::RecognizeDone &done) { late_answer = done; };
        QVERIFY(late.show(late_scene.sceneRect()));
        late.stop();
        QVERIFY(!late.busy());
        late_answer(blocks, {});
        QVERIFY(!late.busy());
        QVERIFY(late.blocks().isEmpty());
        QCOMPARE(recognitions.load(), 0);
    }

    // Paragraphs translated elsewhere are laid over the picture with nothing asked for, showing the
    // original if that is what showed there. Stopping a run keeps what came back so far.
    void aSessionAdoptsTranslationsAndStoppingKeepsThem() {
        const QRect settings_box(60, 50, 220, 24), cancel_box(60, 120, 220, 24);
        const auto source = page(QSize(400, 260), Qt::white, Qt::black, {{"Settings", QRectF(settings_box)}, {"Cancel", QRectF(cancel_box)}});
        const auto plain = source.convertToFormat(QImage::Format_RGB32);
        const auto recognized = result_of({line("Settings", QRectF(settings_box)), line("Cancel", QRectF(cancel_box))});
        std::atomic_int asked = 0;
        std::atomic_bool release = false;
        const auto service = [&] {
            return scripted_service([&](const QString &text) {
                ++asked;
                while (text == "Cancel" && !release) QThread::msleep(5);
                return translated_as(QString::fromUtf8("译") + text);
            });
        };
        auto blocks = group_overlay_blocks(recognized);
        QCOMPARE(blocks.size(), 2);
        for (auto &block : blocks) block.translated = QString::fromUtf8("译") + block.source;

        CanvasScene scene(source, QRectF(0, 0, 400, 260));
        OverlayTranslationSession session(&scene, nullptr);
        session.make_service = service;
        QVERIFY(session.adopt(scene.sceneRect(), blocks, true));
        QVERIFY(session.shown());
        QVERIFY(!session.busy());
        QCOMPARE(differing_pixels(rendered(scene), plain, plain.rect()), 0);
        session.set_original_shown(false);
        QVERIFY(differing_pixels(rendered(scene), plain, settings_box) > 0);
        QVERIFY(differing_pixels(rendered(scene), plain, cancel_box) > 0);
        QCOMPARE(asked.load(), 0);
        QVERIFY(!session.adopt(scene.sceneRect(), {}, false));

        set_recognizer_for_test([&](const QImage &) { return recognized; });
        const auto restore = qScopeGuard([&] {
            release = true;
            set_recognizer_for_test({});
        });
        CanvasScene running_scene(source, QRectF(0, 0, 400, 260));
        OverlayTranslationSession running(&running_scene, nullptr);
        running.set_flush_interval(1);
        running.make_service = service;
        QVERIFY(running.show(running_scene.sceneRect()));
        QTRY_VERIFY(differing_pixels(rendered(running_scene), plain, settings_box) > 0);
        QVERIFY(running.busy());
        running.stop();
        QVERIFY(!running.busy());
        QVERIFY(running.shown());
        QVERIFY(differing_pixels(rendered(running_scene), plain, settings_box) > 0);
        QCOMPARE(differing_pixels(rendered(running_scene), plain, cancel_box), 0);
        release = true;
        QTest::qWait(50);
    }
};

QTEST_MAIN(TranslationOverlayTests)
#include "test_translation_overlay.moc"
