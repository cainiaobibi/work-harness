#pragma once

#include "core/Models.h"

#include <QAbstractButton>
#include <QColor>
#include <QIcon>
#include <QPainter>
#include <QPixmap>
#include <QRectF>
#include <QString>
#include <QWidget>

namespace af {

enum class IconId {
    Crown,
    Bot,
    Shield,
    Play,
    Stop,
    GitBranch,
    Repeat,
    UserCheck,
    Flag,
    Wrench,
    Plus,
    Save,
    Trash,
    Copy,
    Bookmark,
    Sliders,
    Cpu,
    Package,
    Focus,
    ZoomIn,
    ZoomOut,
    ChevronLeft,
    ChevronRight,
    ChevronDown,
    ChevronUp,
    Scissors,
    Lock,
    Filter,
    ArrowUp,
    ArrowDown,
    Eye,
    EyeOff,
    Close,
    Sparkles,
    Check,
    FolderPlus,
    Layers,
    History,
    Terminal,
    Scale,
    FileCheck,
    Settings,
    WinMinimize,
    WinMaximize,
    WinRestore,
    WinClose,
    PanelLeft,
    PanelRight,
    MessageSquare,
    Folder,
    Sun,
    Moon,
    Paperclip,
    AtSign,
    Globe,
    Zap,
    Plug,
    Blocks,
    SlashSquare
};

// Crisp HiDPI Lucide-style stroke vector icon renderer (ZERO ugly OS emojis!)
void paintVectorIcon(QPainter* p, IconId id, const QRectF& rect, const QColor& color, qreal strokeWidth = 1.65);
QPixmap renderVectorPixmap(IconId id, int sizePx, const QColor& color, qreal strokeWidth = 1.65);
QIcon renderVectorIcon(IconId id, const QColor& color = QColor("#475467"), int sizePx = 16);
QIcon renderAppLogoIcon();
QIcon renderSquircleNodeIcon(NodeType type, int sizePx = 24);
IconId nodeTypeIconId(NodeType type);

// Monochrome minimal pill toggle switch (matches Codex Quiet Light & Dark)
class ToggleSwitch : public QAbstractButton {
    Q_OBJECT
public:
    explicit ToggleSwitch(QWidget* parent = nullptr);
    void setColors(const QColor& offBg, const QColor& onBg, const QColor& knob);
    QSize sizeHint() const override { return QSize(34, 19); }

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    QColor offBg_{"#D4D4D8"};
    QColor onBg_{"#141414"};
    QColor knob_{"#FFFFFF"};
};

} // namespace af
