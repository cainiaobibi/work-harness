#include "ui/AgentStorePage.h"
#include "ui/CleanMenu.h"
#include "ui/Dialogs.h"
#include "ui/VectorIcons.h"

#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFrame>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QResizeEvent>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <functional>

namespace af {

namespace {

void clearStoreLayout(QLayout* lay) {
    if (!lay) return;
    while (QLayoutItem* it = lay->takeAt(0)) {
        if (QLayout* sub = it->layout()) {
            clearStoreLayout(sub);
            delete sub; // In Qt, QLayout IS the QLayoutItem — never delete `it` twice!
            continue;
        }
        if (QWidget* w = it->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete it;
    }
}

QString inferPersonalRole(const WorkflowRecord& wf) {
    if (wf.graph.nodes.size() >= 3) return QString("多节点 · %1 节点").arg(wf.graph.nodes.size());
    if (wf.graph.wires.empty()) return "草稿";
    return "单兵";
}

QString formatShortDate(const QString& iso) {
    if (iso.size() >= 10) return iso.left(10);
    return iso.isEmpty() ? QStringLiteral("刚刚") : iso;
}

QString formatPriceTag(int priceCents) {
    if (priceCents <= 0) return QStringLiteral("免费");
    return QString("¥%1").arg(static_cast<double>(priceCents) / 100.0, 0, 'f', 2);
}

QString formatPriceCheckout(int priceCents) {
    if (priceCents <= 0) return QStringLiteral("¥0.00（免费获取）");
    return QString("¥%1").arg(static_cast<double>(priceCents) / 100.0, 0, 'f', 2);
}

// Clean Boutique Order / Acquisition Confirmation Dialog (no direct use before acquiring!)
bool showStoreCheckoutDialog(const ThemePalette& th, const MarketplaceExpert& ex, QWidget* parent) {
    QDialog dlg(parent);
    dlg.setWindowTitle(ex.priceCents > 0 ? "确认购买智能体" : "确认获取智能体");
    dlg.setModal(true);
    dlg.setFixedWidth(410);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }")
                          .arg(th.dark ? QString("#181A22") : QString("#FFFFFF"), th.inkPrimary.name()));

    auto* vl = new QVBoxLayout(&dlg);
    vl->setContentsMargins(22, 20, 22, 18);
    vl->setSpacing(14);

    auto* title = new QLabel(ex.priceCents > 0 ? "确认购买并加入个人库" : "确认获取并加入个人库", &dlg);
    title->setStyleSheet(QString("font-size:16px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    vl->addWidget(title);

    auto* box = new QFrame(&dlg);
    box->setObjectName("checkoutSummaryBox");
    box->setStyleSheet(QString("#checkoutSummaryBox { background:%1; border:1px solid %2; border-radius:12px; }")
                           .arg(th.dark ? QString("#1F222D") : QString("#F6F7FA"),
                                th.dark ? QString("#2B3040") : QString("#E8EBF2")));
    auto* bl = new QVBoxLayout(box);
    bl->setContentsMargins(14, 12, 14, 12);
    bl->setSpacing(8);

    auto addRow = [&](const QString& k, const QString& v, bool highlight) {
        auto* row = new QHBoxLayout();
        auto* l1 = new QLabel(k, box);
        l1->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        auto* l2 = new QLabel(v, box);
        l2->setStyleSheet(QString("font-size:%1; font-weight:%2; color:%3; background:transparent;")
                              .arg(highlight ? "14px" : "12.5px",
                                   highlight ? "700" : "600",
                                   th.inkPrimary.name()));
        row->addWidget(l1);
        row->addStretch(1);
        row->addWidget(l2);
        bl->addLayout(row);
    };

    addRow("商品名称", ex.workflow.name, false);
    addRow("来源分区", ex.sourceType, false);
    addRow("拓扑规模", QString("%1 节点 · %2 连线").arg(ex.workflow.graph.nodes.size()).arg(ex.workflow.graph.wires.size()), false);

    auto* sep = new QFrame(box);
    sep->setFixedHeight(1);
    sep->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
    bl->addWidget(sep);

    addRow("应付金额", formatPriceCheckout(ex.priceCents), true);
    vl->addWidget(box);

    auto* tip = new QLabel("获取成功后将自动加入你的「个人智能体」库，随后可在个人库随时召唤对话或查看画布。", &dlg);
    tip->setWordWrap(true);
    tip->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
    vl->addWidget(tip);

    auto* btns = new QHBoxLayout();
    btns->setSpacing(9);
    btns->addStretch(1);

    auto* cancelBtn = new QPushButton("取消", &dlg);
    cancelBtn->setFixedHeight(34);
    cancelBtn->setCursor(Qt::PointingHandCursor);
    cancelBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:9px; padding:0 16px; font-size:12.5px; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name()));
    QObject::connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    auto* okBtn = new QPushButton(ex.priceCents > 0 ? QString("确认支付 %1").arg(formatPriceTag(ex.priceCents)) : "确认免费获取", &dlg);
    okBtn->setFixedHeight(34);
    okBtn->setCursor(Qt::PointingHandCursor);
    okBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 18px; font-size:12.5px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    QObject::connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);

    btns->addWidget(cancelBtn);
    btns->addWidget(okBtn);
    vl->addLayout(btns);

    return dlg.exec() == QDialog::Accepted;
}

