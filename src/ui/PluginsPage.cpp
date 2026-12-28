#include "ui/PluginsPage.h"

#include "core/CodexTools.h"
#include "core/McpClient.h"
#include "core/SecurityUtils.h"
#include "ui/CleanMenu.h"
#include "ui/VectorIcons.h"

#include <QCheckBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QLinearGradient>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QRadialGradient>
#include <QResizeEvent>
#include <QSet>
#include <QUrl>
#include <algorithm>
#include <functional>

namespace af {

namespace {

void clearPluginLayout(QLayout* lay) {
    if (!lay) return;
    while (QLayoutItem* it = lay->takeAt(0)) {
        if (QLayout* sub = it->layout()) {
            clearPluginLayout(sub);
            delete sub;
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

QIcon makePluginSearchIcon(const QColor& color, int sizePx = 14) {
    const qreal dpr = 2.0;
    QPixmap pm(qRound(sizePx * dpr), qRound(sizePx * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(color, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    p.setBrush(Qt::NoBrush);
    const qreal s = sizePx;
    p.drawEllipse(QRectF(s * 0.16, s * 0.16, s * 0.50, s * 0.50));
    p.drawLine(QPointF(s * 0.60, s * 0.60), QPointF(s * 0.84, s * 0.84));
    return QIcon(pm);
}

QString categoryLabelZh(const QString& cat) {
    const QString c = cat.trimmed().toLower();
    if (c == "writing" || c == "novel" || c == "creative") return "写作与创作";
    if (c == "knowledge" || c == "rag" || c == "memory" || c == "data") return "知识与数据";
    if (c == "dev" || c == "developer" || c == "code" || c == "engineering") return "开发工具";
    if (c == "productivity" || c == "office" || c == "collab") return "效率协作";
    if (c == "research" || c == "web" || c == "search") return "研究与检索";
    if (c == "media" || c == "design" || c == "video") return "设计与媒体";
    if (c == "general" || c.isEmpty()) return "通用套件";
    return cat.trimmed();
}

IconId iconForPluginCategory(const QString& cat) {
    const QString c = cat.trimmed().toLower();
    if (c == "writing" || c == "novel" || c == "creative") return IconId::Bookmark;
    if (c == "knowledge" || c == "rag" || c == "memory" || c == "data") return IconId::Layers;
    if (c == "dev" || c == "developer" || c == "code" || c == "engineering") return IconId::Terminal;
    if (c == "productivity" || c == "office" || c == "collab") return IconId::Zap;
    if (c == "research" || c == "web" || c == "search") return IconId::Globe;
    return IconId::Blocks;
}

struct GlossyPalette {
    QColor topLeft;
    QColor bottomRight;
    QColor glow;
};

GlossyPalette glossyPaletteForCategory(const QString& cat) {
    const QString c = cat.trimmed().toLower();
    if (c == "writing" || c == "novel" || c == "creative") {
        return {QColor("#6366F1"), QColor("#4338CA"), QColor("#C4B5FD")};
    }
    if (c == "knowledge" || c == "rag" || c == "memory" || c == "data") {
        return {QColor("#22C55E"), QColor("#15803D"), QColor("#86EFAC")};
    }
    if (c == "dev" || c == "developer" || c == "code" || c == "engineering") {
        return {QColor("#3B82F6"), QColor("#1D4ED8"), QColor("#93C5FD")};
    }
    if (c == "productivity" || c == "office" || c == "collab") {
        return {QColor("#F59E0B"), QColor("#D97706"), QColor("#FDE68A")};
    }
    if (c == "research" || c == "web" || c == "search") {
        return {QColor("#06B6D4"), QColor("#0369A1"), QColor("#A5F3FC")};
    }
    if (c == "media" || c == "design" || c == "video") {
        return {QColor("#EC4899"), QColor("#9D174D"), QColor("#FBCFE8")};
    }
    return {QColor("#60A5FA"), QColor("#6366F1"), QColor("#E0E7FF")};
}

QPixmap loadPluginCustomIcon(const QString& installDir, const QString& manifestJson, int sizePx) {
    if (installDir.trimmed().isEmpty() || manifestJson.trimmed().isEmpty()) return {};
    const QJsonObject mf = QJsonDocument::fromJson(manifestJson.toUtf8()).object();
    const QString rel = mf.value("icon").toString().trimmed();
    if (rel.isEmpty() || rel.contains("://")) return {};
    QString absPath;
    if (!SecurityUtils::resolvePathInsideRoot(installDir, rel, absPath)) return {};
    if (!QFileInfo(absPath).isFile()) return {};
    QPixmap src(absPath);
    if (src.isNull()) return {};
    const qreal dpr = 2.0;
    const int target = qRound(sizePx * dpr);
    QPixmap scaled = src.scaled(target, target, Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
    scaled.setDevicePixelRatio(dpr);
    return scaled;
}

QString safetyLabelZh(const QString& level) {
    if (level == "readonly") return "只读";
    if (level == "high_risk") return "高危";
    return "写入";
}

class PluginElidedLabel : public QLabel {
public:
    explicit PluginElidedLabel(const QString& text, QWidget* parent = nullptr)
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
        return QSize(qMin(220, fm.horizontalAdvance(fullText_)), fm.height() + 2);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        p.setFont(font());
        p.setPen(palette().color(QPalette::WindowText));
        const QString elided = fontMetrics().elidedText(fullText_, Qt::ElideRight, qMax(0, width() - 2));
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

private:
    QString fullText_;
};

// High-craft Codex-grade glossy 38x38 / 50x50 squircle icon
class GlossyPluginIcon : public QWidget {
public:
    GlossyPluginIcon(const QPixmap& customPm,
                     const QString& category,
                     bool enabled,
                     int sizePx,
                     QWidget* parent = nullptr)
        : QWidget(parent),
          customPm_(customPm),
          category_(category),
          enabled_(enabled),
          sizePx_(sizePx) {
        setFixedSize(sizePx, sizePx);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setRenderHint(QPainter::SmoothPixmapTransform, true);

        const QRectF r(0.5, 0.5, width() - 1.0, height() - 1.0);
        const qreal rad = sizePx_ * 0.26;
        QPainterPath clip;
        clip.addRoundedRect(r, rad, rad);

        p.save();
        p.setClipPath(clip);
        if (!enabled_) p.setOpacity(0.45);

        if (!customPm_.isNull()) {
            p.drawPixmap(rect(), customPm_);
        } else {
            const GlossyPalette gp = glossyPaletteForCategory(category_);
            QLinearGradient bg(r.topLeft(), r.bottomRight());
            bg.setColorAt(0.0, gp.topLeft);
            bg.setColorAt(1.0, gp.bottomRight);
            p.fillRect(r, bg);

            QRadialGradient bloom(r.left() + r.width() * 0.25, r.top() + r.height() * 0.18, r.width() * 0.78);
            QColor g0 = gp.glow;
            g0.setAlpha(120);
            QColor g1 = gp.glow;
            g1.setAlpha(0);
            bloom.setColorAt(0.0, g0);
            bloom.setColorAt(1.0, g1);
            p.fillRect(r, bloom);

            const int glyphPx = qRound(sizePx_ * 0.50);
            const qreal off = (sizePx_ - glyphPx) * 0.5;
            paintVectorIcon(&p, iconForPluginCategory(category_), QRectF(off, off, glyphPx, glyphPx), QColor("#FFFFFF"), 1.75);
        }
        p.restore();

        p.setPen(QPen(QColor(255, 255, 255, enabled_ ? 40 : 18), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(clip);
    }

private:
    QPixmap customPm_;
    QString category_;
    bool enabled_ = true;
    int sizePx_ = 38;
};

// Pure Codex Desktop Borderless 2-Column Row (exact ~355px half-width, subtle hover wash, zero outer border!)
class CodexPluginRow : public QFrame {
public:
    CodexPluginRow(const ThemePalette& theme, std::function<void()> onClick, QWidget* parent = nullptr)
        : QFrame(parent), theme_(theme), onClick_(std::move(onClick)) {
        if (onClick_) setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(60);
    }

protected:
    void enterEvent(QEnterEvent* e) override { hovered_ = true; update(); QFrame::enterEvent(e); }
    void leaveEvent(QEvent* e) override { hovered_ = false; update(); QFrame::leaveEvent(e); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick_) {
            QWidget* child = childAt(e->pos());
            bool hitBtn = false;
            for (QWidget* w = child; w && w != this; w = w->parentWidget()) {
                if (qobject_cast<QAbstractButton*>(w)) { hitBtn = true; break; }
            }
            if (!hitBtn) onClick_();
        }
        QFrame::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        if (!hovered_) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(theme_.dark ? QColor(255, 255, 255, 11) : QColor(15, 23, 42, 9));
        p.drawRoundedRect(QRectF(rect()), 11.0, 11.0);
    }

private:
    ThemePalette theme_;
    bool hovered_ = false;
    std::function<void()> onClick_;
};

// Invisible equal-width placeholder so a single odd item NEVER stretches past 50% width!
QWidget* makeGridSpacerPlaceholder(QWidget* parent) {
    auto* sp = new QWidget(parent);
    sp->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    sp->setFixedHeight(60);
    sp->setStyleSheet("background: transparent;");
    return sp;
}

} // namespace

// ==================== Atmospheric Codex Desktop Hero Showcase Banner ====================
class PluginHeroBanner : public QWidget {
public:
    struct SlideView {
        QPixmap iconPm;
        QString category;
        QString pluginName;
        QString promptText;
        QString ctaLabel;
        int paletteIndex = 0;
    };

    PluginHeroBanner(std::function<void()> onCtaClick,
                     std::function<void(int)> onDotSelect,
                     QWidget* parent = nullptr)
        : QWidget(parent),
          onCtaClick_(std::move(onCtaClick)),
          onDotSelect_(std::move(onDotSelect)) {
        setFixedHeight(224);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMouseTracking(true);
        setAttribute(Qt::WA_Hover, true);

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(36, 20, 44, 20);
        root->setSpacing(18);
        root->setAlignment(Qt::AlignCenter);

        promptPill_ = new QFrame(this);
        promptPill_->setObjectName("heroPromptPill");
        promptPill_->setMaximumWidth(560);
        auto* pl = new QHBoxLayout(promptPill_);
        pl->setContentsMargins(14, 10, 16, 10);
        pl->setSpacing(9);

        pillIconHost_ = new QWidget(promptPill_);
        pillIconHost_->setFixedSize(20, 20);
        pillIconHost_->setStyleSheet("background: transparent;");
        pillIconLay_ = new QHBoxLayout(pillIconHost_);
        pillIconLay_->setContentsMargins(0, 0, 0, 0);
        pl->addWidget(pillIconHost_, 0, Qt::AlignVCenter);

        pillPluginLbl_ = new QLabel(promptPill_);
        pillPluginLbl_->setStyleSheet("font-size:13px; font-weight:500; color:rgba(255,255,255,0.62); background:transparent;");
        pl->addWidget(pillPluginLbl_, 0, Qt::AlignVCenter);

        pillPromptLbl_ = new PluginElidedLabel("", promptPill_);
        pillPromptLbl_->setStyleSheet("font-size:13px; font-weight:500; color:#F5F5F7; background:transparent;");
        pl->addWidget(pillPromptLbl_, 1, Qt::AlignVCenter);

        root->addWidget(promptPill_, 0, Qt::AlignHCenter);

        ctaBtn_ = new QPushButton("在对话中试用", this);
        ctaBtn_->setFixedHeight(34);
        ctaBtn_->setCursor(Qt::PointingHandCursor);
        ctaBtn_->setStyleSheet(
            "QPushButton { background:#FFFFFF; color:#111113; border:none; border-radius:17px; padding:0 18px; font-size:12.5px; font-weight:600; }"
            "QPushButton:hover { background:#EAECEF; }"
        );
        connect(ctaBtn_, &QPushButton::clicked, this, [this]() {
            if (onCtaClick_) onCtaClick_();
        });
        root->addWidget(ctaBtn_, 0, Qt::AlignHCenter);

        updatePillChrome();
    }

    void setTheme(const ThemePalette& th) {
        theme_ = th;
        updatePillChrome();
        update();
    }

    void setSlide(const SlideView& slide, int index, int totalCount) {
        slide_ = slide;
        slideIndex_ = index;
        slideCount_ = qMax(1, totalCount);

        clearPluginLayout(pillIconLay_);
        pillIconLay_->addWidget(new GlossyPluginIcon(slide_.iconPm, slide_.category, true, 20, pillIconHost_));

        pillPluginLbl_->setText(slide_.pluginName);
        pillPluginLbl_->setVisible(!slide_.pluginName.isEmpty());
        pillPromptLbl_->setFullText(slide_.promptText);

        const QFontMetrics fm(pillPromptLbl_->font());
        const int nameW = slide_.pluginName.isEmpty() ? 0 : (QFontMetrics(pillPluginLbl_->font()).horizontalAdvance(slide_.pluginName) + 10);
        const int promptW = fm.horizontalAdvance(slide_.promptText);
        const int idealW = qBound(280, 20 + 9 + nameW + promptW + 40, 560);
        promptPill_->setFixedWidth(idealW);

        ctaBtn_->setText(" " + (slide_.ctaLabel.isEmpty() ? QString("在对话中试用") : slide_.ctaLabel));
        ctaBtn_->setIcon(renderVectorIcon(
            slide_.ctaLabel.contains("安装") ? IconId::Plus : IconId::MessageSquare,
            QColor("#111113"), 13));
        update();
    }

    bool isHovered() const { return hovered_; }

protected:
    void enterEvent(QEnterEvent* e) override { hovered_ = true; QWidget::enterEvent(e); }
    void leaveEvent(QEvent* e) override { hovered_ = false; QWidget::leaveEvent(e); }

    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && slideCount_ > 1) {
            const int idx = hitTestDot(e->pos());
            if (idx >= 0 && onDotSelect_) { onDotSelect_(idx); return; }
        }
        QWidget::mouseReleaseEvent(e);
    }

    void mouseMoveEvent(QMouseEvent* e) override {
        if (slideCount_ > 1 && hitTestDot(e->pos()) >= 0) setCursor(Qt::PointingHandCursor);
        else unsetCursor();
        QWidget::mouseMoveEvent(e);
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF r(0.5, 0.5, width() - 1.0, height() - 1.0);
        QPainterPath clip;
        clip.addRoundedRect(r, 16.0, 16.0);

        p.save();
        p.setClipPath(clip);

        const int pal = slide_.paletteIndex % 3;
        QColor base0, base1, bloomA, bloomB, bloomC;
        if (pal == 0) {
            base0 = QColor("#18254A");
            base1 = QColor("#121A36");
            bloomA = QColor(124, 112, 198, 138);
            bloomB = QColor(72, 112, 214, 112);
            bloomC = QColor(186, 152, 218, 86);
        } else if (pal == 1) {
            base0 = QColor("#122B3E");
            base1 = QColor("#0F1B2E");
            bloomA = QColor(56, 154, 198, 128);
            bloomB = QColor(88, 126, 224, 108);
            bloomC = QColor(118, 206, 214, 72);
        } else {
            base0 = QColor("#291C42");
            base1 = QColor("#16162A");
            bloomA = QColor(168, 116, 198, 128);
            bloomB = QColor(98, 112, 212, 102);
            bloomC = QColor(224, 166, 196, 68);
        }

        QLinearGradient bg(r.topLeft(), r.bottomRight());
        bg.setColorAt(0.0, base0);
        bg.setColorAt(1.0, base1);
        p.fillRect(r, bg);

        auto paintBloom = [&](qreal cx, qreal cy, qreal rx, qreal ry, const QColor& col) {
            p.save();
            p.translate(r.left() + r.width() * cx, r.top() + r.height() * cy);
            p.scale(1.0, ry / qMax(1.0, rx));
            QRadialGradient g(0, 0, rx);
            g.setColorAt(0.0, col);
            QColor mid = col; mid.setAlpha(col.alpha() / 3);
            g.setColorAt(0.55, mid);
            QColor end = col; end.setAlpha(0);
            g.setColorAt(1.0, end);
            p.setPen(Qt::NoPen);
            p.setBrush(g);
            p.drawEllipse(QPointF(0, 0), rx, rx);
            p.restore();
        };

        const qreal w = r.width();
        const qreal h = r.height();
        paintBloom(0.68, 0.24, w * 0.42, h * 0.72, bloomA);
        paintBloom(0.28, 0.74, w * 0.44, h * 0.68, bloomB);
        paintBloom(0.76, 0.78, w * 0.30, h * 0.56, bloomC);

        QPainterPath veil;
        veil.moveTo(r.left() + w * 0.08, r.bottom());
        veil.cubicTo(r.left() + w * 0.24, r.top() + h * 0.18,
                     r.left() + w * 0.54, r.top() + h * 0.62,
                     r.right() - w * 0.10, r.top());
        veil.lineTo(r.right(), r.top());
        veil.lineTo(r.right(), r.bottom());
        veil.closeSubpath();
        QLinearGradient vg(r.topLeft(), r.bottomRight());
        vg.setColorAt(0.0, QColor(255, 255, 255, 18));
        vg.setColorAt(0.5, QColor(255, 255, 255, 7));
        vg.setColorAt(1.0, QColor(0, 0, 0, 26));
        p.fillPath(veil, vg);

        if (slideCount_ > 1) {
            const qreal spacing = 11.0;
            const qreal totalH = (slideCount_ - 1) * spacing;
            const qreal startY = r.center().y() - totalH * 0.5;
            const qreal x = r.right() - 18.0;
            p.setPen(Qt::NoPen);
            for (int i = 0; i < slideCount_; ++i) {
                const bool act = (i == slideIndex_);
                p.setBrush(act ? QColor(255, 255, 255, 235) : QColor(255, 255, 255, 72));
                const qreal rad = act ? 2.6 : 2.1;
                p.drawEllipse(QPointF(x, startY + i * spacing), rad, rad);
            }
        }
        p.restore();

        p.setPen(QPen(theme_.dark ? QColor(255, 255, 255, 22) : QColor(15, 23, 42, 24), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(clip);
    }

private:
    void updatePillChrome() {
        if (!promptPill_) return;
        promptPill_->setStyleSheet(
            "#heroPromptPill {"
            "  background: rgba(16, 18, 26, 0.74);"
            "  border: 1px solid rgba(255, 255, 255, 0.14);"
            "  border-radius: 12px;"
            "}"
        );
    }

    int hitTestDot(const QPoint& pt) const {
        if (slideCount_ <= 1) return -1;
        const qreal spacing = 11.0;
        const qreal totalH = (slideCount_ - 1) * spacing;
        const qreal startY = rect().center().y() - totalH * 0.5;
        const qreal x = rect().right() - 18.0;
        if (qAbs(pt.x() - x) > 14) return -1;
        for (int i = 0; i < slideCount_; ++i) {
            if (qAbs(pt.y() - (startY + i * spacing)) <= 5.5) return i;
        }
        return -1;
    }

    ThemePalette theme_ = darkTheme();
    SlideView slide_;
    int slideIndex_ = 0;
    int slideCount_ = 1;
    bool hovered_ = false;
    std::function<void()> onCtaClick_;
    std::function<void(int)> onDotSelect_;

    QFrame* promptPill_ = nullptr;
    QWidget* pillIconHost_ = nullptr;
    QHBoxLayout* pillIconLay_ = nullptr;
    QLabel* pillPluginLbl_ = nullptr;
    PluginElidedLabel* pillPromptLbl_ = nullptr;
    QPushButton* ctaBtn_ = nullptr;
};

// ==================== Centered Plugin Detail Sheet Modal ====================
class PluginDetailModalOverlay : public QWidget {
public:
    explicit PluginDetailModalOverlay(std::function<void()> onDismiss, QWidget* parent = nullptr)
        : QWidget(parent), onDismiss_(std::move(onDismiss)) {
        setAttribute(Qt::WA_StyledBackground, false);
        cardBox_ = new QFrame(this);
        cardBox_->setObjectName("pluginDetailModalCard");
        cardLay_ = new QVBoxLayout(cardBox_);
        cardLay_->setContentsMargins(0, 0, 0, 0);
        cardLay_->setSpacing(0);
    }

    QFrame* cardBox() const { return cardBox_; }
    QVBoxLayout* cardLayout() const { return cardLay_; }

    void setTheme(const ThemePalette& th) {
        theme_ = th;
        cardBox_->setStyleSheet(QString(
            "#pluginDetailModalCard { background:%1; border:1px solid %2; border-radius:16px; }"
        ).arg(th.dark ? QString("#18181C") : QString("#FFFFFF"),
              th.dark ? QString("#2C2C34") : QString("#E3E5EC")));
        update();
    }

    void layoutModalGeometry() {
        const int W = width();
        const int H = height();
        if (W <= 0 || H <= 0) return;
        const int mw = qMin(640, qMax(380, W - 48));
        const int mh = qMin(660, qMax(380, H - 48));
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
        p.fillRect(rect(), theme_.dark ? QColor(5, 6, 9, 184) : QColor(15, 23, 42, 96));

        const QRectF cr = QRectF(cardBox_->geometry());
        p.setPen(Qt::NoPen);
        for (int i = 0; i < 4; ++i) {
            const qreal exp = (4 - i) * 4.5;
            const int alpha = theme_.dark ? (14 + i * 10) : (6 + i * 5);
            p.setBrush(QColor(0, 0, 0, alpha));
            p.drawRoundedRect(cr.adjusted(-exp, -exp + 5.0, exp, exp + 9.0), 16.0 + exp * 0.4, 16.0 + exp * 0.4);
        }
    }

private:
    ThemePalette theme_ = darkTheme();
    std::function<void()> onDismiss_;
    QFrame* cardBox_ = nullptr;
    QVBoxLayout* cardLay_ = nullptr;
};

// ==================== PluginsPage ====================

PluginsPage::PluginsPage(Storage* storage, const QString& dataDir, QWidget* parent)
    : QWidget(parent),
      storage_(storage),
      dataDir_(dataDir) {
    setObjectName("pluginsDirectoryPage");
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    pageHost_ = new QWidget(scrollArea_);
    pageHost_->setObjectName("pluginsScrollHost");
    auto* outerLay = new QHBoxLayout(pageHost_);
    outerLay->setContentsMargins(32, 34, 32, 52);
    outerLay->setSpacing(0);

    // Pure Codex Desktop centered column (740px)
    centerWrap_ = new QWidget(pageHost_);
    centerWrap_->setMaximumWidth(740);
    centerWrap_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    centerWrap_->setStyleSheet("background: transparent;");

    rootContentLay_ = new QVBoxLayout(centerWrap_);
    rootContentLay_->setContentsMargins(0, 0, 0, 0);
    rootContentLay_->setSpacing(0);

    // 1. Centered Editorial Title
    heroTitleLbl_ = new QLabel("让 织枢 按你的方式工作", centerWrap_);
    heroTitleLbl_->setAlignment(Qt::AlignCenter);
    rootContentLay_->addWidget(heroTitleLbl_);
    rootContentLay_->addSpacing(24);

    // 2. Single-Row Search Bar + Dropdown Pills + Compact '+' Install Trigger
    auto* barRow = new QHBoxLayout();
    barRow->setContentsMargins(0, 0, 0, 0);
    barRow->setSpacing(8);

    searchEd_ = new QLineEdit(centerWrap_);
    searchEd_->setPlaceholderText("搜索插件");
    searchEd_->setClearButtonEnabled(true);
    searchEd_->setFixedHeight(36);
    searchIconAct_ = searchEd_->addAction(makePluginSearchIcon(theme_.inkMuted, 13), QLineEdit::LeadingPosition);
    connect(searchEd_, &QLineEdit::textChanged, this, [this]() { rebuildDirectorySections(); });
    barRow->addWidget(searchEd_, 1);

    sourceDropBtn_ = new QPushButton("全部来源 ⌄", centerWrap_);
    sourceDropBtn_->setFixedHeight(36);
    sourceDropBtn_->setCursor(Qt::PointingHandCursor);
    connect(sourceDropBtn_, &QPushButton::clicked, this, [this]() { showSourceFilterMenu(sourceDropBtn_); });
    barRow->addWidget(sourceDropBtn_);

    catDropBtn_ = new QPushButton("全部 ⌄", centerWrap_);
    catDropBtn_->setFixedHeight(36);
    catDropBtn_->setCursor(Qt::PointingHandCursor);
    connect(catDropBtn_, &QPushButton::clicked, this, [this]() { showCategoryFilterMenu(catDropBtn_); });
    barRow->addWidget(catDropBtn_);

    installBtn_ = new QPushButton(centerWrap_);
    installBtn_->setFixedSize(36, 36);
    installBtn_->setCursor(Qt::PointingHandCursor);
    installBtn_->setToolTip("安装或链接本地插件目录");
    connect(installBtn_, &QPushButton::clicked, this, [this]() { showInstallMenu(installBtn_); });
    barRow->addWidget(installBtn_);

    rootContentLay_->addLayout(barRow);
    rootContentLay_->addSpacing(18);

    // 3. Full-Width Atmospheric Hero Showcase Banner
    heroBanner_ = new PluginHeroBanner(
        [this]() {
            if (heroSlides_.empty()) return;
            const auto& sl = heroSlides_[qBound(0, activeSlideIdx_, static_cast<int>(heroSlides_.size()) - 1)];
            if (sl.isInstallAction) openInstallLocalPluginDialog(true);
            else if (!sl.workflowId.isEmpty()) emit summonWorkflowRequested(sl.workflowId, sl.promptText);
            else if (!sl.pluginId.isEmpty() && storage_) {
                if (const auto p = storage_->getPlugin(sl.pluginId)) openDetailModal(*p);
            }
        },
        [this](int idx) {
            if (idx < 0 || idx >= static_cast<int>(heroSlides_.size())) return;
            activeSlideIdx_ = idx;
            const auto& sl = heroSlides_[activeSlideIdx_];
            PluginHeroBanner::SlideView sv;
            sv.iconPm = loadPluginCustomIcon(sl.installDir, sl.manifestJson, 20);
            sv.category = sl.category;
            sv.pluginName = sl.pluginName;
            sv.promptText = sl.promptText;
            sv.ctaLabel = sl.ctaLabel;
            sv.paletteIndex = sl.paletteIndex;
            heroBanner_->setSlide(sv, activeSlideIdx_, static_cast<int>(heroSlides_.size()));
        },
        centerWrap_);
    rootContentLay_->addWidget(heroBanner_);
    rootContentLay_->addSpacing(28);

    // 4. Strict 50%/50% 2-Column Borderless Directory Sections
    sectionsHost_ = new QWidget(centerWrap_);
    sectionsHost_->setStyleSheet("background: transparent;");
    sectionsLay_ = new QVBoxLayout(sectionsHost_);
    sectionsLay_->setContentsMargins(0, 0, 0, 0);
    sectionsLay_->setSpacing(26);
    rootContentLay_->addWidget(sectionsHost_);
    rootContentLay_->addStretch(1);

    outerLay->addStretch(1);
    outerLay->addWidget(centerWrap_, 100);
    outerLay->addStretch(1);

    scrollArea_->setWidget(pageHost_);
    root->addWidget(scrollArea_, 1);

    detailOverlay_ = new PluginDetailModalOverlay([this]() { closeDetailModal(); }, this);
    detailOverlay_->hide();

    heroTimer_ = new QTimer(this);
    heroTimer_->setInterval(6500);
    connect(heroTimer_, &QTimer::timeout, this, [this]() {
        if (!isVisible() || heroSlides_.size() <= 1) return;
        if (heroBanner_ && heroBanner_->isHovered()) return;
        if (detailOverlay_ && detailOverlay_->isVisible()) return;
        activeSlideIdx_ = (activeSlideIdx_ + 1) % static_cast<int>(heroSlides_.size());
        const auto& sl = heroSlides_[activeSlideIdx_];
        PluginHeroBanner::SlideView sv;
        sv.iconPm = loadPluginCustomIcon(sl.installDir, sl.manifestJson, 20);
        sv.category = sl.category;
        sv.pluginName = sl.pluginName;
        sv.promptText = sl.promptText;
        sv.ctaLabel = sl.ctaLabel;
        sv.paletteIndex = sl.paletteIndex;
        heroBanner_->setSlide(sv, activeSlideIdx_, static_cast<int>(heroSlides_.size()));
    });
    heroTimer_->start();

    applyThemeStyles();
    refreshPlugins();
}

void PluginsPage::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    rebuildDirectorySections();
    if (detailOverlay_) {
        detailOverlay_->setTheme(theme_);
        if (detailOverlay_->isVisible() && !activeDetailPluginId_.isEmpty() && storage_) {
            if (const auto fresh = storage_->getPlugin(activeDetailPluginId_)) openDetailModal(*fresh);
        }
    }
}

void PluginsPage::setWorkspaceRoot(const QString& workspaceRoot) {
    if (workspaceRoot_ == workspaceRoot) return;
    workspaceRoot_ = workspaceRoot;
}

void PluginsPage::refreshPlugins() {
    plugins_ = storage_ ? storage_->listPlugins() : std::vector<PluginRecord>{};
    scanWorkspacePlugins();
    rebuildHeroSlides();
    updateFilterDropdownLabels();
    rebuildDirectorySections();

    if (detailOverlay_ && detailOverlay_->isVisible() && !activeDetailPluginId_.isEmpty()) {
        const auto fresh = storage_ ? storage_->getPlugin(activeDetailPluginId_) : std::nullopt;
        if (fresh.has_value()) openDetailModal(*fresh);
        else closeDetailModal();
    }
}

void PluginsPage::openPluginDetailById(const QString& pluginId) {
    if (pluginId.trimmed().isEmpty() || !storage_) return;
    refreshPlugins();
    if (const auto p = storage_->getPlugin(pluginId.trimmed())) openDetailModal(*p);
}

void PluginsPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    positionDetailModal();
    const int avail = qMin(width() - 64, 740);
    const int cols = (avail < 540) ? 1 : 2;
    if (cols != lastGridCols_) {
        lastGridCols_ = cols;
        rebuildDirectorySections();
    }
}

void PluginsPage::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Escape && detailOverlay_ && detailOverlay_->isVisible()) {
        closeDetailModal();
        event->accept();
        return;
    }
    QWidget::keyPressEvent(event);
}

void PluginsPage::applyThemeStyles() {
    const auto& th = theme_;
    const QString bg = th.dark ? "#111113" : "#FFFFFF";
    const QString ctrlBg = th.dark ? "#1A1A1E" : "#F4F4F6";
    const QString ctrlBd = th.dark ? "#292930" : "#E4E6EC";

    setStyleSheet(QString("#pluginsDirectoryPage { background:%1; }").arg(bg));
    scrollArea_->setStyleSheet(QString("QScrollArea { background:%1; border:none; }").arg(bg));
    scrollArea_->viewport()->setStyleSheet(QString("background:%1;").arg(bg));
    pageHost_->setStyleSheet(QString("#pluginsScrollHost { background:%1; }").arg(bg));

    if (heroTitleLbl_) heroTitleLbl_->setStyleSheet(QString("font-size:28px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    if (searchIconAct_) searchIconAct_->setIcon(makePluginSearchIcon(th.inkMuted, 13));
    if (searchEd_) {
        searchEd_->setStyleSheet(QString(
            "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:0 12px 0 6px; font-size:13px; }"
            "QLineEdit:hover { border-color:%4; }"
            "QLineEdit:focus { border-color:%5; }"
        ).arg(ctrlBg, th.inkPrimary.name(), ctrlBd, th.borderHover.name(), th.borderStrong.name()));
    }

    const QString dropQss = QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:0 13px; font-size:12.5px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; color:%6; }"
    ).arg(ctrlBg, th.inkPrimary.name(), ctrlBd, th.surfaceHover.name(), th.borderHover.name(), th.inkPrimary.name());

    if (sourceDropBtn_) sourceDropBtn_->setStyleSheet(dropQss);
    if (catDropBtn_) catDropBtn_->setStyleSheet(dropQss);
    if (installBtn_) {
        installBtn_->setIcon(renderVectorIcon(IconId::Plus, th.inkPrimary, 15));
        installBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; border:1px solid %2; border-radius:10px; padding:0; }"
            "QPushButton:hover { background:%3; border-color:%4; }"
        ).arg(ctrlBg, ctrlBd, th.surfaceHover.name(), th.borderHover.name()));
    }
    if (heroBanner_) heroBanner_->setTheme(th);
    if (detailOverlay_) detailOverlay_->setTheme(th);
}

void PluginsPage::scanWorkspacePlugins() {
    discovered_.clear();
    QSet<QString> installedSlugs;
    for (const auto& p : plugins_) installedSlugs.insert(p.slug.toLower());

    // Only surface explicitly vetted catalog plugins under <dataDir>/store_plugins.
    // NEVER auto-expose unverified workspace .agents/plugins/* folders after uninstall!
    QStringList scanRoots;
    if (!dataDir_.trimmed().isEmpty()) {
        scanRoots << QDir(dataDir_).filePath("store_plugins");
    }

    QSet<QString> seenSlugs;
    for (const QString& root : scanRoots) {
        QDir d(root);
        if (!d.exists()) continue;
        for (const QFileInfo& sub : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
            if (SecurityUtils::isReparseOrSymlink(sub.absoluteFilePath())) continue;
            const auto insp = PluginManager::inspectDirectory(sub.absoluteFilePath(), sub.absoluteFilePath());
            if (!insp.ok || insp.slug.isEmpty()) continue;
            const QString key = insp.slug.toLower();
            if (installedSlugs.contains(key) || seenSlugs.contains(key)) continue;
            seenSlugs.insert(key);
            discovered_.push_back(DiscoveredLocalPlugin{sub.absoluteFilePath(), insp});
        }
    }
}

void PluginsPage::rebuildHeroSlides() {
    heroSlides_.clear();
    const auto allWfs = storage_ ? storage_->listWorkflows() : std::vector<WorkflowRecord>{};
    int palIdx = 0;

    for (const auto& p : plugins_) {
        if (!p.enabled) continue;
        int addedForPlugin = 0;
        for (const auto& wf : allWfs) {
            if (wf.sourcePluginId != p.id) continue;
            HeroSlide sl;
            sl.pluginId = p.id;
            sl.pluginName = wf.name;
            sl.category = p.category;
            sl.installDir = p.installDir;
            sl.manifestJson = p.manifestJson;
            QString defPrompt;
            for (const auto& n : wf.graph.nodes) {
                if (n.type == NodeType::Start && !n.defaultInput.trimmed().isEmpty()) { defPrompt = n.defaultInput.trimmed(); break; }
            }
            sl.promptText = !defPrompt.isEmpty() ? defPrompt : (wf.description.trimmed().isEmpty() ? p.description.trimmed() : wf.description.trimmed());
            sl.workflowId = wf.id;
            sl.ctaLabel = "在对话中试用";
            sl.paletteIndex = palIdx++;
            heroSlides_.push_back(std::move(sl));
            ++addedForPlugin;
        }
        if (addedForPlugin == 0) {
            HeroSlide sl;
            sl.pluginId = p.id;
            sl.pluginName = p.name;
            sl.category = p.category;
            sl.installDir = p.installDir;
            sl.manifestJson = p.manifestJson;
            sl.promptText = p.description.trimmed().isEmpty() ? QString("查看 %1 的能力与配置").arg(p.name) : p.description.trimmed();
            sl.ctaLabel = "查看插件能力";
            sl.paletteIndex = palIdx++;
            heroSlides_.push_back(std::move(sl));
        }
    }

    if (heroSlides_.empty()) {
        HeroSlide fallback;
        fallback.pluginName = "本地插件";
        fallback.category = "general";
        fallback.promptText = "链接或安装本地插件，为智能体扩展知识库、MCP 与专属画布";
        fallback.ctaLabel = "安装本地插件";
        fallback.isInstallAction = true;
        fallback.paletteIndex = 0;
        heroSlides_.push_back(std::move(fallback));
    }

    if (activeSlideIdx_ >= static_cast<int>(heroSlides_.size())) activeSlideIdx_ = 0;
    if (heroBanner_) {
        const auto& sl = heroSlides_[activeSlideIdx_];
        PluginHeroBanner::SlideView sv;
        sv.iconPm = loadPluginCustomIcon(sl.installDir, sl.manifestJson, 20);
        sv.category = sl.category;
        sv.pluginName = sl.pluginName;
        sv.promptText = sl.promptText;
        sv.ctaLabel = sl.ctaLabel;
        sv.paletteIndex = sl.paletteIndex;
        heroBanner_->setSlide(sv, activeSlideIdx_, static_cast<int>(heroSlides_.size()));
    }
}

void PluginsPage::updateFilterDropdownLabels() {
    if (sourceDropBtn_) {
        QString lbl = "全部来源";
        if (sourceFilter_ == "installed") lbl = "已安装";
        else if (sourceFilter_ == "linked") lbl = "本地链接";
        else if (sourceFilter_ == "enabled") lbl = "已启用";
        else if (sourceFilter_ == "disabled") lbl = "已停用";
        sourceDropBtn_->setText(lbl + " ⌄");
    }
    if (catDropBtn_) {
        catDropBtn_->setText((categoryFilter_ == "all" ? QString("全部") : categoryLabelZh(categoryFilter_)) + " ⌄");
    }
}

void PluginsPage::showSourceFilterMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(160);
    menu.addSectionTitle("来源与状态");
    const std::vector<std::pair<QString, QString>> opts = {
        {"all",       "全部来源"},
        {"installed", "仅已安装"},
        {"linked",    "本地开发链接"},
        {"enabled",   "已启用"},
        {"disabled",  "已停用"}
    };
    for (const auto& [code, label] : opts) {
        QAction* a = menu.addAction(label);
        a->setCheckable(true);
        a->setChecked(sourceFilter_ == code);
        connect(a, &QAction::triggered, this, [this, code]() {
            sourceFilter_ = code;
            updateFilterDropdownLabels();
            rebuildDirectorySections();
        });
    }
    menu.execAlignedBelow(anchor, true, 6);
}

void PluginsPage::showCategoryFilterMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(156);
    menu.addSectionTitle("分类筛选");

