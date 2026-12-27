#include "ui/CleanMenu.h"

#include <cmath>

#include <QFontMetrics>
#include <QGuiApplication>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QShowEvent>

namespace af {

CleanMenu::CleanMenu(const ThemePalette& theme, QWidget* parent)
    : QMenu(parent), theme_(theme) {
    setWindowFlags(windowFlags() | Qt::FramelessWindowHint | Qt::NoDropShadowWindowHint);
    setAttribute(Qt::WA_TranslucentBackground, true);
    setMouseTracking(true);
    applyInternalStyle();
}

void CleanMenu::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyInternalStyle();
    for (QAction* act : actions()) {
        if (auto* sub = qobject_cast<CleanMenu*>(act->menu())) {
            sub->setTheme(theme);
        }
    }
    update();
}

void CleanMenu::applyInternalStyle() {
    // Transparent shell with exact padding = outer shadow ring + 6px inner card padding.
    // All visuals (soft shadow, rounded 1px card, hover pill, icons, check/chevron/shortcut)
    // are custom-rendered in paintEvent() for razor-sharp HiDPI quality on Windows.
    setStyleSheet(QString(
        "QMenu {"
        "  background: transparent;"
        "  border: none;"
        "  padding: %1px %2px %3px %4px;"
        "}"
        "QMenu::item {"
        "  background: transparent;"
        "  color: transparent;"
        "  padding: 7px 36px 7px 14px;"
        "  margin: 0px;"
        "  font-size: 12.5px;"
        "}"
        "QMenu::separator {"
        "  height: 1px;"
        "  margin: 5px 8px;"
        "  background: transparent;"
        "}"
    ).arg(kShadowT + kCardPadY)
     .arg(kShadowR + kCardPadX)
     .arg(kShadowB + kCardPadY + 4)
     .arg(kShadowL + kCardPadX));
}

CleanMenu* CleanMenu::addCleanMenu(const QString& title, const QIcon& icon) {
    auto* sub = new CleanMenu(theme_, this);
    sub->setTitle(title);
    if (!icon.isNull()) sub->setIcon(icon);
    addMenu(sub);
    return sub;
}

QAction* CleanMenu::addSectionTitle(const QString& title) {
    QAction* act = addAction(title);
    act->setEnabled(false);
    act->setProperty("isSectionHeader", true);
    return act;
}

void CleanMenu::setShortcutHint(QAction* action, const QString& hint) {
    if (action) action->setProperty("shortcutHint", hint);
}

QSize CleanMenu::sizeHint() const {
    QSize base = QMenu::sizeHint();

    bool hasAnyIcon = false;
    bool hasAnyCheckable = false;
    for (QAction* act : actions()) {
        if (!act->isVisible() || act->isSeparator()) continue;
        if (!act->icon().isNull()) hasAnyIcon = true;
        if (act->isCheckable()) hasAnyCheckable = true;
    }

    QFont mainFont = font();
    mainFont.setPixelSize(13);
    const QFontMetrics fm(mainFont);

    QFont hintFont = font();
    hintFont.setPixelSize(11);
    const QFontMetrics hfm(hintFont);

    int neededCardW = minCardWidth_;
    for (QAction* act : actions()) {
        if (!act->isVisible() || act->isSeparator() || act->property("isSectionHeader").toBool()) continue;
        QString label = act->text();
        label.remove('&');

        int rowW = 10 + 10; // left + right inner text padding inside item pill
        if (hasAnyIcon) rowW += 24;
        rowW += fm.horizontalAdvance(label);

        const QString hint = act->property("shortcutHint").toString();
        if (!hint.isEmpty()) {
            rowW += 20 + hfm.horizontalAdvance(hint);
            if (hasAnyCheckable) rowW += 22;
        } else if (act->menu() != nullptr || act->isCheckable()) {
            rowW += 28;
        } else {
            rowW += 10;
        }
        neededCardW = qMax(neededCardW, rowW + kCardPadX * 2);
    }

    const int neededTotalW = neededCardW + kShadowL + kShadowR;
    return QSize(qMax(base.width(), neededTotalW), base.height());
}