QIcon makeSearchIcon(const QColor& color, int sizePx = 14) {
    const qreal dpr = 2.0;
    QPixmap pm(qRound(sizePx * dpr), qRound(sizePx * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const qreal s = sizePx;
    p.drawEllipse(QRectF(s * 0.16, s * 0.16, s * 0.50, s * 0.50));
    p.drawLine(QPointF(s * 0.60, s * 0.60), QPointF(s * 0.84, s * 0.84));
    return QIcon(pm);
}

void drawAspectFillPixmap(QPainter& p, const QRectF& dest, const QPixmap& pm, qreal anchorX = 0.5, qreal anchorY = 0.5) {
    if (pm.isNull() || dest.width() <= 0 || dest.height() <= 0) return;
    const qreal srcW = pm.width();
    const qreal srcH = pm.height();
    const qreal scale = qMax(dest.width() / srcW, dest.height() / srcH);
    const qreal cropW = dest.width() / scale;
    const qreal cropH = dest.height() / scale;
    const qreal sx = qBound(0.0, (srcW - cropW) * anchorX, srcW - cropW);
    const qreal sy = qBound(0.0, (srcH - cropH) * anchorY, srcH - cropH);
    p.drawPixmap(dest, pm, QRectF(sx, sy, cropW, cropH));
}

// Single-line pixel-accurate eliding label (zero clipped half-characters!)
class ElidedLabel : public QLabel {
public:
    explicit ElidedLabel(const QString& text, QWidget* parent = nullptr)
        : QLabel(parent), fullText_(text) {
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setMinimumWidth(0);
    }
    void setFullText(const QString& text) {
        fullText_ = text;
        update();
    }
    QSize sizeHint() const override {
        const QFontMetrics fm(font());
        return QSize(qMin(240, fm.horizontalAdvance(fullText_)), fm.height() + 2);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setFont(font());
        p.setPen(palette().color(QPalette::WindowText));
        const QString elided = fontMetrics().elidedText(fullText_, Qt::ElideRight, qMax(0, width() - 2));
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

private:
    QString fullText_;
};

// ==================== 1. Real Cover Banner (3D Pixmap OR Live Mini-Topology of Real Graph!) ====================
class RealCoverBanner : public QWidget {
public:
    RealCoverBanner(const QPixmap& coverPm,
                    const WorkflowGraph& graph,
                    const QColor& lightTint,
                    const QString& badgeText,
                    bool darkMode,
                    qreal topRadius,
                    QWidget* parent = nullptr)
        : QWidget(parent),
          pm_(coverPm),
          graph_(graph),
          lightTint_(lightTint),
          badgeText_(badgeText),
          dark_(darkMode),
          topRadius_(topRadius) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF r = QRectF(rect());
        QPainterPath clip;
        clip.moveTo(r.left(), r.bottom());
        clip.lineTo(r.left(), r.top() + topRadius_);
        clip.quadTo(r.left(), r.top(), r.left() + topRadius_, r.top());
        clip.lineTo(r.right() - topRadius_, r.top());
        clip.quadTo(r.right(), r.top(), r.right(), r.top() + topRadius_);
        clip.lineTo(r.right(), r.bottom());
        clip.closeSubpath();

        p.save();
        p.setClipPath(clip);

        if (!pm_.isNull()) {
            // Render real studio asset (e.g. cover_core.png for Default Agent)
            p.fillRect(r, lightTint_);
            drawAspectFillPixmap(p, r, pm_, 0.5, 0.45);
            if (dark_) {
                QLinearGradient vg(r.topLeft(), r.bottomLeft());
                vg.setColorAt(0.0, QColor(14, 16, 24, 18));
                vg.setColorAt(0.75, QColor(14, 16, 24, 28));
                vg.setColorAt(1.0, QColor(22, 24, 32, 98));
                p.fillRect(r, vg);
            }
        } else {
            // Render LIVE MINI-TOPOLOGY directly from real wf.graph.nodes & wf.graph.wires!
            paintLiveTopologyBackdrop(p, r);
        }

        // Frosted top-left role pill
        if (!badgeText_.isEmpty()) {
            QFont f = font();
            f.setPixelSize(11);
            f.setWeight(QFont::Medium);
            p.setFont(f);
            const QFontMetrics fm(f);
            const int tw = fm.horizontalAdvance(badgeText_);
            const QRectF pill(10.0, 10.0, tw + 18.0, 22.0);

            p.setPen(QPen(dark_ ? QColor(255, 255, 255, 26) : QColor(255, 255, 255, 210), 1.0));
            p.setBrush(dark_ ? QColor(16, 18, 26, 195) : QColor(255, 255, 255, 224));
            p.drawRoundedRect(pill, 11.0, 11.0);

            p.setPen(dark_ ? QColor("#ECEEF4") : QColor("#374151"));
            p.drawText(pill, Qt::AlignCenter, badgeText_);
        }
        p.restore();

        p.setPen(QPen(dark_ ? QColor(255, 255, 255, 14) : QColor(0, 0, 0, 10), 1.0));
        p.drawLine(QPointF(r.left(), r.bottom() - 0.5), QPointF(r.right(), r.bottom() - 0.5));
    }

private:
    void paintLiveTopologyBackdrop(QPainter& p, const QRectF& r) const {
        QLinearGradient bg(r.topLeft(), r.bottomRight());
        if (dark_) {
            bg.setColorAt(0.0, QColor("#181C26"));
            bg.setColorAt(1.0, QColor("#1F2330"));
        } else {
            bg.setColorAt(0.0, lightTint_);
            bg.setColorAt(1.0, lightTint_.lighter(103));
        }
        p.fillRect(r, bg);

        // Subtle tactile studio dot grid
        p.setPen(Qt::NoPen);
        p.setBrush(dark_ ? QColor(255, 255, 255, 18) : QColor(15, 23, 42, 18));
        constexpr qreal step = 16.0;
        for (qreal y = 12.0; y < r.height(); y += step) {
            for (qreal x = 12.0; x < r.width(); x += step) {
                p.drawEllipse(QPointF(x, y), 0.9, 0.9);
            }
        }

        if (graph_.nodes.empty()) return;

        // Compute bounding box of real nodes
        qreal minX = 1e9, minY = 1e9, maxX = -1e9, maxY = -1e9;
        for (const auto& n : graph_.nodes) {
            minX = qMin(minX, n.position.x());
            minY = qMin(minY, n.position.y());
            maxX = qMax(maxX, n.position.x() + 180.0);
            maxY = qMax(maxY, n.position.y() + 72.0);
        }
        const qreal spanX = qMax(180.0, maxX - minX);
        const qreal spanY = qMax(80.0, maxY - minY);

        const QRectF safe = r.adjusted(18.0, 34.0, -18.0, -14.0);
        const qreal scale = qMin(safe.width() / spanX, safe.height() / spanY);
        const qreal drawnW = spanX * scale;
        const qreal drawnH = spanY * scale;
        const qreal offX = safe.left() + (safe.width() - drawnW) * 0.5;
        const qreal offY = safe.top() + (safe.height() - drawnH) * 0.5;

        const qreal chipW = qBound(48.0, 152.0 * scale, 88.0);
        const qreal chipH = qBound(22.0, 56.0 * scale, 30.0);

        QHash<QString, QRectF> nodeRects;
        for (const auto& n : graph_.nodes) {
            const qreal cx = offX + ((n.position.x() + 90.0) - minX) * scale;
            const qreal cy = offY + ((n.position.y() + 36.0) - minY) * scale;
            nodeRects.insert(n.id, QRectF(cx - chipW * 0.5, cy - chipH * 0.5, chipW, chipH));
        }

        // Draw real bezier wires
        QPen wirePen(dark_ ? QColor("#56607A") : QColor("#94A3B8"), 1.35, Qt::SolidLine, Qt::RoundCap);
        p.setPen(wirePen);
        p.setBrush(Qt::NoBrush);
        for (const auto& w : graph_.wires) {
            if (!nodeRects.contains(w.sourceNodeId) || !nodeRects.contains(w.targetNodeId)) continue;
            const QRectF a = nodeRects.value(w.sourceNodeId);
            const QRectF b = nodeRects.value(w.targetNodeId);
            const QPointF p1(a.center().x(), a.center().y());
            const QPointF p2(b.center().x(), b.center().y());
            const qreal dx = qMax(18.0, std::abs(p2.x() - p1.x()) * 0.45);
            QPainterPath path(p1);
            path.cubicTo(QPointF(p1.x() + dx, p1.y()), QPointF(p2.x() - dx, p2.y()), p2);
            p.drawPath(path);
        }

        // Draw real miniature node chips
        QFont nf = font();
        nf.setPixelSize(9);
        nf.setWeight(QFont::DemiBold);
        p.setFont(nf);
        const QFontMetrics nfm(nf);

        for (const auto& n : graph_.nodes) {
            const QRectF nr = nodeRects.value(n.id);
            const bool isOrch = (n.type == NodeType::Orchestrator);

            // Soft micro-shadow
            p.setPen(Qt::NoPen);
            p.setBrush(dark_ ? QColor(0, 0, 0, 55) : QColor(15, 23, 42, 16));
            p.drawRoundedRect(nr.adjusted(0, 1.5, 0, 2.0), 7.0, 7.0);

            p.setBrush(isOrch ? (dark_ ? QColor("#2B3148") : QColor("#18191C"))
                              : (dark_ ? QColor("#232736") : QColor("#FFFFFF")));
            p.setPen(QPen(isOrch ? (dark_ ? QColor("#525D82") : QColor("#18191C"))
                                 : (dark_ ? QColor("#353C52") : QColor("#DCE2EC")), 1.0));
            p.drawRoundedRect(nr, 7.0, 7.0);

            const QColor fg = isOrch ? QColor("#FFFFFF") : (dark_ ? QColor("#E5E7EB") : QColor("#1F2937"));
            const QRectF iconR(nr.left() + 5.0, nr.center().y() - 5.0, 10.0, 10.0);
            paintVectorIcon(&p, nodeTypeIconId(n.type), iconR, fg, 1.45);

            const QRectF txtR = nr.adjusted(18.0, 0, -4.0, 0);
            p.setPen(fg);
            p.drawText(txtR, Qt::AlignLeft | Qt::AlignVCenter, nfm.elidedText(n.label, Qt::ElideRight, qRound(txtR.width())));
        }
    }

    QPixmap pm_;
    WorkflowGraph graph_;
    QColor lightTint_;
    QString badgeText_;
    bool dark_ = false;
    qreal topRadius_ = 14.0;
};

// ==================== 2. Tactile Boutique Card Container ====================
class BoutiqueCardFrame : public QFrame {
public:
    BoutiqueCardFrame(const ThemePalette& theme, bool activeHighlight, std::function<void()> onClick, QWidget* parent = nullptr)
        : QFrame(parent), theme_(theme), active_(activeHighlight), onClick_(std::move(onClick)) {
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void enterEvent(QEnterEvent* e) override { hovered_ = true; update(); QFrame::enterEvent(e); }
    void leaveEvent(QEvent* e) override { hovered_ = false; update(); QFrame::leaveEvent(e); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick_) onClick_();
        QFrame::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF cardRect = QRectF(rect()).adjusted(2.5, 2.5, -2.5, -3.5);
        constexpr qreal kR = 15.0;

        if (!theme_.dark) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(15, 23, 42, hovered_ ? 13 : 6));
            p.drawRoundedRect(cardRect.adjusted(-1.0, 2.0, 1.0, 3.0), kR + 1.0, kR + 1.0);
            p.setBrush(QColor(15, 23, 42, hovered_ ? 8 : 4));
            p.drawRoundedRect(cardRect.adjusted(-2.0, 3.0, 2.0, 4.0), kR + 2.0, kR + 2.0);
        }

        const QColor fill = theme_.dark
                                ? (hovered_ ? QColor("#1D202A") : QColor("#161820"))
                                : QColor("#FFFFFF");
        const QColor border = active_
                                  ? (theme_.dark ? QColor("#7C85A2") : QColor("#18191C"))
                                  : (hovered_
                                         ? (theme_.dark ? QColor("#3A4054") : QColor("#CBD2E0"))
                                         : (theme_.dark ? QColor("#252936") : QColor("#E9ECF2")));

        p.setBrush(fill);
        p.setPen(QPen(border, active_ ? 1.4 : 1.0));
        p.drawRoundedRect(cardRect, kR, kR);
    }

private:
    ThemePalette theme_;
    bool active_ = false;
    bool hovered_ = false;
    std::function<void()> onClick_;
};

// ==================== 3. Real Flagship Hero Banner (Default Core Loop + cover_core.png) ====================
class FlagshipHeroBanner : public QWidget {
public:
    FlagshipHeroBanner(const QPixmap& corePm,
                       const ThemePalette& theme,
                       std::function<void()> onCardClick,
                       QWidget* parent = nullptr)
        : QWidget(parent), corePm_(corePm), theme_(theme), onClick_(std::move(onCardClick)) {
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void enterEvent(QEnterEvent* e) override { hovered_ = true; update(); QWidget::enterEvent(e); }
    void leaveEvent(QEvent* e) override { hovered_ = false; update(); QWidget::leaveEvent(e); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick_) onClick_();
        QWidget::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF cardRect = QRectF(rect()).adjusted(2.5, 2.5, -2.5, -3.5);
        constexpr qreal kR = 18.0;

        if (!theme_.dark) {
            p.setPen(Qt::NoPen);
            p.setBrush(QColor(25, 48, 92, hovered_ ? 13 : 7));
            p.drawRoundedRect(cardRect.adjusted(-1.0, 2.5, 1.0, 3.5), kR + 1.0, kR + 1.0);
        }

        QPainterPath clip;
        clip.addRoundedRect(cardRect, kR, kR);
        p.save();
        p.setClipPath(clip);

        QLinearGradient base(cardRect.topLeft(), cardRect.bottomRight());
        if (theme_.dark) {
            base.setColorAt(0.0, QColor("#151B28"));
            base.setColorAt(0.55, QColor("#192235"));
            base.setColorAt(1.0, QColor("#1C2840"));
        } else {
            base.setColorAt(0.0, QColor("#ECF5FE"));
            base.setColorAt(0.55, QColor("#E2EFFD"));
            base.setColorAt(1.0, QColor("#D7E8FC"));
        }
        p.fillRect(cardRect, base);

        if (!corePm_.isNull()) {
            // Position the luminous frosted-glass 3D core cleanly on the right 52%
            const QRectF artRect(cardRect.left() + cardRect.width() * 0.48,
                                 cardRect.top(),
                                 cardRect.width() * 0.52,
                                 cardRect.height());
            drawAspectFillPixmap(p, artRect, corePm_, 0.50, 0.48);

            // Single continuous full-width horizontal gradient fade (ZERO vertical seam!)
            QLinearGradient blend(artRect.left() - 8.0, 0.0, cardRect.right(), 0.0);
            if (theme_.dark) {
                blend.setColorAt(0.00, QColor(21, 27, 40, 255));
                blend.setColorAt(0.18, QColor(22, 29, 44, 215));
                blend.setColorAt(0.45, QColor(22, 29, 44, 92));
                blend.setColorAt(1.00, QColor(22, 29, 44, 68));
            } else {
                blend.setColorAt(0.00, QColor(230, 242, 253, 255));
                blend.setColorAt(0.22, QColor(226, 239, 253, 180));
                blend.setColorAt(0.45, QColor(226, 239, 253, 0));
                blend.setColorAt(1.00, QColor(226, 239, 253, 0));
            }
            p.fillRect(QRectF(artRect.left() - 8.0, artRect.top(), cardRect.right() - (artRect.left() - 8.0), artRect.height()), blend);
        }
        p.restore();

        const QColor border = theme_.dark
                                  ? (hovered_ ? QColor("#3A4866") : QColor("#253047"))
                                  : (hovered_ ? QColor("#BDD7F7") : QColor("#D5E5F8"));
        p.setPen(QPen(border, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(clip);
    }

private:
    QPixmap corePm_;
    ThemePalette theme_;
    bool hovered_ = false;
    std::function<void()> onClick_;
};

// ==================== 4. Clickable Real Stat Row ====================
class QuietStatRow : public QFrame {
public:
    QuietStatRow(const ThemePalette& theme, std::function<void()> onClick, QWidget* parent = nullptr)
        : QFrame(parent), theme_(theme), onClick_(std::move(onClick)) {
        if (onClick_) setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void enterEvent(QEnterEvent* e) override { hovered_ = true; update(); QFrame::enterEvent(e); }
    void leaveEvent(QEvent* e) override { hovered_ = false; update(); QFrame::leaveEvent(e); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick_) onClick_();
        QFrame::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        if (!hovered_ || !onClick_) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(theme_.dark ? QColor(255, 255, 255, 12) : QColor(15, 23, 42, 9));
        p.drawRoundedRect(QRectF(rect()), 9.0, 9.0);
    }

private:
    ThemePalette theme_;
    bool hovered_ = false;
    std::function<void()> onClick_;
};

} // namespace

// ==================== 5. Centered Detail Modal Overlay ====================
class StoreDetailModalOverlay : public QWidget {
public:
    explicit StoreDetailModalOverlay(std::function<void()> onDismiss, QWidget* parent = nullptr)
        : QWidget(parent), onDismiss_(std::move(onDismiss)) {
        setAttribute(Qt::WA_StyledBackground, false);
        cardBox_ = new QFrame(this);
        cardBox_->setObjectName("storeModalCard");
        cardLay_ = new QVBoxLayout(cardBox_);
        cardLay_->setContentsMargins(0, 0, 0, 0);
        cardLay_->setSpacing(0);
    }

