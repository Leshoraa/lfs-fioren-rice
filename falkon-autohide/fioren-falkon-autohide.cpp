// Lightweight, Falkon-ABI-independent auto-hide header helper for Qt6 Falkon.
// Hooks QApplication::exec() via LD_PRELOAD, attaches an event-driven filter
// (0% idle CPU, no polling), and hides the tab bar + URL bar until the pointer
// hovers near the top edge or a navigation shortcut/focus event occurs.
//
// Only links Qt6Core/Qt6Gui/Qt6Widgets — survives Falkon updates cleanly.
// Set FIOREN_FALKON_AUTOHIDE=0 to disable, FIOREN_AUTOHIDE_DEBUG=1 to log.

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QEasingCurve>
#include <QElapsedTimer>
#include <QEvent>
#include <QHoverEvent>
#include <QKeyEvent>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPalette>
#include <QPointer>
#include <QRect>
#include <QTabBar>
#include <QTimer>
#include <QVariantAnimation>
#include <QWheelEvent>
#include <QWidget>
#include <QWindow>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <unordered_map>
#include <vector>

namespace {

constexpr int kRevealTopPx = 8;       // tight top-edge strip while hidden
constexpr int kKeepBufferPx = 24;     // comfortable hysteresis below header while shown
constexpr int kRevealDelayMs = 150;   // intentional hover dwell before sliding in
constexpr int kHideDelayMs = 600;     // calm pointer-leave debounce before sliding out
constexpr int kInitialHideMs = 900;   // brief glimpse when a window first opens
constexpr int kShowAnimMs = 260;      // smooth OutCubic reveal duration
constexpr int kHideAnimMs = 240;      // smooth InOutCubic tuck duration
constexpr int kShortcutGraceMs = 1800;
constexpr int kSwipeThresholdPx = 220; // deliberate 2-finger horizontal swipe
constexpr int kSwipeGapResetMs = 260;
constexpr int kSwipeWindowMs = 450;
constexpr int kSwipeCooldownMs = 550;

bool swipeInvertEnabled() {
    static const bool inv = [] {
        const char *v = std::getenv("FIOREN_FALKON_SWIPE_INVERT");
        return v && v[0] && std::strcmp(v, "0") != 0;
    }();
    return inv;
}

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

// Falkon's LocationCompleterView is a QWidget wrapper holding a child QListView.
// LocationCompleterDelegate::paint() ignores QSS ::item:selected color and draws
// selected row text using the QListView's QPalette::HighlightedText (#0b0b0c under
// Fioren's qt6ct scheme). Override the wrapper, inner QAbstractItemView, and viewport
// palettes so selected rows render crisp light text on a subtle dark pill while
// still tracking live qt6ct wallpaper colors.
void setCompleterWidgetPalette(QWidget *target, const QColor &selBg,
                               const QColor &selFg, const QColor &linkFg) {
    if (!target)
        return;
    QPalette cur = target->palette();
    if (cur.color(QPalette::Active, QPalette::Highlight) == selBg &&
        cur.color(QPalette::Active, QPalette::HighlightedText) == selFg &&
        cur.color(QPalette::Inactive, QPalette::HighlightedText) == selFg &&
        cur.color(QPalette::Disabled, QPalette::HighlightedText) == selFg &&
        cur.color(QPalette::Active, QPalette::Link) == linkFg) {
        return;
    }
    for (QPalette::ColorGroup grp : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
        cur.setColor(grp, QPalette::Highlight, selBg);
        cur.setColor(grp, QPalette::HighlightedText, selFg);
        cur.setColor(grp, QPalette::Link, linkFg);
    }
    target->setPalette(cur);
}

void applyCompleterPalette(QWidget *w) {
    if (!w)
        return;
    const QPalette appPal = QApplication::palette();
    const QColor selBg = appPal.color(QPalette::Active, QPalette::Button);
    const QColor selFg = appPal.color(QPalette::Active, QPalette::BrightText);
    const QColor linkFg = appPal.color(QPalette::Active, QPalette::Highlight);
    setCompleterWidgetPalette(w, selBg, selFg, linkFg);
    for (QAbstractItemView *view : w->findChildren<QAbstractItemView *>()) {
        setCompleterWidgetPalette(view, selBg, selFg, linkFg);
        setCompleterWidgetPalette(view->viewport(), selBg, selFg, linkFg);
    }
    if (debugEnabled()) {
        std::fprintf(stderr, "[fioren-autohide] completer palette applied on %s (views=%lld fg=%s bg=%s)\n",
                     w->metaObject() ? w->metaObject()->className() : "?",
                     static_cast<long long>(w->findChildren<QAbstractItemView *>().size()),
                     qPrintable(selFg.name()), qPrintable(selBg.name()));
    }
}

struct SavedChild {
    QPointer<QWidget> w;
    QRect geom;
};

struct WindowState {
    QPointer<QWidget> win;
    QPointer<QWidget> header;     // NavigationContainer when found
    QPointer<QWidget> tabWidget;  // fallback if container not shared
    QPointer<QWidget> navBar;
    QPointer<QWidget> webArea;    // cached tabwidget for 2-finger swipe scoping
    QPointer<QTimer> revealTimer;
    QPointer<QTimer> hideTimer;
    QPointer<QVariantAnimation> anim;
    std::vector<SavedChild> savedChildren;
    QElapsedTimer swipeClock;
    qint64 swipeStartMs = 0;
    qint64 swipeLastMs = 0;
    qint64 swipeCooldownUntilMs = 0;
    int swipeAccumX = 0;
    bool swipeFired = false;
    int capturedHeaderW = 0;
    int lastHeaderHeight = 87;
    int animEndHeight = 87;
    bool targetShown = true;
    bool animating = false;
    bool reversing = false;
    bool shortcutPinned = false;
    bool hasShownOnce = false;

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