QPoint CleanMenu::alignedPosBelow(QWidget* anchor, bool rightAlign, int gapY) const {
    if (!anchor) return QPoint();
    const QSize sz = sizeHint();
    QPoint pt;
    if (rightAlign) {
        // Align visible card right edge flush with anchor's right edge
        const int cardW = sz.width() - kShadowL - kShadowR;
        pt = anchor->mapToGlobal(QPoint(anchor->width() - cardW - kShadowL, anchor->height() + gapY - kShadowT));
    } else {
        // Align visible card left edge flush with anchor's left edge
        pt = anchor->mapToGlobal(QPoint(-kShadowL, anchor->height() + gapY - kShadowT));
    }

    if (const QScreen* scr = QGuiApplication::screenAt(anchor->mapToGlobal(QPoint(0, 0)))) {
        const QRect avail = scr->availableGeometry();
        if (pt.x() + sz.width() > avail.right()) pt.setX(avail.right() - sz.width());
        if (pt.x() < avail.left() - kShadowL) pt.setX(avail.left() - kShadowL);
    }
    return pt;
}

QAction* CleanMenu::execAlignedBelow(QWidget* anchor, bool rightAlign, int gapY) {
    return exec(alignedPosBelow(anchor, rightAlign, gapY));
}

QAction* CleanMenu::execAlignedAbove(QWidget* anchor, bool rightAlign, int gapY) {
    if (!anchor) return exec();
    const QSize sz = sizeHint();
    const int cardW = sz.width() - kShadowL - kShadowR;
    QPoint pt;
    if (rightAlign) {
        pt = anchor->mapToGlobal(QPoint(anchor->width() - cardW - kShadowL, -sz.height() + kShadowB - gapY));
    } else {
        pt = anchor->mapToGlobal(QPoint(-kShadowL, -sz.height() + kShadowB - gapY));
    }
    if (const QScreen* scr = QGuiApplication::screenAt(anchor->mapToGlobal(QPoint(0, 0)))) {
        const QRect avail = scr->availableGeometry();
        if (pt.x() + sz.width() > avail.right()) pt.setX(avail.right() - sz.width());
        if (pt.x() < avail.left() - kShadowL) pt.setX(avail.left() - kShadowL);
        if (pt.y() < avail.top() - kShadowT) pt.setY(avail.top() - kShadowT);
    }
    return exec(pt);
}

QAction* CleanMenu::execAtPoint(const QPoint& globalPos) {
    return exec(QPoint(globalPos.x() - kShadowL, globalPos.y() - kShadowT));
}

void CleanMenu::popupAlignedBelow(QWidget* anchor, bool rightAlign, int gapY) {
    popup(alignedPosBelow(anchor, rightAlign, gapY));
}

void CleanMenu::showEvent(QShowEvent* event) {
    QMenu::showEvent(event);
    // Keep child submenu floating cleanly beside parent card instead of covering parent's chevron
    if (auto* parentMenu = qobject_cast<CleanMenu*>(parentWidget())) {
        const int parentVisibleRight = parentMenu->x() + parentMenu->width() - kShadowR;
        const int childVisibleLeft = x() + kShadowL;
        if (x() > parentMenu->x() && childVisibleLeft < parentVisibleRight + 2) {
            const int desiredX = parentVisibleRight + 2 - kShadowL;
            if (const QScreen* scr = QGuiApplication::screenAt(parentMenu->pos())) {
                if (desiredX + width() <= scr->availableGeometry().right()) {
                    move(desiredX, y());
                }
            }
        }
    }
    update();
}

