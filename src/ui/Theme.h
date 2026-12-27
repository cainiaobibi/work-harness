#pragma once

#include <QColor>
#include <QString>

namespace af {

// Strict Monochrome Theme Palette (99% neutral grayscale, ZERO rainbow noise!)
struct ThemePalette {
    bool dark = false;

    QColor canvasBg;
    QColor canvasDot;
    QColor surface;
    QColor surfaceSubtle;
    QColor surfaceHover;
    QColor border;
    QColor borderHover;
    QColor borderStrong;

    QColor inkPrimary;
    QColor inkSecondary;
    QColor inkMuted;

    QColor wire;
    QColor wireActive;
    QColor shadow;

    QColor primaryBtnBg;
    QColor primaryBtnHover;
    QColor primaryBtnFg;

    QColor toggleOff;
    QColor toggleOn;
    QColor toggleKnob;
};

inline ThemePalette lightTheme() {
    return ThemePalette{
        false,
        QColor("#F8F8F9"), // canvasBg
        QColor("#DCDCE0"), // canvasDot
        QColor("#FFFFFF"), // surface
        QColor("#F4F4F5"), // surfaceSubtle
        QColor("#F0F0F2"), // surfaceHover
        QColor("#E5E5E8"), // border
        QColor("#D1D1D6"), // borderHover
        QColor("#141414"), // borderStrong
        QColor("#141414"), // inkPrimary
        QColor("#76767B"), // inkSecondary
        QColor("#A1A1AA"), // inkMuted
        QColor("#B8B8BF"), // wire
        QColor("#141414"), // wireActive
        QColor(0, 0, 0, 12), // shadow
        QColor("#141414"), // primaryBtnBg
        QColor("#27272A"), // primaryBtnHover
        QColor("#FFFFFF"), // primaryBtnFg
        QColor("#D4D4D8"), // toggleOff
        QColor("#141414"), // toggleOn
        QColor("#FFFFFF")  // toggleKnob
    };
}

inline ThemePalette darkTheme() {
    return ThemePalette{
        true,
        QColor("#111113"), // canvasBg
        QColor("#232327"), // canvasDot
        QColor("#18181B"), // surface
        QColor("#202024"), // surfaceSubtle
        QColor("#27272C"), // surfaceHover
        QColor("#2A2A2F"), // border
        QColor("#3A3A42"), // borderHover
        QColor("#F4F4F5"), // borderStrong
        QColor("#ECECEE"), // inkPrimary
        QColor("#8A8A93"), // inkSecondary
        QColor("#5C5C64"), // inkMuted
        QColor("#52525B"), // wire
        QColor("#F4F4F5"), // wireActive
        QColor(0, 0, 0, 50), // shadow
        QColor("#F4F4F5"), // primaryBtnBg
        QColor("#E4E4E7"), // primaryBtnHover
        QColor("#111113"), // primaryBtnFg
        QColor("#34343B"), // toggleOff
        QColor("#F4F4F5"), // toggleOn
        QColor("#111113")  // toggleKnob
    };
}

inline QString buildAppStyleSheet(const ThemePalette& t) {
    return QString(R"(
        QMainWindow, QDialog {
            background: %1;
            color: %2;
        }
        QLabel {
            color: %2;
            background: transparent;
        }
        QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox, QPlainTextEdit {
            background: %3;
            border: 1px solid %4;
            border-radius: 8px;
            padding: 6px 9px;
            color: %2;
            selection-background-color: %5;
            selection-color: %2;
        }
        QLineEdit:hover, QComboBox:hover, QSpinBox:hover, QDoubleSpinBox:hover, QPlainTextEdit:hover {
            border-color: %6;
        }
        QLineEdit:focus, QComboBox:focus, QSpinBox:focus, QDoubleSpinBox:focus, QPlainTextEdit:focus {
            border-color: %7;
        }
        QComboBox::drop-down {
            border: none;
            width: 22px;
        }
        QComboBox QAbstractItemView {
            background: %3;
            border: 1px solid %4;
            border-radius: 8px;
            padding: 4px;
            outline: none;
            color: %2;
            selection-background-color: %5;
            selection-color: %2;
        }
        QPushButton {
            background: %3;
            border: 1px solid %4;
            border-radius: 8px;
            padding: 6px 12px;
            font-weight: 500;
            color: %2;
        }
        QPushButton:hover {
            background: %5;
            border-color: %6;
        }
        QSplitter::handle {
            background: %4;
        }
        QSplitter::handle:hover {
            background: %6;
        }
        QListWidget {
            background: %3;
            border: 1px solid %4;
            border-radius: 9px;
            padding: 4px;
            outline: none;
            color: %2;
        }
        QListWidget::item {
            padding: 8px 10px;
            border-radius: 6px;
            color: %2;
        }
        QListWidget::item:hover { background: %5; }
        QListWidget::item:selected { background: %5; color: %2; font-weight: 600; }
        QScrollBar:vertical {
            background: transparent;
            width: 6px;
            margin: 2px;
        }
        QScrollBar::handle:vertical {
            background: %6;
            border-radius: 3px;
            min-height: 28px;
        }
        QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height: 0px; }
        QScrollBar:horizontal {
            background: transparent;
            height: 6px;
            margin: 2px;
        }
        QScrollBar::handle:horizontal {
            background: %6;
            border-radius: 3px;
            min-width: 28px;
        }
        QScrollBar::add-line:horizontal, QScrollBar::sub-line:horizontal { width: 0px; }
    )")
        .arg(t.canvasBg.name())      // %1
        .arg(t.inkPrimary.name())    // %2
        .arg(t.surface.name())       // %3
        .arg(t.border.name())        // %4
        .arg(t.surfaceHover.name())  // %5
        .arg(t.borderHover.name())   // %6
        .arg(t.borderStrong.name()); // %7
}

} // namespace af