    void captureNaturalState() {
        if (!header || animating || !header->isVisible() || header->height() <= 20)
            return;
        lastHeaderHeight = header->height();
        capturedHeaderW = header->width();
        savedChildren.clear();
        const auto children = header->findChildren<QWidget *>(QString(), Qt::FindDirectChildrenOnly);
        savedChildren.reserve(children.size());
        for (QWidget *c : children) {
            if (c && !c->isHidden())
                savedChildren.push_back({c, c->geometry()});
        }
    }

    void applyHeightFrame(int h) {
        if (!header)
            return;
        const int clamped = std::clamp(h, 0, std::max(1, lastHeaderHeight));
        const int offsetY = clamped - lastHeaderHeight;
        const int curW = header->width();
        const int deltaW = (capturedHeaderW > 0 && curW > 0) ? (curW - capturedHeaderW) : 0;
        header->setFixedHeight(clamped);
        for (const auto &sc : savedChildren) {
            if (!sc.w)
                continue;
            QRect g = sc.geom;
            g.moveTop(g.y() + offsetY);
            if (deltaW != 0)
                g.setWidth(std::max(0, g.width() + deltaW));
            sc.w->setGeometry(g);
        }
    }

    void finishAnimation() {
        if (reversing)
            return;
        animating = false;
        if (header) {
            const int curW = header->width();
            const int deltaW = (capturedHeaderW > 0 && curW > 0) ? (curW - capturedHeaderW) : 0;
            for (const auto &sc : savedChildren) {
                if (!sc.w)
                    continue;
                QRect g = sc.geom;
                if (deltaW != 0)
                    g.setWidth(std::max(0, g.width() + deltaW));
                sc.w->setGeometry(g);
            }
            if (!targetShown)
                header->setVisible(false);
            header->setMinimumHeight(0);
            header->setMaximumHeight(QWIDGETSIZE_MAX);
            if (QLayout *lay = header->layout()) {
                lay->setEnabled(true);
                if (targetShown)
                    lay->activate();
            }
            if (targetShown)
                header->setVisible(true);
            header->updateGeometry();
        } else {
            if (tabWidget) tabWidget->setVisible(targetShown);
            if (navBar) navBar->setVisible(targetShown);
        }
        if (debugEnabled()) {
            std::fprintf(stderr, "[fioren-autohide] settled win=%p visible=%d lastH=%d\n",
                         static_cast<void *>(win.data()), targetShown ? 1 : 0, lastHeaderHeight);
        }
    }

