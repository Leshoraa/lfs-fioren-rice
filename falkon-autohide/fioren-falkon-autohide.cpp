// Lightweight, Falkon-ABI-independent auto-hide header helper for Qt6 Falkon.
// Hooks QApplication::exec() via LD_PRELOAD, attaches an event-driven filter
// (0% idle CPU, no polling), and hides the tab bar + URL bar until the pointer
// hovers near the top edge or a navigation shortcut/focus event occurs.
//
// Only links Qt6Core/Qt6Gui/Qt6Widgets — survives Falkon updates cleanly.
// Set FIOREN_FALKON_AUTOHIDE=0 to disable, FIOREN_AUTOHIDE_DEBUG=1 to log.

#include <QApplication>
#include <QEvent>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QLayout>
#include <QMouseEvent>
#include <QPointer>
#include <QTimer>
#include <QWidget>
#include <QWindow>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unordered_map>

namespace {

constexpr int kRevealTopPx = 10;      // hover strip at top edge while hidden
constexpr int kKeepBufferPx = 16;     // hysteresis below header while shown
constexpr int kHideDelayMs = 300;     // pointer-leave debounce
constexpr int kShortcutGraceMs = 1500;

bool debugEnabled() {
    static const bool on = [] {
        const char *v = std::getenv("FIOREN_AUTOHIDE_DEBUG");
        return v && v[0] && std::strcmp(v, "0") != 0;
    }();
    return on;
}

bool autohideEnabled() {
    const char *v = std::getenv("FIOREN_FALKON_AUTOHIDE");
    return !(v && v[0] && std::strcmp(v, "0") == 0);
}

struct WindowState {
    QPointer<QWidget> win;
    QPointer<QWidget> header;     // NavigationContainer when found
    QPointer<QWidget> tabWidget;  // fallback if container not shared
    QPointer<QWidget> navBar;
    QPointer<QTimer> hideTimer;
    bool shown = true;
    bool shortcutPinned = false;
    int lastHeaderHeight = 80;

    static bool isHeaderLineEdit(const QWidget *w, const QWidget *header, const QWidget *navBar) {
        if (!w)
            return false;
        const QString name = w->objectName();
        if (name == QStringLiteral("locationbar") || name == QStringLiteral("websearchbar"))
            return true;
        if (w->inherits("QLineEdit") &&
            ((header && header->isAncestorOf(w)) || (navBar && navBar->isAncestorOf(w))))
            return true;
        return false;
    }

    void setPartsVisible(bool visible) {
        if (shown == visible)
            return;
        if (!visible && header && header->isVisible() && header->height() > 20)
            lastHeaderHeight = header->height();
        else if (!visible && tabWidget && navBar && tabWidget->isVisible() && navBar->isVisible())
            lastHeaderHeight = tabWidget->height() + navBar->height();

        shown = visible;
        if (header) {
            header->setVisible(visible);
        } else {
            if (tabWidget) tabWidget->setVisible(visible);
            if (navBar) navBar->setVisible(visible);
        }
        if (debugEnabled()) {
            std::fprintf(stderr, "[fioren-autohide] window=%p visible=%d lastH=%d\n",
                         static_cast<void *>(win.data()), visible ? 1 : 0, lastHeaderHeight);
        }
    }

    int currentHeaderBottom() const {
        if (header && header->isVisible() && header->height() > 0)
            return header->mapTo(win, QPoint(0, header->height())).y();
        int bot = 0;
        if (tabWidget && tabWidget->isVisible())
            bot = std::max(bot, tabWidget->mapTo(win, QPoint(0, tabWidget->height())).y());
        if (navBar && navBar->isVisible())
            bot = std::max(bot, navBar->mapTo(win, QPoint(0, navBar->height())).y());
        return bot > 0 ? bot : lastHeaderHeight;
    }

    bool shouldKeepVisible() const {
        if (!win)
            return false;
        if (win->isFullScreen())
            return false;
        if (QApplication::activePopupWidget() != nullptr)
            return true;
        if (QApplication::mouseButtons() != Qt::NoButton && shown)
            return true;
        // Keep visible while URL bar or any header input (locationbar/search/find) has focus.
        // Queried dynamically because Falkon creates per-tab LocationBar widgets.
        if (isHeaderLineEdit(QApplication::focusWidget(), header, navBar))
            return true;
        return false;
    }

    void reveal(int graceMs = 0) {
        if (hideTimer)
            hideTimer->stop();
        if (graceMs > 0) {
            shortcutPinned = true;
            setPartsVisible(true);
            if (hideTimer)
                hideTimer->start(graceMs);
            return;
        }
        shortcutPinned = false;
        setPartsVisible(true);
    }