    QStringList cats;
    QSet<QString> seen;
    for (const auto& p : plugins_) {
        const QString c = p.category.trimmed().toLower();
        if (!c.isEmpty() && !seen.contains(c)) { seen.insert(c); cats << c; }
    }
    for (const auto& d : discovered_) {
        const QString c = d.inspection.category.trimmed().toLower();
        if (!c.isEmpty() && !seen.contains(c)) { seen.insert(c); cats << c; }
    }

    auto addItem = [&](const QString& code, const QString& label) {
        QAction* a = menu.addAction(label);
        a->setCheckable(true);
        a->setChecked(categoryFilter_ == code);
        connect(a, &QAction::triggered, this, [this, code]() {
            categoryFilter_ = code;
            updateFilterDropdownLabels();
            rebuildDirectorySections();
        });
    };
    addItem("all", "全部");
    for (const QString& c : cats) addItem(c, categoryLabelZh(c));
    menu.execAlignedBelow(anchor, true, 6);
}

void PluginsPage::rebuildDirectorySections() {
    clearPluginLayout(sectionsLay_);
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();

    std::vector<PluginRecord> filteredInstalled;
    for (const auto& p : plugins_) {
        if (sourceFilter_ == "linked" && p.installMode != "linked") continue;
        if (sourceFilter_ == "enabled" && !p.enabled) continue;
        if (sourceFilter_ == "disabled" && p.enabled) continue;
        if (categoryFilter_ != "all" && p.category.trimmed().toLower() != categoryFilter_) continue;
        if (!q.isEmpty()) {
            const QString hay = (p.name + " " + p.slug + " " + p.description + " " + p.author + " " + categoryLabelZh(p.category)).toLower();
            if (!hay.contains(q)) continue;
        }
        filteredInstalled.push_back(p);
    }

    auto makeSection = [&](const QString& heading) -> QVBoxLayout* {
        auto* wrap = new QWidget(sectionsHost_);
        wrap->setStyleSheet("background: transparent;");
        auto* vl = new QVBoxLayout(wrap);
        vl->setContentsMargins(0, 0, 0, 0);
        vl->setSpacing(10);

        auto* hLbl = new QLabel(heading, wrap);
        hLbl->setStyleSheet(QString("font-size:13.5px; font-weight:500; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        vl->addWidget(hLbl);

        auto* hairline = new QFrame(wrap);
        hairline->setFixedHeight(1);
        hairline->setStyleSheet(QString("background:%1; border:none;").arg(th.dark ? QString("#222227") : QString("#EAECEF")));
        vl->addWidget(hairline);

        sectionsLay_->addWidget(wrap);
        return vl;
    };

    const int cols = qMax(1, lastGridCols_);

    // Section 1: Installed Plugins (STRICT 50%/50% 2-column grid — odd rows get a placeholder so col 0 NEVER stretches!)
    QVBoxLayout* sec1Lay = makeSection("已安装");
    if (filteredInstalled.empty()) {
        auto* emp = new QLabel(
            (!q.isEmpty() || sourceFilter_ != "all" || categoryFilter_ != "all")
                ? "没有匹配的插件，试试调整搜索词或筛选条件。"
                : "尚未安装插件。点击右上角「+」即可链接本地开发插件或托管安装插件目录。",
            sectionsHost_);
        emp->setWordWrap(true);
        emp->setStyleSheet(QString("font-size:12.5px; color:%1; padding:18px 2px; background:transparent;").arg(th.inkMuted.name()));
        sec1Lay->addWidget(emp);
    } else {
        auto* gridHost = new QWidget(sectionsHost_);
        gridHost->setStyleSheet("background: transparent;");
        auto* grid = new QGridLayout(gridHost);
        grid->setContentsMargins(0, 4, 0, 0);
        grid->setHorizontalSpacing(24);
        grid->setVerticalSpacing(6);
        for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

        for (size_t i = 0; i < filteredInstalled.size(); ++i) {
            const auto& p = filteredInstalled[i];
            const auto st = PluginManager::computeStats(storage_, p, dataDir_);
            grid->addWidget(createInstalledRow(p, st), static_cast<int>(i) / cols, static_cast<int>(i) % cols);
        }
        if (cols == 2 && (filteredInstalled.size() % 2 == 1)) {
            grid->addWidget(makeGridSpacerPlaceholder(gridHost), static_cast<int>(filteredInstalled.size()) / 2, 1);
        }
        sec1Lay->addWidget(gridHost);
    }

    // Section 2: Real Workspace Local Discovery
    if (sourceFilter_ == "all") {
        std::vector<DiscoveredLocalPlugin> filteredDisc;
        for (const auto& d : discovered_) {
            if (categoryFilter_ != "all" && d.inspection.category.trimmed().toLower() != categoryFilter_) continue;
            if (!q.isEmpty()) {
                const QString hay = (d.inspection.displayName + " " + d.inspection.slug + " " + d.inspection.description).toLower();
                if (!hay.contains(q)) continue;
            }
            filteredDisc.push_back(d);
        }
        if (!filteredDisc.empty()) {
            QVBoxLayout* sec2Lay = makeSection("工作区可发现");
            auto* gridHost = new QWidget(sectionsHost_);
            gridHost->setStyleSheet("background: transparent;");
            auto* grid = new QGridLayout(gridHost);
            grid->setContentsMargins(0, 4, 0, 0);
            grid->setHorizontalSpacing(24);
            grid->setVerticalSpacing(6);
            for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

            for (size_t i = 0; i < filteredDisc.size(); ++i) {
                grid->addWidget(createDiscoveredRow(filteredDisc[i]), static_cast<int>(i) / cols, static_cast<int>(i) % cols);
            }
            if (cols == 2 && (filteredDisc.size() % 2 == 1)) {
                grid->addWidget(makeGridSpacerPlaceholder(gridHost), static_cast<int>(filteredDisc.size()) / 2, 1);
            }
            sec2Lay->addWidget(gridHost);
        }
    }
}

QWidget* PluginsPage::createInstalledRow(const PluginRecord& plugin, const PluginStats& stats) {
    const auto& th = theme_;
    auto* rowCard = new CodexPluginRow(th, [this, pid = plugin.id]() {
        if (storage_) {
            if (const auto fresh = storage_->getPlugin(pid)) openDetailModal(*fresh);
        }
    });

    auto* row = new QHBoxLayout(rowCard);
    row->setContentsMargins(8, 10, 10, 10);
    row->setSpacing(12);

    const QPixmap customIcon = loadPluginCustomIcon(plugin.installDir, plugin.manifestJson, 38);
    row->addWidget(new GlossyPluginIcon(customIcon, plugin.category, plugin.enabled, 38, rowCard), 0, Qt::AlignVCenter);

    auto* mid = new QVBoxLayout();
    mid->setContentsMargins(0, 0, 0, 0);
    mid->setSpacing(2);

    auto* titleLbl = new PluginElidedLabel(plugin.name, rowCard);
    titleLbl->setStyleSheet(QString("font-size:13.5px; font-weight:600; color:%1; background:transparent;")
                                .arg(plugin.enabled ? th.inkPrimary.name() : th.inkMuted.name()));
    mid->addWidget(titleLbl);

    QString sub = plugin.description.trimmed();
    if (sub.isEmpty()) {
        sub = QString("%1 MCP (%2 工具) · %3 技能 · %4 画布")
                  .arg(stats.mcpCount).arg(stats.mcpToolCount).arg(stats.skillCount).arg(stats.workflowCount);
    }
    auto* subLbl = new PluginElidedLabel(sub, rowCard);
    subLbl->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    mid->addWidget(subLbl);
    row->addLayout(mid, 1);

    const bool isTrusted = (plugin.trustTier == "trusted_local" || plugin.trustTier == "builtin");
    if (plugin.installMode == "cloud_stub") {
        auto* warnLbl = new QLabel("需恢复", rowCard);
        warnLbl->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:transparent;")
                                   .arg(th.dark ? QString("#FCD34D") : QString("#B45309")));
        row->addWidget(warnLbl, 0, Qt::AlignVCenter);
    } else if (!isTrusted) {
        auto* warnLbl = new QLabel("待信任", rowCard);
        warnLbl->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:transparent;")
                                   .arg(th.dark ? QString("#FCD34D") : QString("#B45309")));
        row->addWidget(warnLbl, 0, Qt::AlignVCenter);
    } else if (plugin.enabled) {
        auto* chk = new QLabel(rowCard);
        chk->setFixedSize(16, 16);
        chk->setAlignment(Qt::AlignCenter);
        chk->setPixmap(renderVectorPixmap(IconId::Check, 13, th.inkMuted, 1.8));
        chk->setToolTip("已安装并启用（点击管理详情）");
        chk->setStyleSheet("background: transparent;");
        chk->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(chk, 0, Qt::AlignVCenter);
    } else {
        auto* offLbl = new QLabel("已停用", rowCard);
        offLbl->setStyleSheet(QString("font-size:11px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        row->addWidget(offLbl, 0, Qt::AlignVCenter);
    }
    return rowCard;
}

QWidget* PluginsPage::createDiscoveredRow(const DiscoveredLocalPlugin& item) {
    const auto& th = theme_;
    const auto& insp = item.inspection;
    auto* rowCard = new CodexPluginRow(th, [this, dir = item.dirPath]() { openInstallLocalPluginDialog(true, dir); });

    auto* row = new QHBoxLayout(rowCard);
    row->setContentsMargins(8, 10, 10, 10);
    row->setSpacing(12);

    const QString mfJson = QString::fromUtf8(QJsonDocument(insp.rawManifest).toJson(QJsonDocument::Compact));
    const QPixmap customIcon = loadPluginCustomIcon(item.dirPath, mfJson, 38);
    row->addWidget(new GlossyPluginIcon(customIcon, insp.category, true, 38, rowCard), 0, Qt::AlignVCenter);

    auto* mid = new QVBoxLayout();
    mid->setContentsMargins(0, 0, 0, 0);
    mid->setSpacing(2);

    auto* titleLbl = new PluginElidedLabel(insp.displayName, rowCard);
    titleLbl->setStyleSheet(QString("font-size:13.5px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    mid->addWidget(titleLbl);

    const QString sub = insp.description.trimmed().isEmpty()
                            ? QString("%1 MCP · %2 技能 · %3 画布").arg(insp.mcpServers.size()).arg(insp.skills.size()).arg(insp.workflows.size())
                            : insp.description.trimmed();
    auto* subLbl = new PluginElidedLabel(sub, rowCard);
    subLbl->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    mid->addWidget(subLbl);
    row->addLayout(mid, 1);

    auto* addBtn = new QPushButton(rowCard);
    addBtn->setFixedSize(26, 26);
    addBtn->setCursor(Qt::PointingHandCursor);
    addBtn->setToolTip("链接安装此本地插件");
    addBtn->setIcon(renderVectorIcon(IconId::Plus, th.inkSecondary, 14));
    addBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; border:1px solid %1; border-radius:13px; padding:0; }"
        "QPushButton:hover { background:%2; border-color:%3; }"
    ).arg(th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
    connect(addBtn, &QPushButton::clicked, this, [this, dir = item.dirPath]() { openInstallLocalPluginDialog(true, dir); });
    row->addWidget(addBtn, 0, Qt::AlignVCenter);
    return rowCard;
}

// ==================== Centered Plugin Detail Sheet ====================

void PluginsPage::openDetailModal(const PluginRecord& plugin) {
    if (!detailOverlay_) return;
    activeDetailPluginId_ = plugin.id;
    const auto& th = theme_;
    const auto st = PluginManager::computeStats(storage_, plugin, dataDir_);
    const bool isTrusted = (plugin.trustTier == "trusted_local" || plugin.trustTier == "builtin");

    clearPluginLayout(detailOverlay_->cardLayout());
    QFrame* box = detailOverlay_->cardBox();
    QVBoxLayout* cl = detailOverlay_->cardLayout();

    auto* hdrWrap = new QWidget(box);
    hdrWrap->setStyleSheet("background: transparent;");
    auto* hl = new QVBoxLayout(hdrWrap);
    hl->setContentsMargins(24, 20, 20, 16);
    hl->setSpacing(12);

    auto* topRow = new QHBoxLayout();
    topRow->setSpacing(14);

    const QPixmap customIcon = loadPluginCustomIcon(plugin.installDir, plugin.manifestJson, 48);
    topRow->addWidget(new GlossyPluginIcon(customIcon, plugin.category, plugin.enabled, 48, hdrWrap), 0, Qt::AlignTop);

    auto* headCol = new QVBoxLayout();
    headCol->setSpacing(4);

    auto* nm = new QLabel(plugin.name, hdrWrap);
    nm->setWordWrap(true);
    nm->setStyleSheet(QString("font-size:17px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    headCol->addWidget(nm);

    auto* subRow = new QHBoxLayout();
    subRow->setSpacing(8);
    QStringList subBits;
    subBits << QString("v%1").arg(plugin.version);
    if (!plugin.author.trimmed().isEmpty()) subBits << plugin.author.trimmed();
    subBits << categoryLabelZh(plugin.category);
    auto* subMeta = new QLabel(subBits.join("  ·  "), hdrWrap);
    subMeta->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    subRow->addWidget(subMeta);

    auto* trustBadge = new QLabel(
        plugin.installMode == "cloud_stub" ? "需在本机恢复" : (isTrusted ? "已信任 · 指纹已锁" : "待信任"),
        hdrWrap);
    trustBadge->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:%2; border-radius:6px; padding:2px 7px;")
                                  .arg(isTrusted && plugin.installMode != "cloud_stub"
                                           ? (th.dark ? QString("#6EE7B7") : QString("#059669"))
                                           : (th.dark ? QString("#FCD34D") : QString("#B45309")),
                                       isTrusted && plugin.installMode != "cloud_stub"
                                           ? (th.dark ? QString("#132A23") : QString("#ECFDF5"))
                                           : (th.dark ? QString("#2C2415") : QString("#FFFBEB"))));
    subRow->addWidget(trustBadge);
    subRow->addStretch(1);
    headCol->addLayout(subRow);
    topRow->addLayout(headCol, 1);

    auto* topRightWrap = new QWidget(hdrWrap);
    topRightWrap->setStyleSheet("background: transparent;");
    auto* topRightRow = new QHBoxLayout(topRightWrap);
    topRightRow->setContentsMargins(0, 0, 0, 0);
    topRightRow->setSpacing(10);

    auto* masterSw = new ToggleSwitch(topRightWrap);
    masterSw->setChecked(plugin.enabled);
    masterSw->setEnabled(plugin.installMode != "cloud_stub");
    masterSw->setColors(th.dark ? QColor("#2D2D35") : QColor("#D5D7DF"),
                        th.dark ? QColor("#F4F4F5") : QColor("#141414"),
                        th.dark ? QColor("#111113") : QColor("#FFFFFF"));
    connect(masterSw, &QAbstractButton::toggled, this, [this, pid = plugin.id](bool checked) {
        QString err;
        if (!PluginManager::togglePlugin(storage_, pid, checked, &err)) QMessageBox::warning(this, "切换插件状态失败", err);
        refreshPlugins();
        emit pluginsChanged();
    });
    topRightRow->addWidget(masterSw, 0, Qt::AlignVCenter);

    auto* closeBtn = new QPushButton(topRightWrap);
    closeBtn->setFixedSize(28, 28);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setIcon(renderVectorIcon(IconId::Close, th.inkSecondary, 14));
    closeBtn->setStyleSheet(QString("QPushButton { background:transparent; border:none; border-radius:8px; } QPushButton:hover { background:%1; }").arg(th.surfaceHover.name()));
    connect(closeBtn, &QPushButton::clicked, this, &PluginsPage::closeDetailModal);
    topRightRow->addWidget(closeBtn, 0, Qt::AlignVCenter);
    topRow->addWidget(topRightWrap, 0, Qt::AlignTop);

    hl->addLayout(topRow);

    if (!plugin.description.trimmed().isEmpty()) {
        auto* desc = new QLabel(plugin.description.trimmed(), hdrWrap);
        desc->setWordWrap(true);
        desc->setStyleSheet(QString("font-size:12.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        hl->addWidget(desc);
    }

    if (!plugin.installDir.trimmed().isEmpty()) {
        auto* pathRow = new QHBoxLayout();
        pathRow->setSpacing(8);
        const QString modeTxt = (plugin.installMode == "linked") ? "本地链接" : (plugin.installMode == "cloud_stub" ? "云端占位" : "托管目录");
        auto* modeTag = new QLabel(modeTxt, hdrWrap);
        modeTag->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                                   .arg(th.inkSecondary.name(), th.surfaceSubtle.name()));
        auto* pathLbl = new PluginElidedLabel(plugin.installDir, hdrWrap);
        pathLbl->setToolTip(plugin.installDir);
        pathLbl->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:11px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        pathRow->addWidget(modeTag);
        pathRow->addWidget(pathLbl, 1);

        if (QFileInfo::exists(plugin.installDir)) {
            auto* openDirBtn = new QPushButton("打开目录", hdrWrap);
            openDirBtn->setFixedHeight(24);
            openDirBtn->setCursor(Qt::PointingHandCursor);
            openDirBtn->setStyleSheet(QString(
                "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; }"
                "QPushButton:hover { background:%3; color:%4; }"
            ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
            connect(openDirBtn, &QPushButton::clicked, this, [dir = plugin.installDir]() {
                QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
            });
            pathRow->addWidget(openDirBtn);
        }
        hl->addLayout(pathRow);
    }

    auto* actRow = new QHBoxLayout();
    actRow->setSpacing(8);
    const QString actBtnQss = QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 12px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name());

    if (!isTrusted && plugin.installMode != "cloud_stub") {
        auto* trustBtn = new QPushButton("信任并锁定指纹", hdrWrap);
        trustBtn->setFixedHeight(30);
        trustBtn->setCursor(Qt::PointingHandCursor);
        trustBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 13px; font-size:12px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
        connect(trustBtn, &QPushButton::clicked, this, [this, plugin]() {
            if (QMessageBox::question(this, "信任本地插件",
                                      QString("确认将「%1」设为本地信任插件并锁定当前代码指纹？").arg(plugin.name),
                                      QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) return;
            QString err;
            if (!PluginManager::trustPlugin(storage_, plugin.id, &err)) QMessageBox::warning(this, "信任失败", err);
            refreshPlugins();
            emit pluginsChanged();
        });
        actRow->addWidget(trustBtn);
    }

    auto* cfgBtn = new QPushButton("配置与密钥", hdrWrap);
    cfgBtn->setFixedHeight(30);
    cfgBtn->setCursor(Qt::PointingHandCursor);
    cfgBtn->setStyleSheet(actBtnQss);
    connect(cfgBtn, &QPushButton::clicked, this, [this, plugin]() { openPluginConfigDialog(plugin); });
    actRow->addWidget(cfgBtn);

    if (plugin.installMode != "cloud_stub") {
        auto* syncBtn = new QPushButton("同步工具", hdrWrap);
        syncBtn->setFixedHeight(30);
        syncBtn->setCursor(Qt::PointingHandCursor);
        syncBtn->setStyleSheet(actBtnQss);
        connect(syncBtn, &QPushButton::clicked, this, [this, pid = plugin.id, syncBtn]() { syncPluginMcpsAsync(pid, syncBtn); });
        actRow->addWidget(syncBtn);

        auto* reloadBtn = new QPushButton("重载", hdrWrap);
        reloadBtn->setFixedHeight(30);
        reloadBtn->setCursor(Qt::PointingHandCursor);
        reloadBtn->setStyleSheet(actBtnQss);
        connect(reloadBtn, &QPushButton::clicked, this, [this, pid = plugin.id]() {
            const auto r = PluginManager::reloadPlugin(storage_, dataDir_, pid, false);
            if (!r.ok) QMessageBox::warning(this, "重载插件失败", r.error);
            else if (!r.warnings.isEmpty()) QMessageBox::information(this, "重载提示", r.warnings.join("\n"));
            refreshPlugins();
            emit pluginsChanged();
        });
        actRow->addWidget(reloadBtn);
    }

    actRow->addStretch(1);

    auto* unBtn = new QPushButton("卸载", hdrWrap);
    unBtn->setFixedHeight(30);
    unBtn->setCursor(Qt::PointingHandCursor);
    unBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:8px; padding:0 12px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.dark ? QString("#FCA5A5") : QString("#DC2626"), th.border.name(), th.surfaceHover.name()));
    connect(unBtn, &QPushButton::clicked, this, [this, plugin]() {
        QMessageBox msgBox(this);
        msgBox.setWindowTitle("卸载插件");
        msgBox.setText(QString("确认卸载插件「%1」？\n（已修改或绑定会话的画布将保留为普通画布；本地链接模式绝不删除您的源码目录）").arg(plugin.name));
        auto* rmDataChk = new QCheckBox("同时清除该插件的数据目录（plugin_data）", &msgBox);
        msgBox.setCheckBox(rmDataChk);
        msgBox.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
        if (msgBox.exec() != QMessageBox::Yes) return;
        QString err;
        if (!PluginManager::uninstallPlugin(storage_, dataDir_, plugin.id, rmDataChk->isChecked(), &err)) {
            QMessageBox::warning(this, "卸载失败", err);
            return;
        }
        closeDetailModal();
        refreshPlugins();
        emit pluginsChanged();
    });
    actRow->addWidget(unBtn);
    hl->addLayout(actRow);
    cl->addWidget(hdrWrap);

    auto* sep = new QFrame(box);
    sep->setFixedHeight(1);
    sep->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
    cl->addWidget(sep);

    auto* bodyScroll = new QScrollArea(box);
    bodyScroll->setWidgetResizable(true);
    bodyScroll->setFrameShape(QFrame::NoFrame);
    bodyScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    bodyScroll->setStyleSheet("QScrollArea { background: transparent; border: none; }");
    bodyScroll->viewport()->setStyleSheet("background: transparent;");

    auto* bodyW = new QWidget(bodyScroll);
    bodyW->setStyleSheet("background: transparent;");
    auto* bl = new QVBoxLayout(bodyW);
    bl->setContentsMargins(24, 16, 24, 22);
    bl->setSpacing(16);

    const QString rowBtnQss = QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:7px; padding:0 10px; font-size:11.5px; font-weight:500; }"
        "QPushButton:hover { background:%3; color:%4; border-color:%5; }"
    ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name(), th.borderHover.name());

    auto addHair = [&]() {
        auto* d = new QFrame(bodyW);
        d->setFixedHeight(1);
        d->setStyleSheet(QString("background:%1; border:none;").arg(th.dark ? QString("#222228") : QString("#F0F1F4")));
        bl->addWidget(d);
    };

    std::vector<WorkflowRecord> pluginWfs;
    if (storage_) {
        for (const auto& wf : storage_->listWorkflows()) if (wf.sourcePluginId == plugin.id) pluginWfs.push_back(wf);
    }
    if (!pluginWfs.empty()) {
        auto* secTitle = new QLabel(QString("内置智能体画布 (%1)").arg(pluginWfs.size()), bodyW);
        secTitle->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        bl->addWidget(secTitle);

        for (size_t i = 0; i < pluginWfs.size(); ++i) {
            if (i > 0) addHair();
            const auto& wf = pluginWfs[i];
            auto* r = new QHBoxLayout();
            r->setContentsMargins(2, 5, 2, 5);
            r->setSpacing(10);

            auto* ic = new QLabel(bodyW);
            ic->setFixedSize(26, 26);
            ic->setAlignment(Qt::AlignCenter);
            ic->setPixmap(renderVectorPixmap(IconId::Layers, 13, th.inkPrimary, 1.6));
            ic->setStyleSheet(QString("background:%1; border-radius:7px;").arg(th.surfaceSubtle.name()));
            r->addWidget(ic);

            auto* info = new QVBoxLayout();
            info->setSpacing(1);
            auto* wName = new PluginElidedLabel(wf.name, bodyW);
            wName->setStyleSheet(QString("font-size:13px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
            auto* wSub = new PluginElidedLabel(QString("%1 节点 · %2 连线").arg(wf.graph.nodes.size()).arg(wf.graph.wires.size()), bodyW);
            wSub->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
            info->addWidget(wName);
            info->addWidget(wSub);
            r->addLayout(info, 1);

            auto* chatBtn = new QPushButton("发起对话", bodyW);
            chatBtn->setFixedHeight(26);
            chatBtn->setCursor(Qt::PointingHandCursor);
            chatBtn->setStyleSheet(rowBtnQss);
            connect(chatBtn, &QPushButton::clicked, this, [this, wid = wf.id]() { closeDetailModal(); emit summonWorkflowRequested(wid, {}); });
            r->addWidget(chatBtn);

            auto* openBtn = new QPushButton("打开画布", bodyW);
            openBtn->setFixedHeight(26);
            openBtn->setCursor(Qt::PointingHandCursor);
            openBtn->setStyleSheet(QString(
                "QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 11px; font-size:11.5px; font-weight:600; }"
                "QPushButton:hover { background:%3; }"
            ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
            connect(openBtn, &QPushButton::clicked, this, [this, wid = wf.id]() { closeDetailModal(); emit openWorkflowCanvasRequested(wid); });
            r->addWidget(openBtn);
            bl->addLayout(r);
        }
    }

    const auto mcps = storage_ ? storage_->listMcpServers(plugin.id) : std::vector<McpServerConfig>{};
    if (!mcps.empty()) {
        auto* secTitle = new QLabel(QString("MCP 服务 (%1 服务 · %2 工具)").arg(mcps.size()).arg(st.mcpToolCount), bodyW);
        secTitle->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        bl->addWidget(secTitle);

        for (size_t i = 0; i < mcps.size(); ++i) {
            if (i > 0) addHair();
            const auto& srv = mcps[i];
            const auto cached = McpClientManager::loadCachedTools(storage_, srv.id);
            int roCnt = 0;
            for (const auto& t : cached) {
                const auto safe = CodexToolRunner::assessMcpToolSafety(t, srv.approvalOverride, ToolCallRequest{}, "auto", "sandbox", plugin.trustTier);
                if (safe.level == ToolSafetyLevel::ReadOnly) ++roCnt;
            }
            auto* r = new QHBoxLayout();
            r->setContentsMargins(2, 5, 2, 5);
            r->setSpacing(10);

            auto* ic = new QLabel(bodyW);
            ic->setFixedSize(26, 26);
            ic->setAlignment(Qt::AlignCenter);
            ic->setPixmap(renderVectorPixmap(IconId::Plug, 13, th.inkPrimary, 1.6));
            ic->setStyleSheet(QString("background:%1; border-radius:7px;").arg(th.surfaceSubtle.name()));
            r->addWidget(ic);

            auto* info = new QVBoxLayout();
            info->setSpacing(1);
            auto* sName = new PluginElidedLabel(srv.name, bodyW);
            sName->setStyleSheet(QString("font-size:13px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
            auto* sSub = new PluginElidedLabel(QString("%1 · %2 工具（%3 只读）").arg(srv.transport.toUpper()).arg(cached.size()).arg(roCnt), bodyW);
            sSub->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
            info->addWidget(sName);
            info->addWidget(sSub);
            r->addLayout(info, 1);

            auto* viewBtn = new QPushButton(QString("工具列表 (%1)").arg(cached.size()), bodyW);
            viewBtn->setFixedHeight(26);
            viewBtn->setCursor(Qt::PointingHandCursor);
            viewBtn->setStyleSheet(rowBtnQss);
            connect(viewBtn, &QPushButton::clicked, this, [this, plugin, srv]() { openMcpToolsDialog(plugin, srv); });
            r->addWidget(viewBtn);
            bl->addLayout(r);
        }
    }

    std::vector<SkillEntry> pluginSkills;
    for (const auto& sk : PluginManager::discoverEffectiveSkills(storage_, workspaceRoot_, dataDir_, true)) {
        if (sk.pluginId == plugin.id) pluginSkills.push_back(sk);
    }
    if (!pluginSkills.empty()) {
        auto* secTitle = new QLabel(QString("Skill 技能指令 (%1)").arg(pluginSkills.size()), bodyW);
        secTitle->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        bl->addWidget(secTitle);

        for (size_t i = 0; i < pluginSkills.size(); ++i) {
            if (i > 0) addHair();
            const auto& sk = pluginSkills[i];
            auto* r = new QHBoxLayout();
            r->setContentsMargins(2, 5, 2, 5);
            r->setSpacing(10);

            auto* ic = new QLabel(bodyW);
            ic->setFixedSize(26, 26);
            ic->setAlignment(Qt::AlignCenter);
            ic->setPixmap(renderVectorPixmap(IconId::Zap, 13, th.inkPrimary, 1.6));
            ic->setStyleSheet(QString("background:%1; border-radius:7px;").arg(th.surfaceSubtle.name()));
            r->addWidget(ic);

            auto* info = new QVBoxLayout();
            info->setSpacing(1);
            auto* kName = new PluginElidedLabel(sk.name, bodyW);
            kName->setStyleSheet(QString("font-size:13px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
            auto* kSub = new PluginElidedLabel(sk.description.trimmed().isEmpty() ? sk.filePath : sk.description.trimmed(), bodyW);
            kSub->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
            info->addWidget(kName);
            info->addWidget(kSub);
            r->addLayout(info, 1);

            auto* viewBtn = new QPushButton("查看指令", bodyW);
            viewBtn->setFixedHeight(26);
            viewBtn->setCursor(Qt::PointingHandCursor);
            viewBtn->setStyleSheet(rowBtnQss);
            connect(viewBtn, &QPushButton::clicked, this, [this, sk]() { openSkillViewerDialog(sk); });
            r->addWidget(viewBtn);
            bl->addLayout(r);
        }
    }

    bl->addStretch(1);
    bodyScroll->setWidget(bodyW);
    cl->addWidget(bodyScroll, 1);

    positionDetailModal();
    detailOverlay_->show();
    detailOverlay_->raise();
    setFocus();
}

void PluginsPage::closeDetailModal() {
    activeDetailPluginId_.clear();
    if (detailOverlay_) detailOverlay_->hide();
}

void PluginsPage::positionDetailModal() {
    if (!detailOverlay_) return;
    detailOverlay_->setGeometry(rect());
    detailOverlay_->layoutModalGeometry();
}

// ==================== Actions & Dialogs ====================

void PluginsPage::showInstallMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(236);
    menu.addSectionTitle("安装本地插件");

    QAction* linkAct = menu.addAction(renderVectorIcon(IconId::Folder, theme_.inkPrimary, 14), "链接本地插件目录（开发模式）");
    connect(linkAct, &QAction::triggered, this, [this]() { openInstallLocalPluginDialog(true); });

    QAction* copyAct = menu.addAction(renderVectorIcon(IconId::Package, theme_.inkPrimary, 14), "托管安装本地插件目录");
    connect(copyAct, &QAction::triggered, this, [this]() { openInstallLocalPluginDialog(false); });

    menu.execAlignedBelow(anchor, true, 6);
}

void PluginsPage::openInstallLocalPluginDialog(bool linkedMode, const QString& preselectedDir) {
    QString dir = preselectedDir.trimmed();
    if (dir.isEmpty()) {
        const QString startDir = !workspaceRoot_.trimmed().isEmpty() ? workspaceRoot_ : QDir::homePath();
        dir = QFileDialog::getExistingDirectory(
            this, linkedMode ? "选择要链接的本地插件目录（含 plugin.json）" : "选择要托管安装的插件目录", startDir);
    }
    if (dir.trimmed().isEmpty()) return;

    const auto insp = PluginManager::inspectDirectory(dir, dir);
    if (!insp.ok) { QMessageBox::warning(this, "无法识别插件目录", insp.error); return; }

    QString summary = QString("插件：%1 (%2) v%3\n包含：%4 个 MCP 服务器 · %5 个 Skill · %6 个画布模板\n模式：%7")
                          .arg(insp.displayName, insp.slug, insp.version)
                          .arg(insp.mcpServers.size())
                          .arg(insp.skills.size())
                          .arg(insp.workflows.size())
                          .arg(linkedMode ? "本地开发链接（不复制源码）" : "托管安装至应用目录");
    if (!insp.warnings.isEmpty()) summary += "\n\n提示：\n- " + insp.warnings.join("\n- ");

    QMessageBox box(this);
    box.setWindowTitle("安装插件确认");
    box.setText(summary);
    auto* trustChk = new QCheckBox("信任此本地插件并锁定当前代码指纹（允许只读工具声明）", &box);
    trustChk->setChecked(linkedMode);
    box.setCheckBox(trustChk);
    box.setStandardButtons(QMessageBox::Yes | QMessageBox::No);
    if (box.exec() != QMessageBox::Yes) return;

    const QString mode = linkedMode ? "linked" : "managed";
    const QString trust = trustChk->isChecked() ? "trusted_local" : "untrusted";
    const auto res = PluginManager::installPlugin(storage_, dataDir_, insp, mode, trust);
    if (!res.ok) { QMessageBox::warning(this, "安装插件失败", res.error); return; }
    refreshPlugins();
    emit pluginsChanged();
    syncPluginMcpsAsync(res.plugin.id, nullptr);
}

void PluginsPage::syncPluginMcpsAsync(const QString& pluginId, QPushButton* triggerBtn) {
    if (!storage_) return;
    const auto srvs = storage_->listMcpServers(pluginId);
    if (srvs.empty()) return;
    if (triggerBtn) { triggerBtn->setEnabled(false); triggerBtn->setText("同步中…"); }
    QPointer<PluginsPage> guard(this);
    QPointer<QPushButton> btnGuard(triggerBtn);
    auto rem = std::make_shared<int>(static_cast<int>(srvs.size()));
    for (const auto& s : srvs) {
        McpClientManager::instance().syncServerTools(storage_, s, [guard, btnGuard, rem, s](McpSyncResult r) {
            if (!guard) return;
            --(*rem);
            if (*rem <= 0 && btnGuard) { btnGuard->setEnabled(true); btnGuard->setText("同步工具"); }
            guard->refreshPlugins();
            emit guard->pluginsChanged();
            if (!r.ok) QMessageBox::warning(guard, QString("同步失败 · %1").arg(s.name), r.error);
        }, 45000, workspaceRoot_, dataDir_);
    }
}

void PluginsPage::openPluginConfigDialog(const PluginRecord& plugin) {
    const auto& th = theme_;
    QDialog dlg(this);
    dlg.setWindowTitle(QString("插件配置 · %1").arg(plugin.name));
    dlg.resize(540, 420);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(20, 18, 20, 18);
    lay->setSpacing(12);

    auto* form = new QFormLayout();
    form->setSpacing(10);

    const auto schema = PluginManager::parseConfigSchema(plugin.manifestJson);
    const QJsonObject curNonSec = QJsonDocument::fromJson(plugin.configJson.toUtf8()).object();
    const QJsonObject curSec = QJsonDocument::fromJson(plugin.secretConfigJson.toUtf8()).object();
    QHash<QString, QLineEdit*> nonSecEdits;
    QHash<QString, QLineEdit*> secEdits;

    for (const auto& f : schema) {
        auto* ed = new QLineEdit(&dlg);
        ed->setFixedHeight(32);
        if (f.secret) {
            ed->setEchoMode(QLineEdit::Password);
            ed->setPlaceholderText(curSec.contains(f.key) ? "已加密保存（留空保持不变）" : "输入密钥（本地 DPAPI 加密）");
            secEdits.insert(f.key, ed);
        } else {
            ed->setText(curNonSec.value(f.key).toString(f.defaultValue));
            ed->setPlaceholderText(f.defaultValue);
            nonSecEdits.insert(f.key, ed);
        }
        form->addRow(f.label + (f.secret ? " 🔒" : "") + "：", ed);
    }

    const auto mcps = storage_ ? storage_->listMcpServers(plugin.id) : std::vector<McpServerConfig>{};
    QHash<QString, QLineEdit*> runtimeEdits;
    for (const auto& m : mcps) {
        if (m.transport != "stdio") continue;
        const QString scopeKey = QString("mcp:%1:%2").arg(plugin.slug, m.pluginServerKey);
        auto* ed = new QLineEdit(&dlg);
        ed->setFixedHeight(32);
        ed->setPlaceholderText(QString("默认：%1（仅本机生效，不云同步）").arg(m.commandOrUrl));
        if (const auto ov = storage_->getLocalRuntimeOverride(scopeKey)) ed->setText(ov->commandOverride);
        runtimeEdits.insert(scopeKey, ed);
        form->addRow(QString("本机运行时覆盖 (%1)：").arg(m.name), ed);
    }
    lay->addLayout(form);
    lay->addStretch(1);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* cancelBtn = new QPushButton("取消", &dlg);
    auto* saveBtn = new QPushButton("保存配置", &dlg);
    saveBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:6px 16px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, &dlg, [&]() {
        QJsonObject nextNonSec = curNonSec;
        for (auto it = nonSecEdits.begin(); it != nonSecEdits.end(); ++it) nextNonSec.insert(it.key(), it.value()->text().trimmed());
        QJsonObject nextSec = curSec;
        for (auto it = secEdits.begin(); it != secEdits.end(); ++it) {
            const QString val = it.value()->text().trimmed();
            if (!val.isEmpty()) nextSec.insert(it.key(), val);
        }
        for (auto it = runtimeEdits.begin(); it != runtimeEdits.end(); ++it) {
            const QString cmdOv = it.value()->text().trimmed();
            if (cmdOv.isEmpty()) storage_->deleteLocalRuntimeOverride(it.key());
            else storage_->saveLocalRuntimeOverride(LocalRuntimeOverride{it.key(), cmdOv, {}, {}});
        }
        PluginManager::updatePluginConfiguration(
            storage_, plugin.id,
            QString::fromUtf8(QJsonDocument(nextNonSec).toJson(QJsonDocument::Compact)),
            QString::fromUtf8(QJsonDocument(nextSec).toJson(QJsonDocument::Compact)));
        dlg.accept();
    });
    btns->addWidget(cancelBtn);
    btns->addWidget(saveBtn);
    lay->addLayout(btns);

    if (dlg.exec() == QDialog::Accepted) { refreshPlugins(); emit pluginsChanged(); }
}

void PluginsPage::openMcpToolsDialog(const PluginRecord& plugin, const McpServerConfig& srv) {
    const auto& th = theme_;
    const auto cached = McpClientManager::loadCachedTools(storage_, srv.id);

    QDialog dlg(this);
    dlg.setWindowTitle(QString("MCP 工具清单 · %1 (%2)").arg(srv.name).arg(cached.size()));
    dlg.resize(620, 520);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(18, 16, 18, 16);
    lay->setSpacing(10);

    auto* scroll = new QScrollArea(&dlg);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* listW = new QWidget(scroll);
    auto* ll = new QVBoxLayout(listW);
    ll->setContentsMargins(0, 0, 6, 0);
    ll->setSpacing(2);

    for (size_t i = 0; i < cached.size(); ++i) {
        if (i > 0) {
            auto* d = new QFrame(listW);
            d->setFixedHeight(1);
            d->setStyleSheet(QString("background:%1; border:none;").arg(th.dark ? QString("#222228") : QString("#F0F1F4")));
            ll->addWidget(d);
        }
        const auto& t = cached[i];
        const auto safe = CodexToolRunner::assessMcpToolSafety(t, srv.approvalOverride, ToolCallRequest{}, "auto", "sandbox", plugin.trustTier);
        const QString lvl = (safe.level == ToolSafetyLevel::ReadOnly)
                                ? "readonly"
                                : (safe.level == ToolSafetyLevel::HighRisk ? "high_risk" : "workspace_write");
        auto* rowW = new QWidget(listW);
        auto* cl = new QVBoxLayout(rowW);
        cl->setContentsMargins(4, 8, 4, 8);
        cl->setSpacing(3);

        auto* r1 = new QHBoxLayout();
        auto* tn = new QLabel(t.toolName, rowW);
        tn->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:12.5px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        auto* badge = new QLabel(safetyLabelZh(lvl), rowW);
        badge->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:transparent;")
                                 .arg(lvl == "readonly"
                                          ? (th.dark ? QString("#6EE7B7") : QString("#059669"))
                                          : (lvl == "high_risk" ? (th.dark ? QString("#FCA5A5") : QString("#DC2626"))
                                                                : (th.dark ? QString("#FCD34D") : QString("#B45309")))));
        r1->addWidget(tn);
        r1->addStretch(1);
        r1->addWidget(badge);
        cl->addLayout(r1);

        if (!t.description.trimmed().isEmpty()) {
            auto* d = new QLabel(t.description.trimmed(), rowW);
            d->setWordWrap(true);
            d->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
            cl->addWidget(d);
        }
        ll->addWidget(rowW);
    }
    ll->addStretch(1);
    scroll->setWidget(listW);
    lay->addWidget(scroll, 1);

    auto* closeRow = new QHBoxLayout();
    closeRow->addStretch(1);
    auto* okBtn = new QPushButton("关闭", &dlg);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    closeRow->addWidget(okBtn);
    lay->addLayout(closeRow);

    dlg.exec();
}

void PluginsPage::openSkillViewerDialog(const SkillEntry& sk) {
    const auto& th = theme_;
    QDialog dlg(this);
    dlg.setWindowTitle(QString("Skill 指令 · %1").arg(sk.name));
    dlg.resize(680, 560);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(18, 16, 18, 16);
    lay->setSpacing(10);

    auto* pathLbl = new QLabel(sk.filePath, &dlg);
    pathLbl->setWordWrap(true);
    pathLbl->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:11px; color:%1;").arg(th.inkMuted.name()));
    lay->addWidget(pathLbl);

    auto* ed = new QPlainTextEdit(&dlg);
    ed->setReadOnly(true);
    ed->setStyleSheet(QString("QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:10px; font-family:'Cascadia Mono','Consolas',monospace; font-size:12px; }")
                          .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    QFile f(sk.filePath);
    if (f.open(QIODevice::ReadOnly)) ed->setPlainText(QString::fromUtf8(f.readAll()));
    else ed->setPlainText("无法读取文件：" + sk.filePath);
    lay->addWidget(ed, 1);

    auto* closeRow = new QHBoxLayout();
    closeRow->addStretch(1);
    auto* okBtn = new QPushButton("关闭", &dlg);
    connect(okBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    closeRow->addWidget(okBtn);
    lay->addLayout(closeRow);

    dlg.exec();
}

} // namespace af
