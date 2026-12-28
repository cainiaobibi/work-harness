#include "ui/VectorIcons.h"

#include <QPainterPath>
#include <QtMath>

namespace af {

IconId nodeTypeIconId(NodeType type) {
    switch (type) {
        case NodeType::Orchestrator: return IconId::Scale;
        case NodeType::Agent: return IconId::Sparkles;
        case NodeType::Critic: return IconId::Shield;
        case NodeType::Start: return IconId::Play;
        case NodeType::Condition: return IconId::GitBranch;
        case NodeType::Loop: return IconId::Repeat;
        case NodeType::HumanGate: return IconId::UserCheck;
        case NodeType::Tool: return IconId::Wrench;
        case NodeType::Output: return IconId::FileCheck;
    }
    return IconId::Sparkles;
}

void paintVectorIcon(QPainter* p, IconId id, const QRectF& rect, const QColor& color, qreal strokeWidth) {
    p->save();
    p->setRenderHint(QPainter::Antialiasing, true);

    // Normalize 24x24 Lucide coordinate space into target rect
    const qreal s = qMin(rect.width(), rect.height()) / 24.0;
    const qreal ox = rect.x() + (rect.width() - 24.0 * s) * 0.5;
    const qreal oy = rect.y() + (rect.height() - 24.0 * s) * 0.5;
    p->translate(ox, oy);
    p->scale(s, s);

    QPen pen(color, strokeWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p->setPen(pen);
    p->setBrush(Qt::NoBrush);

    auto drawPath = [&](const QPainterPath& path) { p->drawPath(path); };

    switch (id) {
        case IconId::Crown: {
            QPainterPath path;
            path.moveTo(3, 18);
            path.lineTo(21, 18);
            path.moveTo(4, 15);
            path.lineTo(3, 7);
            path.lineTo(8.5, 11);
            path.lineTo(12, 5);
            path.lineTo(15.5, 11);
            path.lineTo(21, 7);
            path.lineTo(20, 15);
            path.closeSubpath();
            drawPath(path);
            break;
        }
        case IconId::Bot: {
            p->drawRoundedRect(QRectF(4, 8, 16, 11), 3, 3);
            p->drawLine(QPointF(12, 4), QPointF(12, 8));
            p->drawEllipse(QPointF(12, 3.2), 1.0, 1.0);
            p->drawLine(QPointF(2, 13.5), QPointF(4, 13.5));
            p->drawLine(QPointF(20, 13.5), QPointF(22, 13.5));
            p->setBrush(color);
            p->setPen(Qt::NoPen);
            p->drawEllipse(QPointF(9, 13.5), 1.3, 1.3);
            p->drawEllipse(QPointF(15, 13.5), 1.3, 1.3);
            break;
        }
        case IconId::Shield: {
            QPainterPath path;
            path.moveTo(12, 3);
            path.lineTo(19.5, 6);
            path.lineTo(19.5, 11.5);
            path.cubicTo(19.5, 16.5, 15.8, 19.8, 12, 21);
            path.cubicTo(8.2, 19.8, 4.5, 16.5, 4.5, 11.5);
            path.lineTo(4.5, 6);
            path.closeSubpath();
            drawPath(path);
            p->drawLine(QPointF(12, 8.5), QPointF(12, 12.5));
            p->drawPoint(QPointF(12, 15.6));
            break;
        }
        case IconId::Play: {
            QPainterPath path;
            path.moveTo(7, 5);
            path.lineTo(19, 12);
            path.lineTo(7, 19);
            path.closeSubpath();
            p->setBrush(color);
            drawPath(path);
            break;
        }
        case IconId::Stop: {
            p->setBrush(color);
            p->drawRoundedRect(QRectF(6, 6, 12, 12), 2, 2);
            break;
        }
        case IconId::GitBranch: {
            p->drawEllipse(QPointF(7, 6), 2.3, 2.3);
            p->drawEllipse(QPointF(17, 6), 2.3, 2.3);
            p->drawEllipse(QPointF(7, 18), 2.3, 2.3);
            p->drawLine(QPointF(7, 8.3), QPointF(7, 15.7));
            QPainterPath c;
            c.moveTo(17, 8.3);
            c.cubicTo(17, 13.5, 7, 11.5, 7, 15.7);
            drawPath(c);
            break;
        }
        case IconId::Repeat: {
            QPainterPath p1;
            p1.moveTo(17, 3); p1.lineTo(20, 6); p1.lineTo(17, 9);
            p1.moveTo(4, 11); p1.lineTo(4, 9); p1.quadTo(4, 6, 7, 6); p1.lineTo(20, 6);
            p1.moveTo(7, 21); p1.lineTo(4, 18); p1.lineTo(7, 15);
            p1.moveTo(20, 13); p1.lineTo(20, 15); p1.quadTo(20, 18, 17, 18); p1.lineTo(4, 18);
            drawPath(p1);
            break;
        }
        case IconId::UserCheck: {
            p->drawEllipse(QPointF(9.5, 7.5), 3.2, 3.2);
            QPainterPath body;
            body.moveTo(3.5, 19.5);
            body.cubicTo(3.5, 15.5, 6.2, 13.8, 9.5, 13.8);
            body.cubicTo(12.8, 13.8, 15.2, 15.5, 15.2, 19.5);
            drawPath(body);
            QPainterPath chk;
            chk.moveTo(16, 11.5); chk.lineTo(18, 13.5); chk.lineTo(21.5, 9.5);
            drawPath(chk);
            break;
        }
        case IconId::Flag: {
            p->drawLine(QPointF(5.5, 20.5), QPointF(5.5, 4));
            QPainterPath fl;
            fl.moveTo(5.5, 5);
            fl.lineTo(18.5, 5);
            fl.lineTo(16, 9.5);
            fl.lineTo(18.5, 14);
            fl.lineTo(5.5, 14);
            drawPath(fl);
            break;
        }
        case IconId::Wrench: {
            QPainterPath w;
            w.moveTo(14.7, 6.3);
            w.cubicTo(15.5, 4.5, 17.5, 3.6, 19.3, 4.2);
            w.lineTo(16.8, 6.7);
            w.lineTo(17.3, 8.8);
            w.lineTo(19.4, 9.3);
            w.lineTo(21.8, 6.8);
            w.cubicTo(22.4, 8.6, 21.5, 10.6, 19.7, 11.4);
            w.lineTo(10.5, 20.4);
            w.cubicTo(9.5, 21.4, 7.8, 21.4, 6.8, 20.4);
            w.cubicTo(5.8, 19.4, 5.8, 17.7, 6.8, 16.7);
            w.closeSubpath();
            drawPath(w);
            break;
        }
        case IconId::Plus:
            p->drawLine(QPointF(12, 5), QPointF(12, 19));
            p->drawLine(QPointF(5, 12), QPointF(19, 12));
            break;
        case IconId::Save: {
            p->drawRoundedRect(QRectF(4, 4, 16, 16), 2.5, 2.5);
            p->drawRect(QRectF(7.5, 4, 9, 5.5));
            p->drawRect(QRectF(7.5, 13.5, 9, 6.5));
            break;
        }
        case IconId::Trash: {
            p->drawLine(QPointF(4.5, 7), QPointF(19.5, 7));
            p->drawLine(QPointF(9, 4), QPointF(15, 4));
            p->drawRoundedRect(QRectF(6.5, 7, 11, 13), 1.8, 1.8);
            p->drawLine(QPointF(10, 11), QPointF(10, 16.5));
            p->drawLine(QPointF(14, 11), QPointF(14, 16.5));
            break;
        }
        case IconId::Copy: {
            p->drawRoundedRect(QRectF(9, 9, 11, 11), 2, 2);
            QPainterPath bg;
            bg.moveTo(15, 9); bg.lineTo(15, 6); bg.quadTo(15, 4, 13, 4);
            bg.lineTo(6, 4); bg.quadTo(4, 4, 4, 6);
            bg.lineTo(4, 13); bg.quadTo(4, 15, 6, 15); bg.lineTo(9, 15);
            drawPath(bg);
            break;
        }
        case IconId::Bookmark: {
            QPainterPath bm;
            bm.moveTo(6, 4); bm.lineTo(18, 4); bm.lineTo(18, 20);
            bm.lineTo(12, 15.8); bm.lineTo(6, 20); bm.closeSubpath();
            drawPath(bm);
            break;
        }
        case IconId::Sliders: {
            p->drawLine(QPointF(4, 7), QPointF(20, 7));
            p->drawLine(QPointF(4, 12), QPointF(20, 12));
            p->drawLine(QPointF(4, 17), QPointF(20, 17));
            p->setBrush(Qt::white);
            p->drawEllipse(QPointF(9, 7), 2.2, 2.2);
            p->drawEllipse(QPointF(15, 12), 2.2, 2.2);
            p->drawEllipse(QPointF(10, 17), 2.2, 2.2);
            break;
        }
        case IconId::Cpu: {
            p->drawRoundedRect(QRectF(6, 6, 12, 12), 2.2, 2.2);
            p->drawRect(QRectF(9.5, 9.5, 5, 5));
            for (qreal v : {9.0, 15.0}) {
                p->drawLine(QPointF(v, 3), QPointF(v, 6));
                p->drawLine(QPointF(v, 18), QPointF(v, 21));
                p->drawLine(QPointF(3, v), QPointF(6, v));
                p->drawLine(QPointF(18, v), QPointF(21, v));
            }
            break;
        }
        case IconId::Package: {
            QPainterPath pk;
            pk.moveTo(12, 3); pk.lineTo(20, 7.5); pk.lineTo(20, 16.5);
            pk.lineTo(12, 21); pk.lineTo(4, 16.5); pk.lineTo(4, 7.5); pk.closeSubpath();
            drawPath(pk);
            p->drawLine(QPointF(4, 7.5), QPointF(12, 12));
            p->drawLine(QPointF(20, 7.5), QPointF(12, 12));
            p->drawLine(QPointF(12, 12), QPointF(12, 21));
            break;
        }
        case IconId::Focus: {
            p->drawEllipse(QPointF(12, 12), 3, 3);
            QPainterPath f;
            f.moveTo(4, 8); f.lineTo(4, 5); f.lineTo(8, 5);
            f.moveTo(16, 5); f.lineTo(20, 5); f.lineTo(20, 8);
            f.moveTo(20, 16); f.lineTo(20, 19); f.lineTo(16, 19);
            f.moveTo(8, 19); f.lineTo(4, 19); f.lineTo(4, 16);
            drawPath(f);
            break;
        }
        case IconId::ZoomIn:
            p->drawEllipse(QPointF(10.5, 10.5), 6, 6);
            p->drawLine(QPointF(15, 15), QPointF(20, 20));
            p->drawLine(QPointF(10.5, 8), QPointF(10.5, 13));
            p->drawLine(QPointF(8, 10.5), QPointF(13, 10.5));
            break;
        case IconId::ZoomOut:
            p->drawEllipse(QPointF(10.5, 10.5), 6, 6);
            p->drawLine(QPointF(15, 15), QPointF(20, 20));
            p->drawLine(QPointF(8, 10.5), QPointF(13, 10.5));
            break;
        case IconId::ChevronLeft:
            p->drawLine(QPointF(15, 6), QPointF(9, 12));
            p->drawLine(QPointF(9, 12), QPointF(15, 18));
            break;
        case IconId::ChevronRight:
            p->drawLine(QPointF(9, 6), QPointF(15, 12));
            p->drawLine(QPointF(15, 12), QPointF(9, 18));
            break;
        case IconId::ChevronDown:
            p->drawLine(QPointF(6, 9), QPointF(12, 15));
            p->drawLine(QPointF(12, 15), QPointF(18, 9));
            break;
        case IconId::ChevronUp:
            p->drawLine(QPointF(6, 15), QPointF(12, 9));
            p->drawLine(QPointF(12, 9), QPointF(18, 15));
            break;
        case IconId::Scissors: {
            p->drawEllipse(QPointF(6.5, 7), 2.5, 2.5);
            p->drawEllipse(QPointF(6.5, 17), 2.5, 2.5);
            p->drawLine(QPointF(8.5, 8.5), QPointF(19.5, 17.5));
            p->drawLine(QPointF(8.5, 15.5), QPointF(19.5, 6.5));
            break;
        }
        case IconId::Lock: {
            p->drawRoundedRect(QRectF(5, 11, 14, 9.5), 2.2, 2.2);
            QPainterPath sh;
            sh.moveTo(8, 11); sh.lineTo(8, 8);
            sh.cubicTo(8, 5, 16, 5, 16, 8); sh.lineTo(16, 11);
            drawPath(sh);
            break;
        }
        case IconId::Filter: {
            QPainterPath fl;
            fl.moveTo(4, 5); fl.lineTo(20, 5); fl.lineTo(14, 12.5);
            fl.lineTo(14, 19); fl.lineTo(10, 17); fl.lineTo(10, 12.5); fl.closeSubpath();
            drawPath(fl);
            break;
        }
        case IconId::ArrowUp:
            p->drawLine(QPointF(12, 19), QPointF(12, 5));
            p->drawLine(QPointF(7, 10), QPointF(12, 5));
            p->drawLine(QPointF(17, 10), QPointF(12, 5));
            break;
        case IconId::ArrowDown:
            p->drawLine(QPointF(12, 5), QPointF(12, 19));
            p->drawLine(QPointF(7, 14), QPointF(12, 19));
            p->drawLine(QPointF(17, 14), QPointF(12, 19));
            break;
        case IconId::Eye: {
            QPainterPath e;
            e.moveTo(2.5, 12); e.cubicTo(6, 6, 18, 6, 21.5, 12);
            e.cubicTo(18, 18, 6, 18, 2.5, 12);
            drawPath(e);
            p->drawEllipse(QPointF(12, 12), 2.8, 2.8);
            break;
        }
        case IconId::EyeOff: {
            p->drawLine(QPointF(4, 4), QPointF(20, 20));
            p->drawEllipse(QPointF(12, 12), 2.8, 2.8);
            break;
        }
        case IconId::Close:
            p->drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
            p->drawLine(QPointF(17.5, 6.5), QPointF(6.5, 17.5));
            break;
        case IconId::Sparkles: {
            QPainterPath sp;
            sp.moveTo(12, 3); sp.quadTo(12, 12, 21, 12);
            sp.quadTo(12, 12, 12, 21); sp.quadTo(12, 12, 3, 12);
            sp.quadTo(12, 12, 12, 3);
            drawPath(sp);
            break;
        }
        case IconId::Check:
            p->drawLine(QPointF(5, 12.5), QPointF(10, 17.5));
            p->drawLine(QPointF(10, 17.5), QPointF(19.5, 7));
            break;
        case IconId::FolderPlus: {
            QPainterPath fp;
            fp.moveTo(3.5, 7); fp.lineTo(3.5, 18.5); fp.lineTo(20.5, 18.5);
            fp.lineTo(20.5, 8.5); fp.lineTo(11.5, 8.5); fp.lineTo(9.5, 5.5); fp.lineTo(3.5, 5.5); fp.closeSubpath();
            drawPath(fp);
            p->drawLine(QPointF(12, 11.5), QPointF(12, 15.5));
            p->drawLine(QPointF(10, 13.5), QPointF(14, 13.5));
            break;
        }
        case IconId::Layers: {
            QPainterPath l1;
            l1.moveTo(12, 4); l1.lineTo(20, 8.5); l1.lineTo(12, 13); l1.lineTo(4, 8.5); l1.closeSubpath();
            drawPath(l1);
            QPainterPath l2;
            l2.moveTo(4, 13); l2.lineTo(12, 17.5); l2.lineTo(20, 13);
            drawPath(l2);
            break;
        }
        case IconId::History: {
            QPainterPath h;
            h.arcMoveTo(4, 4, 16, 16, 40);
            h.arcTo(4, 4, 16, 16, 40, -290);
            drawPath(h);
            p->drawLine(QPointF(12, 8), QPointF(12, 12.5));
            p->drawLine(QPointF(12, 12.5), QPointF(15, 14.5));
            break;
        }
        case IconId::Terminal:
            p->drawLine(QPointF(5, 8), QPointF(10, 12.5));
            p->drawLine(QPointF(10, 12.5), QPointF(5, 17));
            p->drawLine(QPointF(12, 17), QPointF(19, 17));
            break;
        case IconId::Scale: {
            // Minimal monochrome justice/ruling balance scale (matches approved Codex mockup!)
            p->drawLine(QPointF(12, 4), QPointF(12, 20));
            p->drawLine(QPointF(8, 20), QPointF(16, 20));
            p->drawLine(QPointF(5, 8), QPointF(19, 8));
            QPainterPath leftPan;
            leftPan.moveTo(5, 8); leftPan.lineTo(3, 14);
            leftPan.arcTo(QRectF(2.5, 12.5, 5, 3), 180, 180);
            leftPan.lineTo(5, 8);
            drawPath(leftPan);
            QPainterPath rightPan;
            rightPan.moveTo(19, 8); rightPan.lineTo(17, 14);
            rightPan.arcTo(QRectF(16.5, 12.5, 5, 3), 180, 180);
            rightPan.lineTo(19, 8);
            drawPath(rightPan);
            break;
        }
        case IconId::FileCheck: {
            QPainterPath doc;
            doc.moveTo(6, 3.5); doc.lineTo(14, 3.5); doc.lineTo(18.5, 8);
            doc.lineTo(18.5, 20.5); doc.lineTo(6, 20.5); doc.closeSubpath();
            drawPath(doc);
            p->drawLine(QPointF(14, 3.5), QPointF(14, 8));
            p->drawLine(QPointF(14, 8), QPointF(18.5, 8));
            QPainterPath chk;
            chk.moveTo(9, 14.5); chk.lineTo(11.2, 16.7); chk.lineTo(15.5, 12.2);
            drawPath(chk);
            break;
        }
        case IconId::Settings: {
            p->drawEllipse(QPointF(12, 12), 3.2, 3.2);
            p->drawEllipse(QPointF(12, 12), 7.2, 7.2);
            for (int a = 0; a < 8; ++a) {
                const qreal rad = a * 0.78539816339;
                p->drawLine(QPointF(12 + 7.2 * qCos(rad), 12 + 7.2 * qSin(rad)),
                            QPointF(12 + 9.4 * qCos(rad), 12 + 9.4 * qSin(rad)));
            }
            break;
        }
        case IconId::WinMinimize:
            p->drawLine(QPointF(5.5, 12.0), QPointF(18.5, 12.0));
            break;
        case IconId::WinMaximize:
            p->drawRoundedRect(QRectF(6.0, 6.0, 12.0, 12.0), 1.6, 1.6);
            break;
        case IconId::WinRestore: {
            p->drawRoundedRect(QRectF(5.5, 8.0, 10.5, 10.5), 1.5, 1.5);
            QPainterPath back;
            back.moveTo(8.5, 8.0);
            back.lineTo(8.5, 6.2);
            back.quadTo(8.5, 5.5, 9.2, 5.5);
            back.lineTo(17.8, 5.5);
            back.quadTo(18.5, 5.5, 18.5, 6.2);
            back.lineTo(18.5, 14.8);
            back.quadTo(18.5, 15.5, 17.8, 15.5);
            back.lineTo(16.0, 15.5);
            drawPath(back);
            break;
        }
        case IconId::WinClose:
            p->drawLine(QPointF(6.5, 6.5), QPointF(17.5, 17.5));
            p->drawLine(QPointF(17.5, 6.5), QPointF(6.5, 17.5));
            break;
        case IconId::PanelLeft:
            p->drawRoundedRect(QRectF(3.5, 4.5, 17.0, 15.0), 2.2, 2.2);
            p->drawLine(QPointF(9.0, 4.5), QPointF(9.0, 19.5));
            break;
        case IconId::PanelRight:
            p->drawRoundedRect(QRectF(3.5, 4.5, 17.0, 15.0), 2.2, 2.2);
            p->drawLine(QPointF(15.0, 4.5), QPointF(15.0, 19.5));
            break;
        case IconId::Folder: {
            QPainterPath fl;
            fl.moveTo(3.5, 7.0); fl.lineTo(3.5, 18.0);
            fl.quadTo(3.5, 19.0, 4.5, 19.0); fl.lineTo(19.5, 19.0);
            fl.quadTo(20.5, 19.0, 20.5, 18.0); fl.lineTo(20.5, 9.0);
            fl.quadTo(20.5, 8.0, 19.5, 8.0); fl.lineTo(11.5, 8.0);
            fl.lineTo(9.8, 5.8); fl.lineTo(4.5, 5.8);
            fl.quadTo(3.5, 5.8, 3.5, 7.0);
            drawPath(fl);
            break;
        }
        case IconId::MessageSquare: {
            QPainterPath ms;
            ms.moveTo(4.5, 6.5);
            ms.quadTo(4.5, 4.5, 6.5, 4.5);
            ms.lineTo(17.5, 4.5);
            ms.quadTo(19.5, 4.5, 19.5, 6.5);
            ms.lineTo(19.5, 14.5);
            ms.quadTo(19.5, 16.5, 17.5, 16.5);
            ms.lineTo(9.5, 16.5);
            ms.lineTo(5.0, 20.0);
            ms.lineTo(5.0, 16.5);
            ms.quadTo(4.5, 16.5, 4.5, 14.5);
            ms.closeSubpath();
            drawPath(ms);
            break;
        }
        case IconId::Sun: {
            p->drawEllipse(QPointF(12.0, 12.0), 4.0, 4.0);
            for (int a = 0; a < 8; ++a) {
                const qreal rad = a * 0.78539816339;
                p->drawLine(QPointF(12.0 + 6.5 * qCos(rad), 12.0 + 6.5 * qSin(rad)),
                            QPointF(12.0 + 9.0 * qCos(rad), 12.0 + 9.0 * qSin(rad)));
            }
            break;
        }
        case IconId::Moon: {
            QPainterPath moon;
            moon.moveTo(18.5, 14.6);
            moon.cubicTo(15.2, 16.2, 10.6, 14.2, 9.6, 10.2);
            moon.cubicTo(9.1, 8.2, 9.8, 6.0, 11.2, 4.5);
            moon.cubicTo(6.9, 5.0, 4.0, 9.0, 4.7, 13.4);
            moon.cubicTo(5.5, 17.9, 9.9, 20.8, 14.4, 19.7);
            moon.cubicTo(16.4, 19.2, 17.8, 17.2, 18.5, 14.6);
            moon.closeSubpath();
            drawPath(moon);
            break;
        }
        case IconId::Paperclip: {
            QPainterPath pc;
            pc.moveTo(18.5, 10.5);
            pc.lineTo(10.8, 18.2);
            pc.cubicTo(8.9, 20.1, 5.8, 20.1, 3.9, 18.2);
            pc.cubicTo(2.0, 16.3, 2.0, 13.2, 3.9, 11.3);
            pc.lineTo(12.2, 3.0);
            pc.cubicTo(13.5, 1.7, 15.6, 1.7, 16.9, 3.0);
            pc.cubicTo(18.2, 4.3, 18.2, 6.4, 16.9, 7.7);
            pc.lineTo(8.8, 15.8);
            pc.cubicTo(8.2, 16.4, 7.2, 16.4, 6.6, 15.8);
            pc.cubicTo(6.0, 15.2, 6.0, 14.2, 6.6, 13.6);
            pc.lineTo(13.6, 6.6);
            drawPath(pc);
            break;
        }
        case IconId::AtSign: {
            p->drawEllipse(QPointF(12.0, 12.0), 3.6, 3.6);
            QPainterPath at;
            at.moveTo(15.6, 8.4);
            at.lineTo(15.6, 13.6);
            at.cubicTo(15.6, 15.4, 17.6, 15.8, 18.8, 14.4);
            at.cubicTo(20.6, 12.1, 20.1, 8.0, 17.6, 5.8);
            at.cubicTo(14.5, 3.1, 9.4, 3.2, 6.3, 6.1);
            at.cubicTo(3.2, 9.0, 3.2, 14.5, 6.4, 17.6);
            at.cubicTo(9.1, 20.2, 13.6, 20.6, 16.9, 18.7);
            drawPath(at);
            break;
        }
        case IconId::Globe: {
            p->drawEllipse(QPointF(12.0, 12.0), 8.5, 8.5);
            p->drawLine(QPointF(3.8, 12.0), QPointF(20.2, 12.0));
            p->drawEllipse(QPointF(12.0, 12.0), 4.0, 8.5);
            break;
        }
        case IconId::Zap: {
            QPainterPath zp;
            zp.moveTo(13.0, 3.0);
            zp.lineTo(5.0, 13.5);
            zp.lineTo(11.8, 13.5);
            zp.lineTo(10.8, 21.0);
            zp.lineTo(19.0, 10.5);
            zp.lineTo(12.2, 10.5);
            zp.closeSubpath();
            drawPath(zp);
            break;
        }
        case IconId::Plug: {
            p->drawLine(QPointF(9.0, 3.5), QPointF(9.0, 8.0));
            p->drawLine(QPointF(15.0, 3.5), QPointF(15.0, 8.0));
            QPainterPath body;
            body.moveTo(6.5, 8.0);
            body.lineTo(17.5, 8.0);
            body.lineTo(17.5, 11.5);
            body.cubicTo(17.5, 14.8, 15.0, 16.8, 12.0, 16.8);
            body.cubicTo(9.0, 16.8, 6.5, 14.8, 6.5, 11.5);
            body.closeSubpath();
            drawPath(body);
            p->drawLine(QPointF(12.0, 16.8), QPointF(12.0, 20.8));
            break;
        }
        case IconId::Blocks: {
            // Crisp Lucide-style Apps/Plugins 4-block emblem (3 aligned + 1 detached top-right block)
            p->drawRoundedRect(QRectF(3.8, 4.2, 6.8, 6.8), 1.6, 1.6);
            p->drawRoundedRect(QRectF(3.8, 13.0, 6.8, 6.8), 1.6, 1.6);
            p->drawRoundedRect(QRectF(12.6, 13.0, 6.8, 6.8), 1.6, 1.6);
            p->drawRoundedRect(QRectF(13.6, 3.2, 6.8, 6.8), 1.6, 1.6);
            break;
        }
        case IconId::SlashSquare: {
            p->drawRoundedRect(QRectF(4.0, 4.0, 16.0, 16.0), 3.0, 3.0);
            p->drawLine(QPointF(14.5, 7.5), QPointF(9.5, 16.5));
            break;
        }
    }

    p->restore();
}

QPixmap renderVectorPixmap(IconId id, int sizePx, const QColor& color, qreal strokeWidth) {
    const qreal dpr = 2.0;
    QPixmap pm(qRound(sizePx * dpr), qRound(sizePx * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    paintVectorIcon(&p, id, QRectF(0, 0, sizePx, sizePx), color, strokeWidth);
    return pm;
}

QIcon renderVectorIcon(IconId id, const QColor& color, int sizePx) {
    return QIcon(renderVectorPixmap(id, sizePx, color));
}

QIcon renderAppLogoIcon() {
    QIcon icon;
    for (const int sz : {16, 20, 24, 32, 48, 64}) {
        const qreal dpr = 2.0;
        QPixmap pm(qRound(sz * dpr), qRound(sz * dpr));
        pm.setDevicePixelRatio(dpr);
        pm.fill(Qt::transparent);

        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing, true);

        // Minimal matte obsidian rounded squircle with clean monochrome triangular node-flow emblem
        const QRectF bg(0.5, 0.5, sz - 1.0, sz - 1.0);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#141414"));
        p.drawRoundedRect(bg, sz * 0.28, sz * 0.28);

        const qreal s = sz / 24.0;
        QPen linePen(QColor("#F4F4F5"), qMax(1.3, 1.7 * s), Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(linePen);
        p.setBrush(Qt::NoBrush);

        const QPointF nTop(12.0 * s, 6.4 * s);
        const QPointF nBotL(7.0 * s, 16.4 * s);
        const QPointF nBotR(17.0 * s, 16.4 * s);
        p.drawLine(nTop, nBotL);
        p.drawLine(nBotL, nBotR);
        p.drawLine(nBotR, nTop);

        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#FFFFFF"));
        const qreal nr = qMax(1.8, 2.3 * s);
        p.drawEllipse(nTop, nr, nr);
        p.drawEllipse(nBotL, nr, nr);
        p.drawEllipse(nBotR, nr, nr);

        icon.addPixmap(pm);
    }
    return icon;
}

QIcon renderSquircleNodeIcon(NodeType type, int sizePx) {
    const qreal dpr = 2.0;
    QPixmap pm(qRound(sizePx * dpr), qRound(sizePx * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    const auto& meta = nodeMeta(type);
    p.setPen(Qt::NoPen);
    p.setBrush(meta.color);
    p.drawRoundedRect(QRectF(0, 0, sizePx, sizePx), sizePx * 0.28, sizePx * 0.28);
    paintVectorIcon(&p, nodeTypeIconId(type), QRectF(sizePx * 0.18, sizePx * 0.18, sizePx * 0.64, sizePx * 0.64), Qt::white, 1.9);
    return QIcon(pm);
}

// ==================== ToggleSwitch ====================
ToggleSwitch::ToggleSwitch(QWidget* parent) : QAbstractButton(parent) {
    setCheckable(true);
    setCursor(Qt::PointingHandCursor);
    setFixedSize(34, 19);
}

void ToggleSwitch::setColors(const QColor& offBg, const QColor& onBg, const QColor& knob) {
    offBg_ = offBg;
    onBg_ = onBg;
    knob_ = knob;
    update();
}

void ToggleSwitch::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    p.setPen(Qt::NoPen);
    p.setBrush(isChecked() ? onBg_ : offBg_);
    p.drawRoundedRect(QRectF(0, 0, width(), height()), height() * 0.5, height() * 0.5);

    const qreal knobD = height() - 4.0;
    const qreal knobX = isChecked() ? (width() - knobD - 2.0) : 2.0;
    p.setBrush(knob_);
    p.drawEllipse(QRectF(knobX, 2.0, knobD, knobD));
}

} // namespace af