    QFrame* cardBox() const { return cardBox_; }
    QVBoxLayout* cardLayout() const { return cardLay_; }

    void setTheme(const ThemePalette& th) {
        theme_ = th;
        cardBox_->setStyleSheet(QString(
            "#storeModalCard { background:%1; border:1px solid %2; border-radius:20px; }"
        ).arg(th.dark ? QString("#181A22") : QString("#FFFFFF"),
              th.dark ? QColor("#2D3140").name() : QColor("#E4E7EE").name()));
        update();
    }

    void layoutModalGeometry() {
        const int W = width();
        const int H = height();
        if (W <= 0 || H <= 0) return;
        const int mw = qMin(560, qMax(360, W - 48));
        const int mh = qMin(640, qMax(360, H - 48));
        cardBox_->setGeometry((W - mw) / 2, (H - mh) / 2, mw, mh);
    }

protected:
    void resizeEvent(QResizeEvent* e) override { QWidget::resizeEvent(e); layoutModalGeometry(); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && !cardBox_->geometry().contains(e->pos()) && onDismiss_) onDismiss_();
        QWidget::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.fillRect(rect(), theme_.dark ? QColor(6, 8, 13, 178) : QColor(15, 23, 42, 102));

        const QRectF cr = QRectF(cardBox_->geometry());
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 4; ++i) {
            const qreal exp = (4 - i) * 4.5;
            const int alpha = theme_.dark ? (14 + i * 10) : (6 + i * 5);
            p.setBrush(QColor(0, 0, 0, alpha));
            p.drawRoundedRect(cr.adjusted(-exp, -exp + 6.0, exp, exp + 10.0), 20.0 + exp * 0.4, 20.0 + exp * 0.4);
        }
    }

private:
    ThemePalette theme_ = darkTheme();
    std::function<void()> onDismiss_;
    QFrame* cardBox_ = nullptr;
    QVBoxLayout* cardLay_ = nullptr;
};

// ==================== AgentStorePage Implementation ====================
AgentStorePage::AgentStorePage(Storage* storage, const QString& dataDir, QWidget* parent)
    : QWidget(parent), storage_(storage), dataDir_(dataDir) {
    setObjectName("agentStorePage");
    setAttribute(Qt::WA_StyledBackground, true);
    setFocusPolicy(Qt::StrongFocus);

    storeCatalog_ = marketplaceExperts();

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // 1. Sticky Top Minimalist Header Bar (Explicit 商城 vs 个人 Separation!)
    headerBar_ = new QWidget(this);
    headerBar_->setObjectName("storeHeaderBar");
    headerBar_->setAttribute(Qt::WA_StyledBackground, true);
    auto* topRow = new QHBoxLayout(headerBar_);
    topRow->setContentsMargins(24, 11, 24, 11);
    topRow->setSpacing(16);

    auto* tabRow = new QHBoxLayout();
    tabRow->setContentsMargins(0, 0, 0, 0);
    tabRow->setSpacing(20);
    tabStoreBtn_ = new QPushButton("智能体商城", headerBar_);
    tabPersonalBtn_ = new QPushButton("个人智能体", headerBar_);
    for (auto* tb : {tabStoreBtn_, tabPersonalBtn_}) {
        tb->setCursor(Qt::PointingHandCursor);
        tb->setFixedHeight(32);
        tabRow->addWidget(tb);
    }
    connect(tabStoreBtn_, &QPushButton::clicked, this, [this]() {
        activeTab_ = StoreTab::CommercialStore;
        rebuildTopTabs();
        rebuildMainContent();
    });
    connect(tabPersonalBtn_, &QPushButton::clicked, this, [this]() {
        activeTab_ = StoreTab::PersonalLibrary;
        rebuildTopTabs();
        rebuildMainContent();
    });
    topRow->addLayout(tabRow);
    topRow->addStretch(1);

    searchEd_ = new QLineEdit(headerBar_);
    searchEd_->setFixedHeight(34);
    searchEd_->setMinimumWidth(220);
    searchEd_->setMaximumWidth(340);
    searchEd_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    searchEd_->setPlaceholderText("搜索真实智能体名称、节点或简介…");
    searchEd_->setClearButtonEnabled(true);
    searchIconAct_ = searchEd_->addAction(makeSearchIcon(theme_.inkMuted, 14), QLineEdit::LeadingPosition);
    connect(searchEd_, &QLineEdit::textChanged, this, [this]() { rebuildMainContent(); });
    topRow->addWidget(searchEd_, 2);
    topRow->addStretch(1);

    backBtn_ = new QPushButton("返回对话", headerBar_);
    backBtn_->setFixedHeight(32);
    backBtn_->setCursor(Qt::PointingHandCursor);
    connect(backBtn_, &QPushButton::clicked, this, &AgentStorePage::backToChatRequested);
    topRow->addWidget(backBtn_);

    createBtn_ = new QPushButton("  新建智能体", headerBar_);
    createBtn_->setFixedHeight(32);
    createBtn_->setCursor(Qt::PointingHandCursor);
    connect(createBtn_, &QPushButton::clicked, this, [this]() { showCreatePersonalMenu(createBtn_); });
    topRow->addWidget(createBtn_);

    root->addWidget(headerBar_);

    // 2. Scrollable Boutique Gallery
    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    pageHost_ = new QWidget(scrollArea_);
    auto* phl = new QHBoxLayout(pageHost_);
    phl->setContentsMargins(24, 20, 24, 42);
    phl->setSpacing(0);
    phl->addStretch(1);

    centerWrap_ = new QWidget(pageHost_);
    centerWrap_->setMaximumWidth(1160);
    centerWrap_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    contentLay_ = new QVBoxLayout(centerWrap_);
    contentLay_->setContentsMargins(0, 0, 0, 0);
    contentLay_->setSpacing(18);

    phl->addWidget(centerWrap_, 100);
    phl->addStretch(1);
    scrollArea_->setWidget(pageHost_);
    root->addWidget(scrollArea_, 1);

    // 3. Centered Detail Modal Overlay
    detailOverlay_ = new StoreDetailModalOverlay([this]() { closeDetailModal(); }, this);
    detailOverlay_->setVisible(false);

    loadAcquiredStoreIds();
    refreshRealUsageStats();
    applyThemeStyles();
    rebuildTopTabs();
    rebuildMainContent();
}

void AgentStorePage::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    rebuildTopTabs();
    rebuildMainContent();
    if (detailOverlay_ && detailOverlay_->isVisible()) {
        openDetailModal(activeDetail_);
    }
}

void AgentStorePage::refreshStore(const QString& activeThreadWorkflowId) {
    activeThreadWorkflowId_ = activeThreadWorkflowId;
    personalAgents_.clear();
    if (storage_) {
        personalAgents_ = storage_->listWorkflows();
    }
    storeCatalog_ = marketplaceExperts();
    loadAcquiredStoreIds();
    refreshRealUsageStats();
    rebuildTopTabs();
    rebuildMainContent();
}

void AgentStorePage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    positionDetailModal();
    const int avail = width() - 56;
    const int cols = (avail >= 960) ? 4 : ((avail >= 690) ? 3 : ((avail >= 450) ? 2 : 1));
    if (cols != lastGridCols_) {
        lastGridCols_ = cols;
        rebuildMainContent();
    }
}

void AgentStorePage::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape && detailOverlay_ && detailOverlay_->isVisible()) {
        closeDetailModal();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void AgentStorePage::positionDetailModal() {
    if (!detailOverlay_) return;
    detailOverlay_->setGeometry(rect());
    detailOverlay_->layoutModalGeometry();
    if (detailOverlay_->isVisible()) detailOverlay_->raise();
}

QPixmap AgentStorePage::loadStoreAsset(const QString& filename) {
    if (filename.isEmpty()) return {};
    if (assetCache_.contains(filename)) return assetCache_.value(filename);

    const QString appDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        QDir(appDir).filePath("assets/store/" + filename),
        QDir(appDir).filePath("../assets/store/" + filename),
        QDir::current().filePath("assets/store/" + filename),
        QDir(dataDir_).filePath("../assets/store/" + filename)
    };
    QPixmap pm;
    for (const QString& p : candidates) {
        if (QFileInfo::exists(p) && pm.load(p)) break;
    }
    assetCache_.insert(filename, pm);
    return pm;
}

void AgentStorePage::refreshRealUsageStats() {
    threadCountMap_.clear();
    runCountMap_.clear();
    defaultAgentThreadCount_ = 0;
    defaultAgentRunCount_ = 0;
    if (!storage_) return;

    const auto threads = storage_->listThreads();
    for (const auto& t : threads) {
        if (t.workflowId.isEmpty() || t.workflowId == "builtin_default_agent") {
            ++defaultAgentThreadCount_;
        } else {
            threadCountMap_[t.workflowId] = threadCountMap_.value(t.workflowId, 0) + 1;
        }
    }
    const auto runs = storage_->listRuns({}, 300);
    for (const auto& r : runs) {
        if (r.workflowId.isEmpty() || r.workflowId == "builtin_default_agent") {
            ++defaultAgentRunCount_;
        } else {
            runCountMap_[r.workflowId] = runCountMap_.value(r.workflowId, 0) + 1;
        }
    }
}

int AgentStorePage::threadCountFor(const QString& workflowId, bool isBuiltIn) const {
    return isBuiltIn ? defaultAgentThreadCount_ : threadCountMap_.value(workflowId, 0);
}

int AgentStorePage::runCountFor(const QString& workflowId, bool isBuiltIn) const {
    return isBuiltIn ? defaultAgentRunCount_ : runCountMap_.value(workflowId, 0);
}