    void animateTo(bool visible) {
        if (revealTimer)
            revealTimer->stop();
        if (!header) {
            if (targetShown == visible)
                return;
            targetShown = visible;
            if (!visible && tabWidget && navBar && tabWidget->isVisible() && navBar->isVisible())
                lastHeaderHeight = tabWidget->height() + navBar->height();
            if (tabWidget) tabWidget->setVisible(visible);
            if (navBar) navBar->setVisible(visible);
            return;
        }
        if (targetShown == visible && (!animating || animEndHeight == (visible ? lastHeaderHeight : 0)))
            return;

        int startH = 0;
        if (animating && anim && anim->state() == QAbstractAnimation::Running) {
            startH = anim->currentValue().toInt();
            reversing = true;
            anim->stop();
            reversing = false;
        } else if (!visible) {
            captureNaturalState();
            startH = header->isVisible() ? std::max(0, header->height()) : 0;
            if (startH <= 0) {
                targetShown = false;
                return;
            }
        } else {
            if (savedChildren.empty() && !header->isVisible()) {
                // Fallback if header was somehow hidden before we captured natural geometry.
                header->setMinimumHeight(0);
                header->setMaximumHeight(QWIDGETSIZE_MAX);
                if (QLayout *lay = header->layout()) {
                    lay->setEnabled(true);
                    lay->activate();
                }
                header->setVisible(true);
                captureNaturalState();
                startH = lastHeaderHeight;
                targetShown = true;
                return;
            }
            startH = header->isVisible() ? std::clamp(header->height(), 0, lastHeaderHeight) : 0;
        }

        targetShown = visible;
        const int endH = visible ? lastHeaderHeight : 0;
        animEndHeight = endH;

        if (!anim || startH == endH) {
            finishAnimation();
            return;
        }

        if (QLayout *lay = header->layout())
            lay->setEnabled(false);

        const double span = std::max(1.0, static_cast<double>(lastHeaderHeight));
        const double frac = std::clamp(std::abs(endH - startH) / span, 0.0, 1.0);
        const int baseDur = visible ? kShowAnimMs : kHideAnimMs;
        const int dur = std::max(70, static_cast<int>(std::lround(baseDur * frac)));

        animating = true;
        applyHeightFrame(startH);
        if (visible && !header->isVisible())
            header->setVisible(true);

        anim->setDuration(dur);
        anim->setEasingCurve(visible ? QEasingCurve::OutCubic : QEasingCurve::InOutCubic);
        anim->setStartValue(startH);
        anim->setEndValue(endH);

        if (debugEnabled()) {
            std::fprintf(stderr, "[fioren-autohide] anim win=%p %d->%d dur=%dms targetVisible=%d\n",
                         static_cast<void *>(win.data()), startH, endH, dur, visible ? 1 : 0);
        }
        anim->start();
    }

    int targetHeaderBottom() const {
        if (header) {
            if (header->isVisible()) {
                const int top = header->mapTo(win, QPoint(0, 0)).y();
                const int h = animating ? lastHeaderHeight : std::max(header->height(), 0);
                return top + (h > 0 ? h : lastHeaderHeight);
            }
            return lastHeaderHeight;
        }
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
        if (QApplication::mouseButtons() != Qt::NoButton && targetShown)
            return true;
        // Keep visible while URL bar or any header input (locationbar/search/find) has focus.
        // Queried dynamically because Falkon creates per-tab LocationBar widgets.
        if (isHeaderLineEdit(QApplication::focusWidget(), header, navBar))
            return true;
        return false;
    }

