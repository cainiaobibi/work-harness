#pragma once

#include "ui/Theme.h"
#include "ui/VectorIcons.h"

#include <QMenu>
#include <QPoint>
#include <QSize>
#include <QWidget>

namespace af {

// Apple / Codex / Linear-grade translucent floating monochrome menu.
// Completely eliminates Windows native CS_DROPSHADOW square dark boxes,
// clipped rounded borders, raw Win32 submenu triangles, and mismatched checkmarks.
class CleanMenu : public QMenu {
    Q_OBJECT
public:
    explicit CleanMenu(const ThemePalette& theme, QWidget* parent = nullptr);

    void setTheme(const ThemePalette& theme);
    void setMinCardWidth(int widthPx) { minCardWidth_ = widthPx; }

    // Creates a child submenu with identical translucent floating styling.
    CleanMenu* addCleanMenu(const QString& title, const QIcon& icon = QIcon());

    // Adds a subtle non-clickable monochrome section title row (e.g. "我的智能体").
    QAction* addSectionTitle(const QString& title);

    // Convenience helper to attach a right-aligned muted shortcut/tag label (e.g. "Ctrl+S", "4 节点").
    static void setShortcutHint(QAction* action, const QString& hint);

    // Executes the menu aligned flush to the visible card edge below or above anchor widget.
    QAction* execAlignedBelow(QWidget* anchor, bool rightAlign = false, int gapY = 6);
    QAction* execAlignedAbove(QWidget* anchor, bool rightAlign = false, int gapY = 6);

    // Executes the menu at a scene/global point (compensating transparent shadow margin).
    QAction* execAtPoint(const QPoint& globalPos);

    // Popup non-blocking (for automated QA screenshots or floating overlays).
    void popupAlignedBelow(QWidget* anchor, bool rightAlign = false, int gapY = 6);

    QSize sizeHint() const override;

protected:
    void paintEvent(QPaintEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    static constexpr int kShadowL = 12;
    static constexpr int kShadowT = 8;
    static constexpr int kShadowR = 12;
    static constexpr int kShadowB = 14;
    static constexpr int kCardPadX = 6;
    static constexpr int kCardPadY = 6;

    QPoint alignedPosBelow(QWidget* anchor, bool rightAlign, int gapY) const;
    void applyInternalStyle();

    ThemePalette theme_;
    int minCardWidth_ = 188;
};

} // namespace af