    void scheduleHide(int delayMs = kHideDelayMs) {
        if (!autohideEnabled() || !shown || !hideTimer)
            return;
        if (shouldKeepVisible()) {
            hideTimer->stop();
            return;
        }
        if (shortcutPinned && hideTimer->isActive())
            return;
        if (!hideTimer->isActive())
            hideTimer->start(delayMs);
    }
};

class AutoHideFilter final : public QObject {
public:
    explicit AutoHideFilter(QObject *parent = nullptr) : QObject(parent) {}

    ~AutoHideFilter() override {
        states_.clear();
    }

protected:
    bool eventFilter(QObject *obj, QEvent *ev) override {
        const QEvent::Type t = ev->type();

        // Fast reject irrelevant events so steady-state CPU overhead stays ~0.
        if (t != QEvent::MouseMove && t != QEvent::HoverMove &&
            t != QEvent::Enter && t != QEvent::Leave &&
            t != QEvent::FocusIn && t != QEvent::FocusOut &&
            t != QEvent::KeyPress && t != QEvent::Show &&
            t != QEvent::WindowActivate) {
            return false;
        }

        auto *w = qobject_cast<QWidget *>(obj);
        if (!w) {
            // Also catch Wayland QWindow pointer moves in case QtWebEngine delivers them before QWidget.
            if (t == QEvent::MouseMove || t == QEvent::HoverMove) {
                if (auto *qw = qobject_cast<QWindow *>(obj)) {
                    for (auto &kv : states_) {
                        if (kv.first && kv.first->windowHandle() == qw) {
                            const int y = (t == QEvent::MouseMove)
                                ? static_cast<QMouseEvent *>(ev)->position().toPoint().y()
                                : static_cast<QHoverEvent *>(ev)->position().toPoint().y();
                            handlePointerY(&kv.second, y);
                            break;
                        }
                    }
                }
            }
            return false;
        }

        QWidget *win = w->window();
        if (!win || !win->isWindow())
            return false;

        if (win->objectName() != QStringLiteral("mainwindow"))
            return false;

        WindowState *st = ensureWindow(win);
        if (!st)
            return false;

        switch (t) {
        case QEvent::Show:
            // On first show of a main browser window, keep visible momentarily
            // so initial layout height is measured accurately, then auto-hide.
            if (autohideEnabled() && st->shown && st->hideTimer && !st->hideTimer->isActive() &&
                !st->shouldKeepVisible()) {
                st->hideTimer->start(600);
            }
            break;

        case QEvent::MouseMove: {
            auto *me = static_cast<QMouseEvent *>(ev);
            handlePointerY(st, w->mapTo(win, me->position().toPoint()).y());
            break;
        }

        case QEvent::HoverMove: {
            auto *he = static_cast<QHoverEvent *>(ev);
            handlePointerY(st, w->mapTo(win, he->position().toPoint()).y());
            break;
        }

        case QEvent::Leave:
            if (w == win)
                st->scheduleHide(kHideDelayMs);
            break;

        case QEvent::FocusIn:
            if (WindowState::isHeaderLineEdit(w, st->header, st->navBar))
                st->reveal();
            break;

        case QEvent::FocusOut:
            if (WindowState::isHeaderLineEdit(w, st->header, st->navBar))
                st->scheduleHide(kHideDelayMs);
            break;

        case QEvent::KeyPress: {
            auto *ke = static_cast<QKeyEvent *>(ev);
            const auto mods = ke->modifiers();
            const int key = ke->key();
            if ((mods & Qt::ControlModifier) &&
                (key == Qt::Key_T || key == Qt::Key_L || key == Qt::Key_K ||
                 key == Qt::Key_W || key == Qt::Key_Tab || key == Qt::Key_Backtab ||
                 (key >= Qt::Key_1 && key <= Qt::Key_9))) {
                st->reveal(kShortcutGraceMs);
            } else if ((mods & Qt::AltModifier) && key == Qt::Key_D) {
                st->reveal(kShortcutGraceMs);
            } else if (key == Qt::Key_Escape &&
                       WindowState::isHeaderLineEdit(QApplication::focusWidget(), st->header, st->navBar)) {
                st->scheduleHide(150);
            }
            break;
        }

        default:
            break;
        }
        return false;
    }

private:
    std::unordered_map<QWidget *, WindowState> states_;