void AgentStorePage::applyThemeStyles() {
    const auto& th = theme_;
    const QString pageBg = th.dark ? "#0F1116" : "#F5F6F8";
    const QString hdrBg  = th.dark ? "#13161D" : "#FFFFFF";
    const QString hdrBdr = th.dark ? "#222633" : "#ECEEF2";

    setStyleSheet(QString("#agentStorePage { background:%1; }").arg(pageBg));
    headerBar_->setStyleSheet(QString("#storeHeaderBar { background:%1; border-bottom:1px solid %2; }").arg(hdrBg, hdrBdr));
    scrollArea_->setStyleSheet(QString("QScrollArea { background:%1; border:none; }").arg(pageBg));
    pageHost_->setStyleSheet(QString("background:%1;").arg(pageBg));
    centerWrap_->setStyleSheet("background: transparent;");

    searchEd_->setStyleSheet(QString(
        "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:17px; padding:0 12px 0 6px; font-size:12.5px; }"
        "QLineEdit:focus { background:%4; border-color:%5; }"
    ).arg(th.dark ? QString("#1B1E28") : QString("#F2F3F5"),
          th.inkPrimary.name(),
          th.dark ? QString("#272B38") : QString("#E8EBF0"),
          th.dark ? QString("#1E222E") : QString("#FFFFFF"),
          th.borderStrong.name()));
    if (searchIconAct_) searchIconAct_->setIcon(makeSearchIcon(th.inkMuted, 14));

    backBtn_->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:9px; padding:0 12px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%3; color:%4; border-color:%5; }"
    ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name(), th.borderHover.name()));

    createBtn_->setIcon(renderVectorIcon(IconId::Plus, th.primaryBtnFg, 13));
    createBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 14px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));

    if (detailOverlay_) detailOverlay_->setTheme(th);
}

void AgentStorePage::rebuildTopTabs() {
    const auto& th = theme_;
    int ownedStoreBuiltIns = 0;
    for (const auto& ex : storeCatalog_) {
        if (ex.isBuiltIn && isStoreItemAcquired(ex.workflow.id)) ++ownedStoreBuiltIns;
    }
    tabStoreBtn_->setText(QString("智能体商城 (%1)").arg(storeCatalog_.size()));
    tabPersonalBtn_->setText(QString("个人智能体 (%1)").arg(personalAgents_.size() + ownedStoreBuiltIns));

    auto styleTab = [&](QPushButton* btn, bool active) {
        btn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:none; border-bottom:2px solid %2; padding:0 2px 4px 2px; font-size:13.5px; font-weight:%3; }"
            "QPushButton:hover { color:%4; }"
        ).arg(active ? th.inkPrimary.name() : th.inkSecondary.name(),
              active ? th.inkPrimary.name() : QString("transparent"),
              active ? "700" : "500",
              th.inkPrimary.name()));
    };
    styleTab(tabStoreBtn_,    activeTab_ == StoreTab::CommercialStore);
    styleTab(tabPersonalBtn_, activeTab_ == StoreTab::PersonalLibrary);
}

void AgentStorePage::rebuildMainContent() {
    clearStoreLayout(contentLay_);
    if (activeTab_ == StoreTab::CommercialStore) {
        buildCommercialStoreView();
    } else {
        buildPersonalLibraryView();
    }
    contentLay_->addStretch(1);
}

