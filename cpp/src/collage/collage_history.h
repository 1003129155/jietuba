#pragma once
#include "collage/collage_popup.h"
#include <QAbstractButton>
#include <QDateTime>
#include <QImage>
#include <QList>
#include <QSet>
#include <QString>
#include <QWidget>
#include <functional>

// 把剪贴板历史里最近的图片当作拼图的候选来源。
namespace jietuba::collage {

struct HistoryImage {
    qint64 id = 0;
    // 缩略图，只用来显示。
    QImage thumb;
    QDateTime when;
    QString source_app;
};

// recent 和 full 会在后台线程里调用，不能碰界面和设置；available 在界面线程里先问一次。
struct HistorySource {
    // 现在能不能读历史；没给就当能。
    std::function<bool()> available;
    // 最近的图片，新的在前，最多 limit 张；没有图片时为空。
    std::function<QList<HistoryImage>(int limit)> recent;
    // 一张的完整图片；取不到时返回空图。
    std::function<QImage(qint64 id)> full;
    bool ready() const { return recent && full && (!available || available()); }
};

// 默认来源：程序的剪贴板历史。剪贴板功能关着时 available 为假，不去打开数据库。
HistorySource clipboard_history_source();
}

namespace jietuba {
class PushButton;

// 一张剪贴板图片：点一下加进拼图，已经在拼图里的右下角打勾。
class CollageHistoryTile : public QAbstractButton {
    Q_OBJECT
public:
    CollageHistoryTile(const collage::HistoryImage &item, const QSize &size, QWidget *parent);
    qint64 id() const { return id_; }
    void set_added(bool added);
    bool added() const { return added_; }

protected:
    void paintEvent(QPaintEvent *event) override;
    void enterEvent(QEnterEvent *event) override;
    void leaveEvent(QEvent *event) override;

private:
    qint64 id_;
    QImage thumb_;
    bool added_ = false;
};

// 剪贴板图片的网格，新的在前。空状态和「+」的弹层各有一个。
class CollageHistoryGrid : public QWidget {
    Q_OBJECT
public:
    CollageHistoryGrid(int columns, const QSize &tile, QWidget *parent = nullptr);
    void set_items(const QList<collage::HistoryImage> &items);
    // 已经在拼图里的那些。
    void set_added(const QSet<qint64> &ids);
    // 最多显示几行，其余不显示；0 为不限。
    void set_max_rows(int rows);
    int row_height() const { return tile_.height() + spacing_; }
    int item_count() const { return int(tiles_.size()); }
    CollageHistoryTile *item_button(int index) const { return tiles_.value(index); }

signals:
    void chosen(qint64 id);

private:
    void arrange();
    int columns_;
    QSize tile_;
    int spacing_;
    int max_rows_ = 0;
    QList<qint64> ids_;
    QList<CollageHistoryTile *> tiles_;
};

// 「+」展开的弹层：剪贴板图片，下面「选择文件…」。可以连着点几张，点别处收起。
class CollageAddPopup : public CollagePopup {
    Q_OBJECT
public:
    explicit CollageAddPopup(QWidget *parent = nullptr);
    CollageHistoryGrid *grid() const { return grid_; }
    PushButton *files_button() const { return files_; }

signals:
    void files_requested();

private:
    CollageHistoryGrid *grid_;
    PushButton *files_;
};
}