    void handlePointerY(WindowState *st, int y) {
        if (!autohideEnabled() || y < 0)
            return;
        if (!st->shown) {
            if (y <= kRevealTopPx)
                st->reveal();
        } else {
            const int bottom = st->currentHeaderBottom();
            if (y <= bottom + kKeepBufferPx) {
                st->shortcutPinned = false;
                if (st->hideTimer)
                    st->hideTimer->stop();
            } else {
                st->scheduleHide(kHideDelayMs);
            }
        }
    }

    WindowState *ensureWindow(QWidget *win) {
        auto it = states_.find(win);
        if (it != states_.end())
            return &it->second;

        QWidget *tabBar = win->findChild<QWidget *>(QStringLiteral("tabbar"));
        QWidget *navBar = win->findChild<QWidget *>(QStringLiteral("navigationbar"));
        if (!tabBar || !navBar)
            return nullptr;

        QWidget *tabWidget = win->findChild<QWidget *>(QStringLiteral("tabbarwidget"));
        if (!tabWidget)
            tabWidget = tabBar;

        // Walk ancestors of navBar to locate Falkon's shared NavigationContainer
        // (holds both tabBar and navBar without grabbing the entire window).
        QWidget *container = nullptr;
        for (QWidget *p = navBar->parentWidget(); p && p != win; p = p->parentWidget()) {
            const char *cls = p->metaObject() ? p->metaObject()->className() : "";
            if (std::strcmp(cls, "NavigationContainer") == 0) {
                container = p;
                break;
            }
            if (p->isAncestorOf(tabBar) && p->height() > 0 && p->height() < win->height() / 2) {
                container = p;
                break;
            }
        }

        WindowState st;
        st.win = win;
        st.header = container;
        st.tabWidget = tabWidget;
        st.navBar = navBar;
        st.shown = true;

        auto *timer = new QTimer(win);
        timer->setSingleShot(true);
        st.hideTimer = timer;

        auto [insIt, ok] = states_.emplace(win, std::move(st));
        if (!ok)
            return nullptr;

        WindowState *ptr = &insIt->second;
        // Clean up map entry safely when the window is destroyed.
        QObject::connect(win, &QObject::destroyed, this, [this, win] {
            states_.erase(win);
        });
        QObject::connect(timer, &QTimer::timeout, win, [ptr] {
            ptr->shortcutPinned = false;
            if (!ptr->shouldKeepVisible())
                ptr->setPartsVisible(false);
        });

        // Enable hover delivery on the window and its webview area so top-edge hover works on Wayland.
        win->setAttribute(Qt::WA_Hover, true);
        if (auto *web = win->findChild<QWidget *>(QStringLiteral("tabwidget")))
            web->setAttribute(Qt::WA_Hover, true);

        // Align both the tab bar and navigation bar on a crisp 8px Fioren margin grid
        // so favicons (e.g. YouTube) never sit flush against the left window border.
        if (container && container->layout()) {
            container->layout()->setContentsMargins(8, 6, 8, 0);
            container->layout()->setSpacing(0);
        }
        if (QLayout *nLay = navBar->layout()) {
            nLay->setContentsMargins(0, 6, 0, 8);
        }

        if (debugEnabled()) {
            std::fprintf(stderr,
                         "[fioren-autohide] attached win=%p header=%p(%s) tabW=%p(%s) nav=%p\n",
                         static_cast<void *>(win),
                         static_cast<void *>(container),
                         container && container->metaObject() ? container->metaObject()->className() : "none",
                         static_cast<void *>(tabWidget),
                         tabWidget->metaObject() ? tabWidget->metaObject()->className() : "none",
                         static_cast<void *>(navBar));
        }
        return ptr;
    }
};

} // namespace

// Intercept QApplication::exec() so qApp is guaranteed initialized before installing the filter.
extern "C" int _ZN12QApplication4execEv() {
    using ExecFn = int (*)();
    static ExecFn realExec = reinterpret_cast<ExecFn>(dlsym(RTLD_NEXT, "_ZN12QApplication4execEv"));
    if (!realExec)
        return 1;

    // Prevent child processes (QtWebEngineProcess, xdg-open, etc.) from inheriting LD_PRELOAD.
    unsetenv("LD_PRELOAD");

    if (qApp) {
        const QString appName = qApp->applicationName().toLower();
        if (appName.contains(QStringLiteral("falkon"))) {
            auto *filter = new AutoHideFilter(qApp);
            qApp->installEventFilter(filter);
            if (debugEnabled())
                std::fprintf(stderr, "[fioren-autohide] installed on %s (autohide=%d)\n",
                             qPrintable(appName), autohideEnabled() ? 1 : 0);
        }
    }
    return realExec();
}