void CleanMenu::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::TextAntialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    const QRectF cardRect = QRectF(rect()).adjusted(
        kShadowL + 0.5,
        kShadowT + 0.5,
        -kShadowR - 0.5,
        -kShadowB - 0.5
    );
    constexpr qreal kRadius = 12.0;

    // 1. Silky multi-pass soft ambient shadow (ZERO Win32 square drop shadow!)
    struct ShadowLayer { qreal expand; qreal offsetY; int alphaLight; int alphaDark; };
    static constexpr ShadowLayer kLayers[] = {
        { 7.5, 5.0,  4, 18 },
        { 5.0, 3.5,  6, 26 },
        { 3.0, 2.2,  9, 36 },
        { 1.5, 1.2, 12, 48 },
        { 0.5, 0.5, 14, 58 }
    };
    p.setPen(Qt::NoPen);
    for (const auto& l : kLayers) {
        QColor sc(0, 0, 0, theme_.dark ? l.alphaDark : l.alphaLight);
        p.setBrush(sc);
        QRectF sr = cardRect.adjusted(-l.expand, -l.expand + l.offsetY, l.expand, l.expand + l.offsetY);
        p.drawRoundedRect(sr, kRadius + l.expand * 0.45, kRadius + l.expand * 0.45);
    }

    // 2. Crisp floating monochrome surface + 1px hairline border on ALL 4 edges
    QPainterPath cardPath;
    cardPath.addRoundedRect(cardRect, kRadius, kRadius);
    p.fillPath(cardPath, theme_.surface);
    p.setPen(QPen(theme_.border, 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawPath(cardPath);

    // Detect left icon column for crisp vertical alignment
    bool hasAnyIcon = false;
    for (QAction* act : actions()) {
        if (!act->isVisible() || act->isSeparator()) continue;
        if (!act->icon().isNull()) hasAnyIcon = true;
    }

    QAction* hovered = activeAction();

    // 3. Custom-paint every menu item, section header, and separator with symmetric padding
    for (QAction* act : actions()) {
        if (!act->isVisible()) continue;
        const QRect geo = actionGeometry(act);
        if (!geo.isValid() || geo.height() <= 0) continue;

        const QRectF itemRect(cardRect.left() + kCardPadX, geo.top(), cardRect.width() - kCardPadX * 2.0, geo.height());

        if (act->isSeparator()) {
            const qreal y = std::floor(itemRect.center().y()) + 0.5;
            p.setPen(QPen(theme_.border, 1.0));
            p.drawLine(QPointF(cardRect.left() + 12.0, y), QPointF(cardRect.right() - 12.0, y));
            continue;
        }

        if (act->property("isSectionHeader").toBool()) {
            QFont sf = font();
            sf.setPixelSize(11);
            sf.setWeight(QFont::Medium);
            p.setFont(sf);
            p.setPen(theme_.inkMuted);
            p.drawText(QRectF(itemRect.left() + 10.0, itemRect.top() + 3.0, itemRect.width() - 20.0, itemRect.height() - 3.0),
                       Qt::AlignVCenter | Qt::AlignLeft, act->text());
            continue;
        }

        const bool isHovered = (act == hovered && act->isEnabled());
        if (isHovered) {
            p.setPen(Qt::NoPen);
            p.setBrush(theme_.surfaceHover);
            p.drawRoundedRect(itemRect.adjusted(0.0, 1.0, 0.0, -1.0), 7.0, 7.0);
        }

        qreal textX = itemRect.left() + 10.0;
        if (hasAnyIcon) {
            if (!act->icon().isNull()) {
                const QRect iconRect(qRound(textX), qRound(itemRect.center().y() - 7.0), 14, 14);
                act->icon().paint(&p, iconRect, Qt::AlignCenter, act->isEnabled() ? QIcon::Normal : QIcon::Disabled);
            }
            textX += 24.0;
        }

        qreal rightEdge = itemRect.right() - 10.0;

        // Rightmost column: Submenu chevron OR Checked vector checkmark (reserve column when checkables exist)
        if (act->menu() != nullptr) {
            const QRectF chevRect(rightEdge - 13.0, itemRect.center().y() - 6.5, 13.0, 13.0);
            paintVectorIcon(&p, IconId::ChevronRight, chevRect, theme_.inkMuted, 1.6);
            rightEdge -= 20.0;
        } else if (act->isCheckable()) {
            if (act->isChecked()) {
                const QRectF chkRect(rightEdge - 14.0, itemRect.center().y() - 7.0, 14.0, 14.0);
                paintVectorIcon(&p, IconId::Check, chkRect, theme_.inkPrimary, 1.85);
            }
            rightEdge -= 22.0;
        }

        // Muted right tag / shortcut hint (lines up cleanly right beside check column!)
        const QString hint = act->property("shortcutHint").toString();
        if (!hint.isEmpty()) {
            QFont hf = font();
            hf.setPixelSize(11);
            hf.setWeight(QFont::Normal);
            p.setFont(hf);
            p.setPen(theme_.inkMuted);
            const int hw = p.fontMetrics().horizontalAdvance(hint);
            p.drawText(QRectF(rightEdge - hw - 2.0, itemRect.top(), hw + 2.0, itemRect.height()),
                       Qt::AlignVCenter | Qt::AlignRight, hint);
            rightEdge -= (hw + 12.0);
        }

        // Action label text
        QString label = act->text();
        label.remove('&');

        QFont tf = font();
        tf.setPixelSize(act->isEnabled() ? 13 : 11);
        tf.setWeight((act->isCheckable() && act->isChecked()) ? QFont::Medium : QFont::Normal);
        p.setFont(tf);
        p.setPen(act->isEnabled() ? theme_.inkPrimary : theme_.inkMuted);
        p.drawText(QRectF(textX, itemRect.top(), qMax(10.0, rightEdge - textX), itemRect.height()),
                   Qt::AlignVCenter | Qt::AlignLeft, label);
    }
}

} // namespace af
