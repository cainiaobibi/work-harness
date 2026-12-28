#include "core/DefaultAgentEngine.h"
#include "core/SecurityUtils.h"
#include "ui/Dialogs.h"
#include "ui/MainWindow.h"
#include "ui/VectorIcons.h"

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFont>
#include <QGuiApplication>
#include <QPixmap>
#include <QScreen>
#include <QStyleFactory>
#include <QTimer>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    app.setApplicationName("AgentFlowHarness");
    app.setOrganizationName("MoshuStudio");
    app.setStyle(QStyleFactory::create("Fusion"));
    app.setWindowIcon(af::renderAppLogoIcon());

    QFont defaultFont("Microsoft YaHei UI", 9);
    defaultFont.setStyleHint(QFont::SansSerif);
    app.setFont(defaultFont);

    const QStringList args = app.arguments();

    // Optional deterministic self-test for CodexPatch + all 9 foundational Codex tools:
    // AgentFlowHarness.exe --self-test-tools [report_file.txt]
    const int testIdx = args.indexOf("--self-test-tools");
    if (testIdx >= 0) {
        QString report;
        const bool ok = af::DefaultAgentEngine::runSelfTest(report);
        if (testIdx + 1 < args.size() && !args.at(testIdx + 1).startsWith("--")) {
            QFile out(args.at(testIdx + 1));
            if (out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                out.write((report + "\n").toUtf8());
                out.close();
            }
        }
        return ok ? 0 : 1;
    }

    const QString dataDir = QDir(QCoreApplication::applicationDirPath()).filePath("data");
    af::SecurityUtils::sweepTrashDirectory(QDir(dataDir).filePath(".trash"));
    af::MainWindow win(dataDir);

    if (args.contains("--dark")) {
        win.setDarkMode(true);
    } else if (args.contains("--light")) {
        win.setDarkMode(false);
    }

    win.show();

    // Optional automated visual QA: --screenshot <png> [--dark|--light] [--select <nodeId>] [--tab 0|1|2] [--demo-run]
    const int ssIdx = args.indexOf("--screenshot");
    if (ssIdx >= 0 && ssIdx + 1 < args.size()) {
        const QString outPath = args.at(ssIdx + 1);
        const int selIdx = args.indexOf("--select");
        const QString selNode = (selIdx >= 0 && selIdx + 1 < args.size()) ? args.at(selIdx + 1) : QString();
        const bool openCanvas = args.contains("--canvas");
        const int filesIdx = args.indexOf("--files");
        const bool openFiles = (filesIdx >= 0);
        const QString openFileArg = (filesIdx >= 0 && filesIdx + 1 < args.size() && !args.at(filesIdx + 1).startsWith("--"))
                                        ? args.at(filesIdx + 1)
                                        : QString();
        const bool demoRun = args.contains("--demo-run");
        const bool demoLiveLog = args.contains("--demo-live-log");
        const bool demoCtxDlg = args.contains("--demo-ctx-dialog");
        const bool demoPlusMenu = args.contains("--demo-plus-menu");
        const bool demoAgentLib = args.contains("--demo-agent-library");
        const bool demoToolLib = args.contains("--demo-tool-library");
        const bool realScreen = args.contains("--screen");

        QTimer::singleShot(420, &win, [&win, outPath, selNode, openCanvas, openFiles, openFileArg, demoRun, demoLiveLog, demoCtxDlg, demoPlusMenu, demoAgentLib, demoToolLib, realScreen, &app, &args]() {
            if (demoToolLib) {
                for (auto* b : win.findChildren<QPushButton*>()) {
                    if (b->text().trimmed() == "工具库") {
                        b->click();
                        break;
                    }
                }
                QTimer::singleShot(300, &win, [&win, outPath, &app]() {
                    win.grab().save(outPath, "PNG");
                    app.quit();
                });
                return;
            }
            if (demoAgentLib) {
                for (auto* b : win.findChildren<QPushButton*>()) {
                    if (b->text().contains("智能体库")) {
                        b->click();
                        break;
                    }
                }
                QTimer::singleShot(300, &win, [&win, outPath, &app]() {
                    win.grab().save(outPath, "PNG");
                    app.quit();
                });
                return;
            }
            if (demoPlusMenu) {
                if (auto* btn = win.findChild<QPushButton*>()) { Q_UNUSED(btn); }
                // Open the real '+' menu on screen and capture it via QScreen!
                QTimer::singleShot(260, &win, [&win, outPath, &app]() {
                    if (QWidget* pop = QApplication::activePopupWidget()) {
                        pop->grab().save(outPath, "PNG");
                        pop->close();
                    } else {
                        win.grab().save(outPath, "PNG");
                    }
                    app.quit();
                });
                // Find plusBtn by tooltip and invoke showComposerPlusMenu
                for (auto* b : win.findChildren<QPushButton*>()) {
                    if (b->toolTip().contains("添加上下文")) {
                        win.showComposerPlusMenu(b);
                        return;
                    }
                }
                return;
            }
            if (demoCtxDlg) {
                const auto th = args.contains("--light") ? af::lightTheme() : af::darkTheme();
                auto* dlg = new af::AgentContextChoiceDialog(
                    th,
                    "新建智能体",
                    "当前对话已有历史消息。建议为新智能体开启独立上下文，避免与当前项目记录混在一起。",
                    "未命名智能体 3",
                    true,
                    &win
                );
                dlg->setAttribute(Qt::WA_DeleteOnClose);
                dlg->show();
                QTimer::singleShot(200, dlg, [dlg, outPath, &app]() {
                    dlg->grab().save(outPath, "PNG");
                    dlg->close();
                    app.quit();
                });
                return;
            }
            if (openFiles) {
                if (!openFileArg.isEmpty()) {
                    win.openFileInRightPane(openFileArg, openFileArg.endsWith(".md", Qt::CaseInsensitive) ? 0 : 25);
                } else {
                    win.setFilesOpen(true);
                }
            } else if (openCanvas) {
                win.setCanvasOpen(true);
            }
            if (demoLiveLog) {
                win.simulateLiveNodeLogForQa();
            } else if (demoRun) {
                win.runDemoTaskForQa("帮我设计一份清晰可执行的产品方案，经伴生红队挑刺后交付终稿。");
            }
            const int waitMs = demoRun ? 1400 : 320;
            QTimer::singleShot(waitMs, &win, [&win, outPath, selNode, realScreen, &app]() {
                if (!selNode.isEmpty()) win.inspectNodeById(selNode);
                if (realScreen) {
                    win.activateWindow();
                    win.raise();
                }
                QTimer::singleShot(180, &win, [&win, outPath, realScreen, &app]() {
                    if (realScreen) {
                        if (QScreen* scr = QGuiApplication::screenAt(win.geometry().center())) {
                            const QRect fg = win.frameGeometry();
                            scr->grabWindow(0, fg.x(), fg.y(), fg.width(), fg.height()).save(outPath, "PNG");
                        } else {
                            win.grab().save(outPath, "PNG");
                        }
                    } else {
                        win.grab().save(outPath, "PNG");
                    }
                    app.quit();
                });
            });
        });
    }

    return app.exec();
}