// ==================== TAB 1: 智能体商城 (商的 — 100% Real Data Only) ====================
QWidget* AgentStorePage::createCommercialHeroStage() {
    const auto& th = theme_;
    auto* stage = new QWidget(centerWrap_);
    stage->setStyleSheet("background: transparent;");
    auto* hl = new QHBoxLayout(stage);
    hl->setContentsMargins(0, 0, 0, 0);
    hl->setSpacing(14);

    // Built-in official agent is always index 0
    const MarketplaceExpert& defEx = storeCatalog_.front();
    const bool defAcquired = isStoreItemAcquired(defEx.workflow.id);
    DetailTarget defTarget;
    defTarget.isStoreItem = true;
    defTarget.isBuiltIn = true;
    defTarget.workflow = defEx.workflow;
    defTarget.sourceType = defEx.sourceType;
    defTarget.roleType = defEx.roleType;
    defTarget.coverAsset = defEx.coverAsset;
    defTarget.pastelTintHex = defEx.pastelTintHex;
    defTarget.priceCents = defEx.priceCents;
    defTarget.isAcquired = defAcquired;
    defTarget.threadCount = defaultAgentThreadCount_;
    defTarget.runCount = defaultAgentRunCount_;
    defTarget.tags = defEx.tags;

    // LEFT (65%): Real Official Built-In Flagship Hero Banner (Commerce-Gated!)
    auto* heroBanner = new FlagshipHeroBanner(
        loadStoreAsset(defEx.coverAsset),
        th,
        [this, defTarget]() { openDetailModal(defTarget); },
        stage);
    heroBanner->setFixedHeight(216);

    auto* hbLay = new QHBoxLayout(heroBanner);
    hbLay->setContentsMargins(28, 22, 22, 22);
    hbLay->setSpacing(0);

    auto* leftCol = new QVBoxLayout();
    leftCol->setContentsMargins(0, 0, 0, 0);
    leftCol->setSpacing(9);

    auto* eyebrow = new QLabel(QString("官方内置旗舰 · %1 · %2 节点")
                                   .arg(formatPriceTag(defEx.priceCents))
                                   .arg(defEx.workflow.graph.nodes.size()), heroBanner);
    eyebrow->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    eyebrow->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    eyebrow->setStyleSheet(QString(
        "font-size:11px; font-weight:600; color:%1; background:%2; border:1px solid %3; border-radius:11px; padding:3px 11px;"
    ).arg(th.dark ? QString("#BFDBFE") : QString("#1E3A5F"),
          th.dark ? QString("rgba(255,255,255,0.10)") : QString("rgba(255,255,255,0.84)"),
          th.dark ? QString("rgba(255,255,255,0.16)") : QString("rgba(255,255,255,0.95)")));
    leftCol->addWidget(eyebrow);

    auto* hTitle = new QLabel(defEx.workflow.name, heroBanner);
    hTitle->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    hTitle->setStyleSheet(QString("font-size:25px; font-weight:800; color:%1; background:transparent;")
                              .arg(th.dark ? QString("#F9FAFB") : QString("#111318")));
    leftCol->addWidget(hTitle);

    auto* hSub = new QLabel("上下文自管理 · 两阶段残差压缩 · 15 项原生工具（含联网搜索）· 热池 AI 浏览器", heroBanner);
    hSub->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    hSub->setStyleSheet(QString("font-size:12.5px; color:%1; background:transparent;")
                            .arg(th.dark ? QString("#B8C4D8") : QString("#475467")));
    leftCol->addWidget(hSub);

    leftCol->addStretch(1);

    auto* ctaRow = new QHBoxLayout();
    ctaRow->setContentsMargins(0, 2, 0, 0);
    ctaRow->setSpacing(14);

    if (!defAcquired) {
        auto* buyBtn = new QPushButton(defEx.priceCents > 0
                                           ? QString("立即购买 · %1").arg(formatPriceTag(defEx.priceCents))
                                           : QString("免费获取并加入个人库"),
                                       heroBanner);
        buyBtn->setFixedHeight(35);
        buyBtn->setCursor(Qt::PointingHandCursor);
        buyBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 18px; font-size:13px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.dark ? QString("#F3F4F6") : QString("#18191C"),
              th.dark ? QString("#111318") : QString("#FFFFFF"),
              th.dark ? QString("#FFFFFF") : QString("#2B2D33")));
        connect(buyBtn, &QPushButton::clicked, this, [this, defEx]() { acquireStoreItem(defEx); });
        ctaRow->addWidget(buyBtn);

        auto* detailBtn = new QPushButton("查看商品详情  →", heroBanner);
        detailBtn->setFixedHeight(35);
        detailBtn->setCursor(Qt::PointingHandCursor);
        detailBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:none; padding:0 6px; font-size:12.5px; font-weight:600; }"
            "QPushButton:hover { color:%2; }"
        ).arg(th.dark ? QString("#D5DCED") : QString("#2D3340"),
              th.dark ? QString("#FFFFFF") : QString("#111318")));
        connect(detailBtn, &QPushButton::clicked, this, [this, defTarget]() { openDetailModal(defTarget); });
        ctaRow->addWidget(detailBtn);
    } else {
        auto* goMineBtn = new QPushButton("前往个人库使用  →", heroBanner);
        goMineBtn->setFixedHeight(35);
        goMineBtn->setCursor(Qt::PointingHandCursor);
        goMineBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 18px; font-size:13px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.dark ? QString("#F3F4F6") : QString("#18191C"),
              th.dark ? QString("#111318") : QString("#FFFFFF"),
              th.dark ? QString("#FFFFFF") : QString("#2B2D33")));
        connect(goMineBtn, &QPushButton::clicked, this, [this]() {
            activeTab_ = StoreTab::PersonalLibrary;
            rebuildTopTabs();
            rebuildMainContent();
        });
        ctaRow->addWidget(goMineBtn);

        auto* ownedTag = new QLabel("已加入个人库", heroBanner);
        ownedTag->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        ownedTag->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;")
                                    .arg(th.dark ? QString("#6EE7B7") : QString("#059669")));
        ctaRow->addWidget(ownedTag);
    }
    ctaRow->addStretch(1);
    leftCol->addLayout(ctaRow);

    hbLay->addLayout(leftCol, 58);
    hbLay->addStretch(42);
    hl->addWidget(heroBanner, 19);

    // RIGHT (35%): Clean Real Usage Summary Card
    auto* infoCard = new QFrame(stage);
    infoCard->setObjectName("storeOverviewCard");
    infoCard->setFixedHeight(216);
    infoCard->setStyleSheet(QString(
        "#storeOverviewCard { background:%1; border:1px solid %2; border-radius:18px; }"
    ).arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
          th.dark ? QString("#252936") : QString("#E9ECF2")));

    auto* icl = new QVBoxLayout(infoCard);
    icl->setContentsMargins(18, 15, 16, 15);
    icl->setSpacing(7);

    auto* hdr = new QHBoxLayout();
    auto* hLbl = new QLabel("我的智能体概览", infoCard);
    hLbl->setStyleSheet(QString("font-size:14.5px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    hdr->addWidget(hLbl);
    hdr->addStretch(1);
    icl->addLayout(hdr);

    auto addStatRow = [&](const QString& label, const QString& value, std::function<void()> onClick) {
        auto* rw = new QuietStatRow(th, std::move(onClick), infoCard);
        rw->setFixedHeight(34);
        auto* rl = new QHBoxLayout(rw);
        rl->setContentsMargins(6, 0, 6, 0);
        auto* l1 = new QLabel(label, rw);
        l1->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        l1->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        auto* l2 = new QLabel(value, rw);
        l2->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        l2->setStyleSheet(QString("font-size:12.5px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        rl->addWidget(l1);
        rl->addStretch(1);
        rl->addWidget(l2);
        icl->addWidget(rw);
    };

    int ownedCount = static_cast<int>(personalAgents_.size());
    for (const auto& ex : storeCatalog_) {
        if (ex.isBuiltIn && isStoreItemAcquired(ex.workflow.id)) ++ownedCount;
    }

    addStatRow("商城在售商品", QString("%1 件").arg(storeCatalog_.size()), nullptr);
    addStatRow("个人库已拥有", QString("%1 个  →").arg(ownedCount), [this]() {
        activeTab_ = StoreTab::PersonalLibrary;
        rebuildTopTabs();
        rebuildMainContent();
    });
    addStatRow("已获取商城商品", QString("%1 件").arg(acquiredStoreIds_.size()), nullptr);

    icl->addStretch(1);

    auto* goPersonalBtn = new QPushButton("管理我的个人智能体  →", infoCard);
    goPersonalBtn->setFixedHeight(31);
    goPersonalBtn->setCursor(Qt::PointingHandCursor);
    goPersonalBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 12px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.dark ? QString("#1E212C") : QString("#F7F8FA"),
          th.inkPrimary.name(),
          th.dark ? QString("#2E3344") : QString("#E3E6EE"),
          th.surfaceHover.name(),
          th.borderHover.name()));
    connect(goPersonalBtn, &QPushButton::clicked, this, [this]() {
        activeTab_ = StoreTab::PersonalLibrary;
        rebuildTopTabs();
        rebuildMainContent();
    });
    icl->addWidget(goPersonalBtn);

    hl->addWidget(infoCard, 10);
    return stage;
}

void AgentStorePage::buildCommercialStoreView() {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();

    if (q.isEmpty() && !storeCatalog_.empty()) {
        contentLay_->addWidget(createCommercialHeroStage());
    }

    auto* secRow = new QHBoxLayout();
    secRow->setContentsMargins(2, 2, 2, 0);
    secRow->setSpacing(8);
    auto* secTitle = new QLabel("商城精选", centerWrap_);
    secTitle->setStyleSheet(QString("font-size:15px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    secRow->addWidget(secTitle);
    secRow->addStretch(1);
    contentLay_->addLayout(secRow);

    std::vector<const MarketplaceExpert*> items;
    for (const auto& ex : storeCatalog_) {
        if (!q.isEmpty()) {
            const QString hay = (ex.workflow.name + " " + ex.workflow.description + " " + ex.sourceType + " " + ex.tags.join(" ")).toLower();
            if (!hay.contains(q)) continue;
        }
        items.push_back(&ex);
    }

    const int cols = qMax(1, lastGridCols_);
    auto* gridHost = new QWidget(centerWrap_);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(14);
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    size_t idx = 0;
    for (const auto* ex : items) {
        grid->addWidget(createStoreCard(*ex), static_cast<int>(idx) / cols, static_cast<int>(idx) % cols);
        ++idx;
    }

    if (idx == 0) {
        auto* empty = new QLabel("商城中没有找到匹配的智能体。", gridHost);
        empty->setAlignment(Qt::AlignCenter);
        empty->setStyleSheet(QString("font-size:13px; color:%1; padding:48px 0; background:transparent;").arg(th.inkSecondary.name()));
        grid->addWidget(empty, 0, 0, 1, cols);
    }
    contentLay_->addWidget(gridHost);
}

QWidget* AgentStorePage::createStoreCard(const MarketplaceExpert& ex) {
    const auto& th = theme_;
    const auto& wf = ex.workflow;
    const bool acquired = isStoreItemAcquired(wf.id);
    const int thrCnt = threadCountFor(wf.id, ex.isBuiltIn);
    const int runCnt = runCountFor(wf.id, ex.isBuiltIn);

    DetailTarget target;
    target.isStoreItem = true;
    target.isBuiltIn = ex.isBuiltIn;
    target.workflow = wf;
    target.sourceType = ex.sourceType;
    target.roleType = ex.roleType;
    target.coverAsset = ex.coverAsset;
    target.pastelTintHex = ex.pastelTintHex;
    target.sourceFilePath = ex.sourceFilePath;
    target.priceCents = ex.priceCents;
    target.isAcquired = acquired;
    target.threadCount = thrCnt;
    target.runCount = runCnt;
    target.tags = ex.tags;

    auto* card = new BoutiqueCardFrame(th, false, [this, target]() { openDetailModal(target); }, centerWrap_);
    card->setFixedHeight(258);

    auto* vl = new QVBoxLayout(card);
    vl->setContentsMargins(3, 3, 3, 4);
    vl->setSpacing(0);

    const QString badge = acquired ? QString("已拥有 · %1").arg(ex.sourceType) : ex.sourceType;
    auto* cover = new RealCoverBanner(loadStoreAsset(ex.coverAsset),
                                      wf.graph,
                                      QColor(ex.pastelTintHex.isEmpty() ? "#E4F1FD" : ex.pastelTintHex),
                                      badge,
                                      th.dark,
                                      14.0,
                                      card);
    cover->setFixedHeight(128);
    vl->addWidget(cover);

    auto* body = new QWidget(card);
    body->setStyleSheet("background: transparent;");
    auto* bl = new QVBoxLayout(body);
    bl->setContentsMargins(13, 11, 13, 10);
    bl->setSpacing(6);

    auto* r1 = new QHBoxLayout();
    r1->setContentsMargins(0, 0, 0, 0);
    r1->setSpacing(6);

    auto* nameLbl = new ElidedLabel(wf.name, body);
    nameLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    nameLbl->setStyleSheet(QString("font-size:13.5px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    r1->addWidget(nameLbl, 1);

    if (ex.isBuiltIn || ex.isOfficial) {
        auto* offPill = new QLabel(ex.isBuiltIn ? "官方内置" : "商城", body);
        offPill->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        offPill->setStyleSheet(QString("font-size:10px; font-weight:600; color:%1; background:%2; border-radius:4px; padding:1px 6px;")
                                   .arg(th.dark ? QString("#93C5FD") : QString("#1D4ED8"),
                                        th.dark ? QString("#1A263D") : QString("#EFF6FF")));
        r1->addWidget(offPill);
    }
    bl->addLayout(r1);

    const QString sub = ex.shortPitch.trimmed().isEmpty() ? wf.description.trimmed() : ex.shortPitch.trimmed();
    auto* subLbl = new ElidedLabel(sub, body);
    subLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    subLbl->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    bl->addWidget(subLbl);

    auto* chips = new QHBoxLayout();
    chips->setContentsMargins(0, 1, 0, 0);
    chips->setSpacing(5);
    const QStringList displayTags = ex.tags.isEmpty()
                                        ? QStringList{QString("%1 节点").arg(wf.graph.nodes.size()), QString("%1 连线").arg(wf.graph.wires.size())}
                                        : ex.tags;
    for (int i = 0; i < qMin(2, displayTags.size()); ++i) {
        auto* tg = new QLabel(displayTags[i], body);
        tg->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        tg->setStyleSheet(QString("font-size:10.5px; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                              .arg(th.dark ? QString("#9CA3B4") : QString("#5C6474"),
                                   th.dark ? QString("#222632") : QString("#F3F4F6")));
        chips->addWidget(tg);
    }
    chips->addStretch(1);
    bl->addLayout(chips);

    bl->addStretch(1);

    // Commercial Footer: Price / Ownership on left, Acquire / Go-To-Personal on right (NO direct unpurchased use!)
    auto* foot = new QHBoxLayout();
    foot->setContentsMargins(0, 0, 0, 0);
    foot->setSpacing(6);

    auto* priceLbl = new QLabel(acquired ? QString("已拥有 · %1 节点").arg(wf.graph.nodes.size())
                                         : QString("%1 · %2 节点").arg(formatPriceTag(ex.priceCents)).arg(wf.graph.nodes.size()),
                                body);
    priceLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    priceLbl->setStyleSheet(QString("font-size:11.5px; font-weight:%1; color:%2; background:transparent;")
                                .arg(acquired ? "600" : "700",
                                     acquired ? (th.dark ? QString("#6EE7B7") : QString("#059669")) : th.inkPrimary.name()));
    foot->addWidget(priceLbl);
    foot->addStretch(1);

    auto* actBtn = new QPushButton(acquired ? "去个人库" : (ex.priceCents > 0 ? "购买" : "获取"), body);
    actBtn->setFixedHeight(25);
    actBtn->setCursor(Qt::PointingHandCursor);
    if (!acquired) {
        actBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 12px; font-size:11.5px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
        connect(actBtn, &QPushButton::clicked, this, [this, ex]() { acquireStoreItem(ex); });
    } else {
        actBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 11px; font-size:11.5px; font-weight:500; }"
            "QPushButton:hover { background:%4; border-color:%5; }"
        ).arg(th.dark ? QString("#1E212C") : QString("#FFFFFF"),
              th.inkPrimary.name(),
              th.dark ? QString("#313647") : QString("#DCE0E8"),
              th.surfaceHover.name(),
              th.borderHover.name()));
        connect(actBtn, &QPushButton::clicked, this, [this]() {
            activeTab_ = StoreTab::PersonalLibrary;
            rebuildTopTabs();
            rebuildMainContent();
        });
    }
    foot->addWidget(actBtn);
    bl->addLayout(foot);

    vl->addWidget(body, 1);
    return card;
}

// ==================== TAB 2: 个人智能体 (个人的 — Owned Store Items + Personal SQLite Workflows) ====================
void AgentStorePage::buildPersonalLibraryView() {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();

    struct OwnedEntry {
        WorkflowRecord wf;
        bool isBuiltIn = false;
    };
    std::vector<OwnedEntry> allOwned;
    for (const auto& ex : storeCatalog_) {
        if (ex.isBuiltIn && isStoreItemAcquired(ex.workflow.id)) {
            allOwned.push_back({ex.workflow, true});
        }
    }
    for (const auto& wf : personalAgents_) {
        allOwned.push_back({wf, false});
    }

    int multiCnt = 0, draftCnt = 0;
    for (const auto& e : allOwned) {
        if (e.wf.graph.nodes.size() >= 3) ++multiCnt;
        else ++draftCnt;
    }

    auto* topBar = new QHBoxLayout();
    topBar->setContentsMargins(2, 0, 2, 2);
    topBar->setSpacing(8);

    auto addFilterPill = [&](const QString& label, PersonalFilter f) {
        const bool active = (personalFilter_ == f);
        auto* btn = new QPushButton(label, centerWrap_);
        btn->setFixedHeight(30);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:15px; padding:0 13px; font-size:12px; font-weight:%4; }"
            "QPushButton:hover { background:%5; color:%6; border-color:%7; }"
        ).arg(active ? th.inkPrimary.name() : (th.dark ? QString("#161820") : QString("#FFFFFF")),
              active ? (th.dark ? QString("#111318") : QString("#FFFFFF")) : th.inkSecondary.name(),
              active ? th.inkPrimary.name() : (th.dark ? QString("#252936") : QString("#E8EBF0")),
              active ? "600" : "500",
              active ? th.primaryBtnHover.name() : th.surfaceHover.name(),
              active ? (th.dark ? QString("#111318") : QString("#FFFFFF")) : th.inkPrimary.name(),
              active ? th.inkPrimary.name() : th.borderHover.name()));
        connect(btn, &QPushButton::clicked, this, [this, f]() {
            if (personalFilter_ != f) {
                personalFilter_ = f;
                rebuildMainContent();
            }
        });
        topBar->addWidget(btn);
    };

    addFilterPill(QString("全部个人 (%1)").arg(allOwned.size()), PersonalFilter::All);
    if (multiCnt > 0) addFilterPill(QString("多节点协作 (%1)").arg(multiCnt), PersonalFilter::MultiNode);
    if (draftCnt > 0) addFilterPill(QString("单兵 / 草稿 (%1)").arg(draftCnt), PersonalFilter::Drafts);

    topBar->addStretch(1);

    auto* impBtn = new QPushButton("  导入到个人", centerWrap_);
    impBtn->setFixedHeight(30);
    impBtn->setCursor(Qt::PointingHandCursor);
    impBtn->setIcon(renderVectorIcon(IconId::Folder, th.inkSecondary, 13));
    impBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:0 12px; font-size:12px; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
          th.inkPrimary.name(),
          th.dark ? QString("#252936") : QString("#E5E7EB"),
          th.surfaceHover.name(),
          th.borderHover.name()));
    connect(impBtn, &QPushButton::clicked, this, &AgentStorePage::importPersonalJsonAgent);
    topBar->addWidget(impBtn);
    contentLay_->addLayout(topBar);

    std::vector<OwnedEntry> filtered;
    for (const auto& e : allOwned) {
        if (personalFilter_ == PersonalFilter::MultiNode && e.wf.graph.nodes.size() < 3) continue;
        if (personalFilter_ == PersonalFilter::Drafts && e.wf.graph.nodes.size() >= 3) continue;
        if (!q.isEmpty()) {
            QString hay = (e.wf.name + " " + e.wf.description).toLower();
            for (const auto& n : e.wf.graph.nodes) hay += " " + n.label.toLower();
            if (!hay.contains(q)) continue;
        }
        filtered.push_back(e);
    }

    if (filtered.empty()) {
        auto* emptyBox = new QFrame(centerWrap_);
        emptyBox->setObjectName("personalEmptyBox");
        emptyBox->setStyleSheet(QString("#personalEmptyBox { background:%1; border:1.5px dashed %2; border-radius:16px; }")
                                    .arg(th.dark ? QString("#141720") : QString("#FFFFFF"),
                                         th.dark ? QString("#2A3042") : QString("#DCE0E8")));
        auto* el = new QVBoxLayout(emptyBox);
        el->setContentsMargins(24, 48, 24, 48);
        el->setSpacing(10);
        auto* msg = new QLabel(allOwned.empty()
                                   ? "你的个人智能体库目前为空。可前往「智能体商城」获取后使用，或点击右上角「新建智能体」。"
                                   : "当前筛选条件下没有匹配的个人智能体。",
                               emptyBox);
        msg->setAlignment(Qt::AlignCenter);
        msg->setStyleSheet(QString("font-size:13px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        el->addWidget(msg);
        contentLay_->addWidget(emptyBox);
        return;
    }

    const int cols = qMax(1, lastGridCols_);
    auto* gridHost = new QWidget(centerWrap_);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(14);
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    for (size_t i = 0; i < filtered.size(); ++i) {
        const auto& e = filtered[i];
        const bool isAct = e.isBuiltIn ? activeThreadWorkflowId_.isEmpty() : (e.wf.id == activeThreadWorkflowId_);
        grid->addWidget(createPersonalCard(e.wf, e.isBuiltIn, isAct), static_cast<int>(i) / cols, static_cast<int>(i) % cols);
    }
    contentLay_->addWidget(gridHost);
}

QWidget* AgentStorePage::createPersonalCard(const WorkflowRecord& wf, bool isBuiltIn, bool isActive) {
    const auto& th = theme_;
    const int thrCnt = threadCountFor(wf.id, isBuiltIn);
    const int runCnt = runCountFor(wf.id, isBuiltIn);
    const QString tintHex = isBuiltIn ? QString("#E4F1FD")
                            : ((wf.graph.nodes.size() >= 4) ? QString("#EBF2FA")
                               : (wf.graph.wires.empty() ? QString("#F1F3F6") : QString("#EBF5F0")));

    DetailTarget target;
    target.isStoreItem = false;
    target.isBuiltIn = isBuiltIn;
    target.isAcquired = true;
    target.workflow = wf;
    target.sourceType = isBuiltIn ? "商城已购 · 官方内置" : "个人自建";
    target.roleType = isBuiltIn ? "内置旗舰" : inferPersonalRole(wf);
    target.coverAsset = isBuiltIn ? "cover_core.png" : QString();
    target.pastelTintHex = tintHex;
    target.threadCount = thrCnt;
    target.runCount = runCnt;

    auto* card = new BoutiqueCardFrame(th, isActive, [this, target]() { openDetailModal(target); }, centerWrap_);
    card->setFixedHeight(258);

    auto* vl = new QVBoxLayout(card);
    vl->setContentsMargins(3, 3, 3, 4);
    vl->setSpacing(0);

    const QString badge = isActive ? QString("当前对话 · %1").arg(target.roleType) : (isBuiltIn ? QString("商城已购 · 官方") : target.roleType);
    auto* cover = new RealCoverBanner(loadStoreAsset(target.coverAsset), wf.graph, QColor(tintHex), badge, th.dark, 14.0, card);
    cover->setFixedHeight(124);
    vl->addWidget(cover);

    auto* body = new QWidget(card);
    body->setStyleSheet("background: transparent;");
    auto* bl = new QVBoxLayout(body);
    bl->setContentsMargins(13, 10, 11, 10);
    bl->setSpacing(5);

    auto* r1 = new QHBoxLayout();
    r1->setContentsMargins(0, 0, 0, 0);
    r1->setSpacing(5);

    auto* nameLbl = new ElidedLabel(wf.name, body);
    nameLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    nameLbl->setStyleSheet(QString("font-size:13.5px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    r1->addWidget(nameLbl, 1);

    auto* moreBtn = new QPushButton(QStringLiteral("•••"), body);
    moreBtn->setFixedSize(26, 22);
    moreBtn->setCursor(Qt::PointingHandCursor);
    moreBtn->setToolTip(isBuiltIn ? "管理已购智能体" : "管理此个人智能体（编辑 / 复制 / 导出 / 删除）");
    moreBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:none; border-radius:6px; padding:0; font-size:9px; letter-spacing:1px; }"
        "QPushButton:hover { background:%2; color:%3; }"
    ).arg(th.inkMuted.name(), th.surfaceHover.name(), th.inkPrimary.name()));
    connect(moreBtn, &QPushButton::clicked, this, [this, moreBtn, wf, isBuiltIn, target]() {
        CleanMenu m(theme_, this);
        m.setMinCardWidth(176);
        QAction* detAct = m.addAction(renderVectorIcon(IconId::Eye, theme_.inkSecondary, 13), isBuiltIn ? "查看详情" : "编辑名称与简介");
        connect(detAct, &QAction::triggered, this, [this, target]() { openDetailModal(target); });

        QAction* dupAct = m.addAction(renderVectorIcon(IconId::Copy, theme_.inkSecondary, 13), isBuiltIn ? "派生自定义副本" : "复制副本");
        connect(dupAct, &QAction::triggered, this, [this, wf, isBuiltIn]() {
            saveToPersonalLibrary(wf, isBuiltIn ? QString("自定义默认智能体") : (wf.name + " 副本"));
        });

        QAction* expAct = m.addAction(renderVectorIcon(IconId::Package, theme_.inkSecondary, 13), "导出插件包…");
        connect(expAct, &QAction::triggered, this, [this, wf]() {
            ExportDialog dlg(wf, QDir(dataDir_).filePath("exports"), this);
            dlg.exec();
        });

        m.addSeparator();
        if (isBuiltIn) {
            QAction* rmAct = m.addAction(renderVectorIcon(IconId::Trash, theme_.dark ? QColor("#F87171") : QColor("#B91C1C"), 13), "移出个人库");
            connect(rmAct, &QAction::triggered, this, [this, wf]() { removeAcquiredStoreItem(wf.id, wf.name); });
        } else {
            QAction* delAct = m.addAction(renderVectorIcon(IconId::Trash, theme_.dark ? QColor("#F87171") : QColor("#B91C1C"), 13), "删除智能体");
            connect(delAct, &QAction::triggered, this, [this, wf]() { deletePersonalAgent(wf); });
        }
        m.execAlignedBelow(moreBtn, true, 4);
    });
    r1->addWidget(moreBtn);
    bl->addLayout(r1);

    QString desc = wf.description.trimmed();
    if (desc.isEmpty()) desc = QString("%1 个节点 · %2 条连线").arg(wf.graph.nodes.size()).arg(wf.graph.wires.size());
    auto* subLbl = new ElidedLabel(desc, body);
    subLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    subLbl->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    bl->addWidget(subLbl);

    auto* chips = new QHBoxLayout();
    chips->setContentsMargins(0, 1, 0, 0);
    chips->setSpacing(5);
    const size_t maxCh = qMin<size_t>(2, wf.graph.nodes.size());
    for (size_t i = 0; i < maxCh; ++i) {
        auto* ch = new QLabel(wf.graph.nodes[i].label.left(8), body);
        ch->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        ch->setStyleSheet(QString("font-size:10.5px; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                              .arg(th.dark ? QString("#9CA3B4") : QString("#5C6474"),
                                   th.dark ? QString("#222632") : QString("#F3F4F6")));
        chips->addWidget(ch);
    }
    chips->addStretch(1);
    bl->addLayout(chips);

    bl->addStretch(1);

    auto* foot = new QHBoxLayout();
    foot->setContentsMargins(0, 0, 2, 0);
    foot->setSpacing(6);

    const QString stText = (thrCnt > 0)
                               ? QString("%1 个对话 · %2 节点").arg(thrCnt).arg(wf.graph.nodes.size())
                               : QString("%1 节点 · %2 连线").arg(wf.graph.nodes.size()).arg(wf.graph.wires.size());
    auto* st = new QLabel(stText, body);
    st->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    st->setStyleSheet(QString("font-size:11px; color:%1; background:transparent;").arg(th.inkMuted.name()));
    foot->addWidget(st);
    foot->addStretch(1);

    auto* editBtn = new QPushButton("画布", body);
    editBtn->setFixedHeight(25);
    editBtn->setCursor(Qt::PointingHandCursor);
    editBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:7px; padding:0 9px; font-size:11px; }"
        "QPushButton:hover { background:%3; border-color:%4; }"
    ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
    connect(editBtn, &QPushButton::clicked, this, [this, id = wf.id]() { emit openAgentCanvasRequested(id); });

    auto* goBtn = new QPushButton("召唤", body);
    goBtn->setFixedHeight(25);
    goBtn->setCursor(Qt::PointingHandCursor);
    goBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 11px; font-size:11.5px; font-weight:600; }"
        "QPushButton:hover { background:%4; color:%5; border-color:%4; }"
    ).arg(th.dark ? QString("#1E212C") : QString("#FFFFFF"),
          th.inkPrimary.name(),
          th.dark ? QString("#313647") : QString("#DCE0E8"),
          th.inkPrimary.name(),
          th.dark ? QString("#111318") : QString("#FFFFFF")));
    connect(goBtn, &QPushButton::clicked, this, [this, id = wf.id]() { emit summonAgentRequested(id, {}); });

    foot->addWidget(editBtn);
    foot->addWidget(goBtn);
    bl->addLayout(foot);

    vl->addWidget(body, 1);
    return card;
}