    void focusLocationBar() {
        if (!navBar)
            return;
        QLineEdit *fallback = nullptr;
        for (QLineEdit *le : navBar->findChildren<QLineEdit *>(QStringLiteral("locationbar"))) {
            if (!le)
                continue;
            if (!fallback)
                fallback = le;
            if (le->isVisibleTo(navBar)) {
                le->setFocus(Qt::ShortcutFocusReason);
                le->selectAll();
                return;
            }
        }
        if (fallback) {
            fallback->setFocus(Qt::ShortcutFocusReason);
            fallback->selectAll();
        }
    }

    void reveal(int graceMs = 0) {
        if (revealTimer)
            revealTimer->stop();
        if (hideTimer)
            hideTimer->stop();
        if (graceMs > 0) {
            shortcutPinned = true;
            animateTo(true);
            if (hideTimer)
                hideTimer->start(graceMs);
            return;
        }
        shortcutPinned = false;
        animateTo(true);
    }

    void scheduleHide(int delayMs = kHideDelayMs) {
        if (!autohideEnabled() || !targetShown || !hideTimer)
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
            t != QEvent::KeyPress && t != QEvent::ShortcutOverride &&
            t != QEvent::Wheel &&
            t != QEvent::Show && t != QEvent::WindowActivate) {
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

        if (t == QEvent::Show) {
            if (w->inherits("LocationCompleterView")) {
                applyCompleterPalette(w);
                return false;
            }
            if (QWidget *p = w->parentWidget()) {
                if (p->inherits("LocationCompleterView")) {
                    applyCompleterPalette(p);
                    return false;
                }
            }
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
            // so initial layout height is measured accurately, then slide away smoothly.
            if (!st->hasShownOnce && autohideEnabled() && st->targetShown &&
                st->hideTimer && !st->hideTimer->isActive() && !st->shouldKeepVisible()) {
                st->hasShownOnce = true;
                st->hideTimer->start(kInitialHideMs);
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
            if (w == win) {
                if (st->revealTimer)
                    st->revealTimer->stop();
                st->scheduleHide(kHideDelayMs);
            }
            break;

        case QEvent::FocusIn:
            if (WindowState::isHeaderLineEdit(w, st->header, st->navBar))
                st->reveal();
            break;

        case QEvent::FocusOut:
            if (WindowState::isHeaderLineEdit(w, st->header, st->navBar))
                st->scheduleHide(kHideDelayMs);
            break;

        case QEvent::ShortcutOverride: {
            auto *ke = static_cast<QKeyEvent *>(ev);
            const auto mods = ke->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
            const int key = ke->key();
            // Replace Falkon's built-in Ctrl+L URL bar shortcut with Ctrl+Alt+D.
            if (mods == (Qt::ControlModifier | Qt::AltModifier) && key == Qt::Key_D) {
                ke->accept();
                return true;
            }
            if (mods == Qt::ControlModifier && key == Qt::Key_L) {
                ke->accept();
                return true;
            }
            break;
        }

        case QEvent::KeyPress: {
            auto *ke = static_cast<QKeyEvent *>(ev);
            const auto mods = ke->modifiers();
            const auto cleanMods = mods & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
            const int key = ke->key();
            if (cleanMods == (Qt::ControlModifier | Qt::AltModifier) && key == Qt::Key_D) {
                if (!ke->isAutoRepeat()) {
                    st->reveal(kShortcutGraceMs);
                    st->focusLocationBar();
                }
                return true;
            }
            if (cleanMods == Qt::ControlModifier && key == Qt::Key_L) {
                return true;
            }
            if ((mods & Qt::ControlModifier) &&
                (key == Qt::Key_T || key == Qt::Key_K ||
                 key == Qt::Key_W || key == Qt::Key_Tab || key == Qt::Key_Backtab ||
                 (key >= Qt::Key_1 && key <= Qt::Key_9))) {
                st->reveal(kShortcutGraceMs);
            } else if ((mods & Qt::AltModifier) && key == Qt::Key_D) {
                st->reveal(kShortcutGraceMs);
            } else if (key == Qt::Key_Escape &&
                       WindowState::isHeaderLineEdit(QApplication::focusWidget(), st->header, st->navBar)) {
                st->scheduleHide(250);
            }
            break;
        }

        case QEvent::Wheel:
            handleWheelSwipe(st, w, static_cast<QWheelEvent *>(ev));
            break;

        default:
            break;
        }
        return false;
    }

private:
    std::unordered_map<QWidget *, WindowState> states_;

    static void triggerHistoryNav(WindowState *st, bool goBack) {
        if (!st || !st->win)
            return;
        const char *btnName = goBack ? "navigation-button-back" : "navigation-button-next";
        if (auto *btn = st->win->findChild<QAbstractButton *>(QLatin1String(btnName))) {
            if (btn->isEnabled()) {
                btn->click();
                if (debugEnabled()) {
                    std::fprintf(stderr, "[fioren-autohide] swipe -> %s\n", goBack ? "back" : "forward");
                }
            }
        }
    }

    static void handleWheelSwipe(WindowState *st, QWidget *w, QWheelEvent *we) {
        if (!st || !st->win || !st->webArea)
            return;
        if (we->modifiers() != Qt::NoModifier || QApplication::activePopupWidget() != nullptr)
            return;
        if (w != st->webArea && !st->webArea->isAncestorOf(w))
            return;

        if (!st->swipeClock.isValid())
            st->swipeClock.start();
        const qint64 now = st->swipeClock.elapsed();
        const Qt::ScrollPhase phase = we->phase();

        if (phase == Qt::ScrollBegin) {
            st->swipeAccumX = 0;
            st->swipeFired = false;
            st->swipeStartMs = now;
            st->swipeLastMs = now;
        } else if (phase == Qt::ScrollEnd || phase == Qt::ScrollMomentum) {
            st->swipeAccumX = 0;
            st->swipeFired = false;
            return;
        }
        if (now < st->swipeCooldownUntilMs)
            return;

        const QPoint p = we->pixelDelta();
        const QPoint a = we->angleDelta();
        const int dx = !p.isNull() ? p.x() : (a.x() / 2);
        const int dy = !p.isNull() ? p.y() : (a.y() / 2);
        if (dx == 0 && dy == 0)
            return;

        // Require clear horizontal dominance so vertical/diagonal scrolling never triggers navigation.
        if (std::abs(dy) > std::abs(dx) * 0.45) {
            st->swipeAccumX = 0;
            return;
        }

        if (now - st->swipeLastMs > kSwipeGapResetMs ||
            (st->swipeAccumX > 0 && dx < 0) ||
            (st->swipeAccumX < 0 && dx > 0)) {
            st->swipeAccumX = 0;
            st->swipeFired = false;
            st->swipeStartMs = now;
        }
        st->swipeLastMs = now;
        if (st->swipeFired)
            return;

        if (now - st->swipeStartMs > kSwipeWindowMs) {
            st->swipeAccumX = 0;
            st->swipeStartMs = now;
        }
        st->swipeAccumX += dx;

        if (std::abs(st->swipeAccumX) >= kSwipeThresholdPx) {
            // With natural_scrolling=False: fingers left -> wl_pointer delta < 0 -> Qt dx > 0 (Back).
            bool goBack = (st->swipeAccumX > 0);
            if (swipeInvertEnabled())
                goBack = !goBack;
            if (debugEnabled()) {
                std::fprintf(stderr, "[fioren-autohide] swipe dx=%d dy=%d accum=%d phase=%d back=%d\n",
                             dx, dy, st->swipeAccumX, static_cast<int>(phase), goBack ? 1 : 0);
            }
            st->swipeFired = true;
            st->swipeAccumX = 0;
            st->swipeCooldownUntilMs = now + kSwipeCooldownMs;
            triggerHistoryNav(st, goBack);
        }
    }

    WindowState *lookup(QWidget *win) {
        auto it = states_.find(win);
        return (it != states_.end()) ? &it->second : nullptr;
    }

    void handlePointerY(WindowState *st, int y) {
        if (!autohideEnabled() || y < 0)
            return;
        if (!st->targetShown) {
            if (y <= kRevealTopPx) {
                if (st->animating) {
                    // Pointer returned while closing: reverse smoothly without dwell delay.
                    st->reveal(0);
                } else if (st->revealTimer && !st->revealTimer->isActive()) {
                    st->revealTimer->start(kRevealDelayMs);
                }
            } else if (st->revealTimer) {
                st->revealTimer->stop();
            }
        } else {
            if (st->revealTimer)
                st->revealTimer->stop();
            const int bottom = st->targetHeaderBottom();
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
        if (WindowState *existing = lookup(win))
            return existing;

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
        st.targetShown = true;

        auto *revealTimer = new QTimer(win);
        revealTimer->setSingleShot(true);
        st.revealTimer = revealTimer;

        auto *hideTimer = new QTimer(win);
        hideTimer->setSingleShot(true);
        st.hideTimer = hideTimer;

        auto *anim = new QVariantAnimation(win);
        st.anim = anim;

        auto [insIt, ok] = states_.emplace(win, std::move(st));
        if (!ok)
            return nullptr;

        WindowState *ptr = &insIt->second;
        QPointer<AutoHideFilter> self(this);

        // Clean up map entry safely when the window is destroyed.
        QObject::connect(win, &QObject::destroyed, this, [this, win] {
            states_.erase(win);
        });
        QObject::connect(revealTimer, &QTimer::timeout, win, [self, win] {
            if (!self) return;
            WindowState *s = self->lookup(win);
            if (!s || !autohideEnabled() || s->targetShown) return;
            s->reveal(0);
        });
        QObject::connect(hideTimer, &QTimer::timeout, win, [self, win] {
            if (!self) return;
            WindowState *s = self->lookup(win);
            if (!s) return;
            s->shortcutPinned = false;
            if (!s->shouldKeepVisible())
                s->animateTo(false);
        });
        QObject::connect(anim, &QVariantAnimation::valueChanged, win, [self, win](const QVariant &v) {
            if (!self) return;
            WindowState *s = self->lookup(win);
            if (!s || !s->animating) return;
            s->applyHeightFrame(v.toInt());
        });
        QObject::connect(anim, &QVariantAnimation::finished, win, [self, win] {
            if (!self) return;
            WindowState *s = self->lookup(win);
            if (!s) return;
            s->finishAnimation();
        });

        // Enable hover delivery on the window and its webview area so top-edge hover works on Wayland.
        win->setAttribute(Qt::WA_Hover, true);
        if (auto *web = win->findChild<QWidget *>(QStringLiteral("tabwidget"))) {
            ptr->webArea = web;
            web->setAttribute(Qt::WA_Hover, true);
        }

        // Align both the tab bar and navigation bar on a crisp 8px Fioren margin grid
        // so favicons (e.g. YouTube) never sit flush against the left window border.
        if (container && container->layout()) {
            container->layout()->setContentsMargins(8, 6, 8, 0);
            container->layout()->setSpacing(0);
        }
        if (QLayout *nLay = navBar->layout()) {
            nLay->setContentsMargins(0, 6, 0, 8);
        }
        // Disable Fusion's stray tab bar baseline rule underneath the add-tab button.
        if (auto *tb = qobject_cast<QTabBar *>(tabBar))
            tb->setDrawBase(false);
        for (QTabBar *tb : win->findChildren<QTabBar *>())
            tb->setDrawBase(false);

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