// ==================== Centered Detail Modal (100% Real Data) ====================
void AgentStorePage::openDetailModal(const DetailTarget& target) {
    activeDetail_ = target;
    auto* lay = detailOverlay_->cardLayout();
    clearStoreLayout(lay);
    const auto& th = theme_;
    const auto& wf = target.workflow;
    QFrame* modalCard = detailOverlay_->cardBox();

    auto* topBanner = new RealCoverBanner(
        loadStoreAsset(target.coverAsset),
        wf.graph,
        QColor(target.pastelTintHex.isEmpty() ? "#E4F1FD" : target.pastelTintHex),
        target.sourceType,
        th.dark,
        19.0,
        modalCard);
    topBanner->setFixedHeight(148);
    topBanner->setAttribute(Qt::WA_TransparentForMouseEvents, false);
    auto* tbLay = new QHBoxLayout(topBanner);
    tbLay->setContentsMargins(14, 12, 14, 12);
    tbLay->addStretch(1);

    auto* closeBtn = new QPushButton(topBanner);
    closeBtn->setFixedSize(30, 30);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setIcon(renderVectorIcon(IconId::Close, th.dark ? QColor("#F3F4F6") : QColor("#1F2937"), 14));
    closeBtn->setStyleSheet(QString(
        "QPushButton { background:%1; border:1px solid %2; border-radius:15px; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.dark ? QString("rgba(18,20,28,0.78)") : QString("rgba(255,255,255,0.88)"),
          th.dark ? QString("rgba(255,255,255,0.16)") : QString("rgba(0,0,0,0.08)"),
          th.dark ? QString("rgba(34,38,52,0.95)") : QString("#FFFFFF")));
    connect(closeBtn, &QPushButton::clicked, this, &AgentStorePage::closeDetailModal);
    tbLay->addWidget(closeBtn, 0, Qt::AlignTop);
    lay->addWidget(topBanner);

    auto* sc = new QScrollArea(modalCard);
    sc->setWidgetResizable(true);
    sc->setFrameShape(QFrame::NoFrame);
    sc->setStyleSheet("QScrollArea { background:transparent; border:none; }");
    sc->viewport()->setStyleSheet("background:transparent;");

    auto* body = new QWidget(sc);
    body->setStyleSheet("background:transparent;");
    auto* bl = new QVBoxLayout(body);
    bl->setContentsMargins(22, 16, 22, 18);
    bl->setSpacing(14);

    // Header row
    auto* headRow = new QHBoxLayout();
    headRow->setSpacing(12);
    auto* titleCol = new QVBoxLayout();
    titleCol->setSpacing(4);
    auto* tLine = new QHBoxLayout();
    tLine->setSpacing(7);
    auto* tLbl = new QLabel(wf.name, body);
    tLbl->setStyleSheet(QString("font-size:18px; font-weight:800; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    tLine->addWidget(tLbl);
    auto* srcPill = new QLabel(target.sourceType, body);
    srcPill->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                               .arg(target.isStoreItem ? (th.dark ? QString("#93C5FD") : QString("#1D4ED8")) : th.inkSecondary.name(),
                                    target.isStoreItem ? (th.dark ? QString("#1A263D") : QString("#EFF6FF")) : th.surfaceSubtle.name()));
    tLine->addWidget(srcPill);
    tLine->addStretch(1);
    titleCol->addLayout(tLine);
    headRow->addLayout(titleCol, 1);

    // Header CTA: Store items MUST be acquired/purchased before use! Personal owned items can be summoned directly!
    if (target.isStoreItem) {
        const bool owned = isStoreItemAcquired(wf.id);
        auto* primaryBtn = new QPushButton(
            owned ? QString("前往个人库使用  →")
                  : (target.priceCents > 0 ? QString("立即购买 · %1").arg(formatPriceTag(target.priceCents))
                                           : QString("免费获取并加入个人库")),
            body);
        primaryBtn->setFixedHeight(35);
        primaryBtn->setCursor(Qt::PointingHandCursor);
        primaryBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:10px; padding:0 18px; font-size:12.5px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
        connect(primaryBtn, &QPushButton::clicked, this, [this, wfId = wf.id, owned]() {
            if (owned) {
                closeDetailModal();
                activeTab_ = StoreTab::PersonalLibrary;
                rebuildTopTabs();
                rebuildMainContent();
                return;
            }
            for (const auto& ex : storeCatalog_) {
                if (ex.workflow.id == wfId) {
                    if (acquireStoreItem(ex)) {
                        closeDetailModal();
                    }
                    break;
                }
            }
        });
        headRow->addWidget(primaryBtn, 0, Qt::AlignTop);
    } else {
        auto* summonBtn = new QPushButton("立即召唤", body);
        summonBtn->setFixedHeight(35);
        summonBtn->setCursor(Qt::PointingHandCursor);
        summonBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:10px; padding:0 18px; font-size:12.5px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
        connect(summonBtn, &QPushButton::clicked, this, [this, id = wf.id]() {
            closeDetailModal();
            emit summonAgentRequested(id, {});
        });
        headRow->addWidget(summonBtn, 0, Qt::AlignTop);
    }
    bl->addLayout(headRow);

    // 3-Column 100% Real Spec Strip
    auto* specBar = new QFrame(body);
    specBar->setObjectName("detailSpecBar");
    specBar->setStyleSheet(QString("#detailSpecBar { background:%1; border:1px solid %2; border-radius:12px; }")
                               .arg(th.dark ? QString("#1E212B") : QString("#F6F7FA"),
                                    th.dark ? QString("#292D3B") : QString("#ECEEF3")));
    auto* sl = new QHBoxLayout(specBar);
    sl->setContentsMargins(14, 10, 14, 10);
    auto addSpec = [&](const QString& val, const QString& cap) {
        auto* c = new QVBoxLayout();
        c->setSpacing(2);
        auto* vl1 = new QLabel(val, specBar);
        vl1->setAlignment(Qt::AlignCenter);
        vl1->setStyleSheet(QString("font-size:13px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        auto* vl2 = new QLabel(cap, specBar);
        vl2->setAlignment(Qt::AlignCenter);
        vl2->setStyleSheet(QString("font-size:10.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        c->addWidget(vl1);
        c->addWidget(vl2);
        sl->addLayout(c, 1);
    };
    addSpec(QString("%1 节点 · %2 连线").arg(wf.graph.nodes.size()).arg(wf.graph.wires.size()), "真实拓扑规模");
    if (target.isStoreItem) {
        const bool owned = isStoreItemAcquired(wf.id);
        addSpec(formatPriceTag(target.priceCents), "商品价格");
        addSpec(owned ? "已加入个人库" : "未获取", "拥有状态");
    } else {
        addSpec(QString("%1 个对话 · %2 次运行").arg(target.threadCount).arg(target.runCount), "本地真实记录");
        addSpec(target.isBuiltIn ? "商城已购" : formatShortDate(wf.updatedAt), target.isBuiltIn ? "来源" : "最近更新");
    }
    bl->addWidget(specBar);

    // Inline Editor for Personal Agents OR Read-Only Real Description for Store Items
    const bool canEditPersonal = (!target.isStoreItem && !target.isBuiltIn);
    if (canEditPersonal) {
        auto* secL = new QLabel("个人智能体名称与简介", body);
        secL->setStyleSheet(QString("font-size:12px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        bl->addWidget(secL);

        auto* nameEd = new QLineEdit(wf.name, body);
        nameEd->setFixedHeight(34);
        nameEd->setStyleSheet(QString("QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:0 11px; font-size:13px; font-weight:600; }")
                                  .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
        auto* descEd = new QPlainTextEdit(wf.description, body);
        descEd->setFixedHeight(68);
        descEd->setPlaceholderText("填写这个个人智能体的真实用途…");
        descEd->setStyleSheet(QString("QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:7px 10px; font-size:12px; }")
                                  .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
        auto* saveBtn = new QPushButton("保存修改", body);
        saveBtn->setFixedHeight(28);
        saveBtn->setCursor(Qt::PointingHandCursor);
        saveBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 12px; font-size:11.5px; } QPushButton:hover { background:%4; }")
                                   .arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));
        connect(saveBtn, &QPushButton::clicked, this, [this, id = wf.id, nameEd, descEd, tLbl]() {
            if (!storage_) return;
            auto opt = storage_->getWorkflow(id);
            if (!opt) return;
            const QString nm = nameEd->text().trimmed();
            if (nm.isEmpty()) return;
            opt->name = nm;
            opt->description = descEd->toPlainText().trimmed();
            const auto saved = storage_->saveWorkflow(*opt);
            activeDetail_.workflow = saved;
            tLbl->setText(saved.name);
            refreshStore(activeThreadWorkflowId_);
            emit libraryChanged();
        });
        bl->addWidget(nameEd);
        bl->addWidget(descEd);
        bl->addWidget(saveBtn, 0, Qt::AlignRight);
    } else if (!wf.description.trimmed().isEmpty()) {
        auto* bioLbl = new QLabel(wf.description, body);
        bioLbl->setWordWrap(true);
        bioLbl->setStyleSheet(QString("font-size:12.5px; line-height:1.55; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        bl->addWidget(bioLbl);
    }

    // Real Node Roster (2-Column Grid)
    auto* mHdr = new QLabel(QString("真实节点拓扑成员（%1）").arg(wf.graph.nodes.size()), body);
    mHdr->setStyleSheet(QString("font-size:12px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    bl->addWidget(mHdr);

    auto* mGridHost = new QWidget(body);
    mGridHost->setStyleSheet("background:transparent;");
    auto* mGrid = new QGridLayout(mGridHost);
    mGrid->setContentsMargins(0, 0, 0, 0);
    mGrid->setHorizontalSpacing(9);
    mGrid->setVerticalSpacing(9);
    mGrid->setColumnStretch(0, 1);
    mGrid->setColumnStretch(1, 1);

    for (size_t i = 0; i < wf.graph.nodes.size(); ++i) {
        const auto& n = wf.graph.nodes[i];
        const bool isLead = (n.type == NodeType::Orchestrator);

        auto* cell = new QFrame(mGridHost);
        cell->setObjectName("memberCell");
        cell->setStyleSheet(QString("#memberCell { background:%1; border:1px solid %2; border-radius:10px; }")
                                .arg(th.dark ? QString("#1E212B") : QString("#FAFBFD"),
                                     th.dark ? QString("#292D3B") : QString("#ECEEF3")));
        auto* cl = new QHBoxLayout(cell);
        cl->setContentsMargins(10, 8, 10, 8);
        cl->setSpacing(9);

        auto* ic = new QLabel(cell);
        ic->setFixedSize(28, 28);
        ic->setAlignment(Qt::AlignCenter);
        ic->setPixmap(renderVectorPixmap(nodeTypeIconId(n.type), 14, th.inkPrimary, 1.6));
        ic->setStyleSheet(QString("background:%1; border-radius:14px;").arg(th.dark ? QString("#272B3A") : QString("#EEF0F4")));
        cl->addWidget(ic);

        auto* col = new QVBoxLayout();
        col->setSpacing(1);
        auto* nr = new QHBoxLayout();
        nr->setSpacing(5);
        auto* l1 = new ElidedLabel(n.label, cell);
        l1->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        nr->addWidget(l1, 1);
        if (isLead) {
            auto* lb = new QLabel("主控", cell);
            lb->setStyleSheet(QString("font-size:9.5px; font-weight:700; color:%1; background:%2; border-radius:4px; padding:1px 5px;")
                                  .arg(th.primaryBtnFg.name(), th.primaryBtnBg.name()));
            nr->addWidget(lb);
        }
        col->addLayout(nr);

        const QString d = n.description.trimmed().isEmpty() ? nodeMeta(n.type).displayName : n.description.trimmed();
        auto* l2 = new ElidedLabel(d, cell);
        l2->setStyleSheet(QString("font-size:10.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        col->addWidget(l2);
        cl->addLayout(col, 1);

        mGrid->addWidget(cell, static_cast<int>(i) / 2, static_cast<int>(i) % 2);
    }
    bl->addWidget(mGridHost);
    bl->addStretch(1);

    sc->setWidget(body);
    lay->addWidget(sc, 1);

    // Sticky Footer Action Bar
    auto* sep = new QFrame(modalCard);
    sep->setFixedHeight(1);
    sep->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
    lay->addWidget(sep);

    auto* foot = new QHBoxLayout();
    foot->setContentsMargins(20, 11, 20, 13);
    foot->setSpacing(8);

    const QString outlineStyle = QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:0 13px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name());

    if (target.isStoreItem) {
        const bool owned = isStoreItemAcquired(wf.id);
        auto* hint = new QLabel(owned ? "该商品已加入你的个人智能体库，可在「个人智能体」中召唤或查看画布。"
                                      : "商城商品需先获取/购买加入「个人智能体」库后方可使用。",
                                modalCard);
        hint->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        foot->addWidget(hint, 1);

        if (owned) {
            auto* goBtn = new QPushButton("进入个人库  →", modalCard);
            goBtn->setFixedHeight(33);
            goBtn->setCursor(Qt::PointingHandCursor);
            goBtn->setStyleSheet(outlineStyle);
            connect(goBtn, &QPushButton::clicked, this, [this]() {
                closeDetailModal();
                activeTab_ = StoreTab::PersonalLibrary;
                rebuildTopTabs();
                rebuildMainContent();
            });
            foot->addWidget(goBtn);
        }
    } else {
        auto* delBtn = new QPushButton(target.isBuiltIn ? "移出个人库" : "删除智能体", modalCard);
        delBtn->setFixedHeight(33);
        delBtn->setCursor(Qt::PointingHandCursor);
        delBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:9px; padding:0 12px; font-size:12px; font-weight:500; }"
            "QPushButton:hover { background:%3; border-color:%1; }"
        ).arg(th.dark ? QString("#F87171") : QString("#B91C1C"),
              th.border.name(),
              th.dark ? QString("#3A1F22") : QString("#FEF2F2")));
        connect(delBtn, &QPushButton::clicked, this, [this, wf, isBuiltIn = target.isBuiltIn]() {
            if (isBuiltIn) removeAcquiredStoreItem(wf.id, wf.name);
            else deletePersonalAgent(wf);
        });
        foot->addWidget(delBtn);

        auto* dupBtn = new QPushButton(target.isBuiltIn ? "派生自定义副本" : "复制副本", modalCard);
        dupBtn->setFixedHeight(33);
        dupBtn->setCursor(Qt::PointingHandCursor);
        dupBtn->setStyleSheet(outlineStyle);
        connect(dupBtn, &QPushButton::clicked, this, [this, wf, isBuiltIn = target.isBuiltIn]() {
            saveToPersonalLibrary(wf, isBuiltIn ? QString("自定义默认智能体") : (wf.name + " 副本"));
            closeDetailModal();
        });

        auto* canvasBtn = new QPushButton("打开画布", modalCard);
        canvasBtn->setFixedHeight(33);
        canvasBtn->setCursor(Qt::PointingHandCursor);
        canvasBtn->setStyleSheet(outlineStyle);
        connect(canvasBtn, &QPushButton::clicked, this, [this, id = wf.id]() {
            closeDetailModal();
            emit openAgentCanvasRequested(id);
        });

        foot->addWidget(dupBtn);
        foot->addStretch(1);
        foot->addWidget(canvasBtn);
    }
    lay->addLayout(foot);

    detailOverlay_->setTheme(th);
    positionDetailModal();
    detailOverlay_->show();
    detailOverlay_->raise();
}

void AgentStorePage::closeDetailModal() {
    if (detailOverlay_) detailOverlay_->hide();
}

// ==================== Store Ownership & Acquisition Persistence ====================
bool AgentStorePage::isStoreItemAcquired(const QString& storeId) const {
    return acquiredStoreIds_.contains(storeId);
}

void AgentStorePage::loadAcquiredStoreIds() {
    acquiredStoreIds_.clear();
    if (!storage_) return;
    const QString raw = storage_->getSetting("acquired_store_ids", "[]");
    const QJsonArray arr = QJsonDocument::fromJson(raw.toUtf8()).array();
    for (const auto& v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) acquiredStoreIds_.insert(s);
    }
}

void AgentStorePage::saveAcquiredStoreIds() {
    if (!storage_) return;
    QJsonArray arr;
    for (const QString& id : acquiredStoreIds_) arr.append(id);
    storage_->setSetting("acquired_store_ids", QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}

bool AgentStorePage::acquireStoreItem(const MarketplaceExpert& ex) {
    if (isStoreItemAcquired(ex.workflow.id)) return true;
    if (!showStoreCheckoutDialog(theme_, ex, this)) return false;

    acquiredStoreIds_.insert(ex.workflow.id);
    saveAcquiredStoreIds();
    if (!ex.isBuiltIn) {
        saveToPersonalLibrary(ex.workflow, ex.workflow.name);
    } else {
        rebuildTopTabs();
        rebuildMainContent();
        emit libraryChanged();
    }
    return true;
}

void AgentStorePage::removeAcquiredStoreItem(const QString& storeId, const QString& displayName) {
    if (!acquiredStoreIds_.contains(storeId)) return;
    if (QMessageBox::question(this, "移出个人智能体库",
                              QString("确定将「%1」移出你的个人智能体库？\n（历史聊天记录 100% 保留，以后随时可在商城重新免费获取）").arg(displayName),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    acquiredStoreIds_.remove(storeId);
    saveAcquiredStoreIds();
    if (detailOverlay_ && detailOverlay_->isVisible() && activeDetail_.workflow.id == storeId) {
        closeDetailModal();
    }
    rebuildTopTabs();
    rebuildMainContent();
    emit libraryChanged();
}

// ==================== Personal SQLite Library CRUD ====================
QString AgentStorePage::uniquePersonalName(const QString& baseName) const {
    const QString trimmed = baseName.trimmed().isEmpty() ? QString("未命名智能体") : baseName.trimmed();
    QSet<QString> existing;
    if (storage_) {
        for (const auto& wf : storage_->listWorkflows()) existing.insert(wf.name.trimmed());
    }
    if (!existing.contains(trimmed)) return trimmed;
    for (int i = 2; i < 9999; ++i) {
        const QString cand = QString("%1 %2").arg(trimmed).arg(i);
        if (!existing.contains(cand)) return cand;
    }
    return trimmed + " 副本";
}

WorkflowRecord AgentStorePage::saveToPersonalLibrary(const WorkflowRecord& tpl, const QString& baseName) {
    WorkflowRecord copy = tpl;
    copy.id = generateId("wf");
    copy.name = uniquePersonalName(baseName);
    if (storage_) {
        copy = storage_->saveWorkflow(copy);
    }
    refreshStore(activeThreadWorkflowId_);
    emit libraryChanged();
    return copy;
}

void AgentStorePage::deletePersonalAgent(const WorkflowRecord& wf) {
    if (!storage_ || wf.id.isEmpty() || wf.id == "builtin_default_agent") return;
    if (QMessageBox::question(this, "删除个人智能体",
                              QString("确定永久删除个人智能体「%1」？\n（使用过它的历史对话会自动回退为默认智能体，聊天记录 100% 保留）").arg(wf.name),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
        return;
    }
    storage_->deleteWorkflow(wf.id);
    if (detailOverlay_ && detailOverlay_->isVisible() && activeDetail_.workflow.id == wf.id) {
        closeDetailModal();
    }
    refreshStore(activeThreadWorkflowId_ == wf.id ? QString() : activeThreadWorkflowId_);
    emit libraryChanged();
}

void AgentStorePage::showCreatePersonalMenu(QWidget* anchor) {
    CleanMenu m(theme_, this);
    m.setMinCardWidth(220);
    const auto tpls = starterTemplates();
    for (const auto& t : tpls) {
        if (t.id == "tpl_blank") {
            QAction* act = m.addAction(renderVectorIcon(IconId::Plus, theme_.inkPrimary, 14), "空白个人智能体");
            CleanMenu::setShortcutHint(act, "自由拼装");
            connect(act, &QAction::triggered, this, [this, t]() {
                const auto saved = saveToPersonalLibrary(t, "未命名智能体");
                emit openAgentCanvasRequested(saved.id);
            });
        }
    }
    m.addSeparator();
    m.addSectionTitle("从空白/基础拓扑起手");
    for (const auto& t : tpls) {
        if (t.id == "tpl_blank") continue;
        QAction* act = m.addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14), t.name);
        CleanMenu::setShortcutHint(act, QString("%1 节点").arg(t.graph.nodes.size()));
        connect(act, &QAction::triggered, this, [this, t]() {
            const auto saved = saveToPersonalLibrary(t, t.name);
            emit openAgentCanvasRequested(saved.id);
        });
    }
    m.addSeparator();
    QAction* impP = m.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "导入到个人库 (.json)…");
    connect(impP, &QAction::triggered, this, &AgentStorePage::importPersonalJsonAgent);
    m.execAlignedBelow(anchor, true, 4);
}

void AgentStorePage::importPersonalJsonAgent() {
    const QString fp = QFileDialog::getOpenFileName(this, "导入到个人智能体库", dataDir_, "JSON (*.json)");
    if (fp.isEmpty() || !storage_) return;
    QFile f(fp);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
    const QJsonObject gObj = obj.contains("graph") ? obj.value("graph").toObject() : obj;
    WorkflowRecord rec;
    rec.id = generateId("wf");
    rec.name = uniquePersonalName(obj.value("name").toString(QFileInfo(fp).baseName()));
    rec.description = obj.value("description").toString();
    rec.graph = WorkflowGraph::fromJson(gObj);
    storage_->saveWorkflow(rec);
    activeTab_ = StoreTab::PersonalLibrary;
    refreshStore(activeThreadWorkflowId_);
    emit libraryChanged();
}

} // namespace af
