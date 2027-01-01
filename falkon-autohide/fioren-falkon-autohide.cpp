// Lightweight, Falkon-ABI-independent auto-hide bar helper for Qt6 Falkon.
// Hooks QApplication::exec() via LD_PRELOAD, attaches an event-driven filter
// (0% idle CPU, no polling), places the URL bar above the tab bar at the
// bottom edge (or top with FIOREN_FALKON_HEADER_POS=top), and slides them as
// an opaque overlay so QWebEngineView never resizes or drops GPU tiles.
// Also ensures QtWebEngine's compositor backdrop matches the live dark palette
// so page transitions, new tabs, and 2-finger swipes never flash pure white.
//
// Only links Qt6Core/Qt6Gui/Qt6Widgets — survives Falkon updates cleanly.
// Set FIOREN_FALKON_AUTOHIDE=0 to disable, FIOREN_FALKON_HEADER_POS=top for top,
// FIOREN_AUTOHIDE_DEBUG=1 to log.

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QApplication>
#include <QBoxLayout>
#include <QColor>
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
#include <QStackedWidget>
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

constexpr int kRevealEdgePx = 14;     // comfortable edge strip while hidden (bottom/top)
constexpr int kKeepBufferPx = 24;     // comfortable hysteresis around bar while shown
constexpr int kRevealDelayMs = 0;     // instant reveal on edge hover (no sluggish dwell)
constexpr int kHideDelayMs = 600;     // calm pointer-leave debounce before sliding out
constexpr int kInitialHideMs = 900;   // brief glimpse when a window first opens
constexpr int kShowAnimMs = 200;      // crisp OutCubic reveal duration
constexpr int kHideAnimMs = 220;      // smooth InOutCubic tuck duration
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

bool bottomBarEnabled() {
    static const bool on = [] {
        const char *pos = std::getenv("FIOREN_FALKON_HEADER_POS");
        if (pos && pos[0])
            return std::strcmp(pos, "top") != 0;
        const char *v = std::getenv("FIOREN_FALKON_BOTTOM");
        return !(v && v[0] && std::strcmp(v, "0") == 0);
    }();
    return on;
}

QWidget *directChildHolding(QWidget *container, QWidget *desc) {
    if (!container || !desc)
        return nullptr;
    for (QWidget *w = desc; w && w != container; w = w->parentWidget()) {
        if (w->parentWidget() == container)
            return w;
    }
    return nullptr;
}

// Arrange URL bar directly above the tab bar (tab bar at the very bottom) when
// bottom mode is active, and apply balanced Fioren 8px grid margins.
void applyHeaderOrderAndMargins(QWidget *container, QWidget *tabWidget, QWidget *navBar) {
    const bool bottom = bottomBarEnabled();
    if (container && container->layout()) {
        if (bottom) {
            if (auto *box = qobject_cast<QBoxLayout *>(container->layout())) {
                QWidget *tabSlot = directChildHolding(container, tabWidget);
                QWidget *navSlot = directChildHolding(container, navBar);
                if (tabSlot && navSlot && tabSlot != navSlot) {
                    const int tabIdx = box->indexOf(tabSlot);
                    const int navIdx = box->indexOf(navSlot);
                    if (tabIdx >= 0 && navIdx >= 0 && tabIdx < navIdx) {
                        box->removeWidget(tabSlot);
                        box->addWidget(tabSlot);
                    }
                }
            }
            container->layout()->setContentsMargins(8, 6, 8, 6);
        } else {
            container->layout()->setContentsMargins(8, 6, 8, 0);
        }
        container->layout()->setSpacing(0);
    }
    if (navBar && navBar->layout()) {
        if (bottom)
            navBar->layout()->setContentsMargins(0, 2, 0, 6);
        else
            navBar->layout()->setContentsMargins(0, 6, 0, 8);
    }
}

using WebPageFn = void *(*)(const void *);
using SetBgFn = void (*)(void *, const QColor &);

bool isFalkonApp() {
    static int cached = -1;
    if (cached >= 0)
        return cached == 1;
    QCoreApplication *inst = QCoreApplication::instance();
    if (!inst)
        return false;
    const QString appName = inst->applicationName().toLower();
    if (appName.isEmpty())
        return false;
    cached = appName.contains(QStringLiteral("falkon")) ? 1 : 0;
    return cached == 1;
}

SetBgFn realSetBackgroundColor() {
    static SetBgFn fn = []() -> SetBgFn {
        void *sym = dlsym(RTLD_NEXT, "_ZN14QWebEnginePage18setBackgroundColorERK6QColor");
        return reinterpret_cast<SetBgFn>(sym);
    }();
    return fn;
}

WebPageFn webEngineViewPageFn() {
    static WebPageFn fn = []() -> WebPageFn {
        void *sym = dlsym(RTLD_DEFAULT, "_ZNK14QWebEngineView4pageEv");
        return reinterpret_cast<WebPageFn>(sym);
    }();
    return fn;
}

// Track the active dark window palette color (e.g. #0b0b0c under Fioren's qt6ct
// scheme). Returns an invalid QColor on light themes so light setups stay untouched.
QColor darkBackdropColor() {
    if (!qApp)
        return QColor();
    const QColor c = QApplication::palette().color(QPalette::Active, QPalette::Window);
    if (!c.isValid() || c.alpha() != 255 || c.lightness() >= 64)
        return QColor();
    return c;
}

bool isNearPureWhite(const QColor &c) {
    return c.isValid() && c.alpha() == 255 &&
           c.red() >= 250 && c.green() >= 250 && c.blue() >= 250;
}

void applyDarkWidgetPalette(QWidget *w, const QColor &bg, bool autoFill) {
    if (!w || !bg.isValid())
        return;
    QPalette cur = w->palette();
    bool changed = false;
    for (QPalette::ColorGroup grp : {QPalette::Active, QPalette::Inactive, QPalette::Disabled}) {
        if (cur.color(grp, QPalette::Window) != bg) {
            cur.setColor(grp, QPalette::Window, bg);
            changed = true;
        }
        if (cur.color(grp, QPalette::Base) != bg) {
            cur.setColor(grp, QPalette::Base, bg);
            changed = true;
        }
    }
    if (changed)
        w->setPalette(cur);
    if (autoFill && !w->autoFillBackground())
        w->setAutoFillBackground(true);
}

void applyDarkWebBackground(QWidget *view) {
    if (!view || !view->inherits("QWebEngineView"))
        return;
    const QColor bg = darkBackdropColor();
    if (!bg.isValid())
        return;
    applyDarkWidgetPalette(view, bg, false);
    WebPageFn getPage = webEngineViewPageFn();
    SetBgFn setBg = realSetBackgroundColor();
    if (!getPage || !setBg)
        return;
    void *page = getPage(view);
    if (!page)
        return;
    const quintptr pageKey = reinterpret_cast<quintptr>(page);
    const quint32 rgba = static_cast<quint32>(bg.rgba());
    if (view->property("_fioren_bg_page").toULongLong() == pageKey &&
        view->property("_fioren_bg_rgba").toUInt() == rgba) {
        return;
    }
    setBg(page, bg);
    view->setProperty("_fioren_bg_page", QVariant::fromValue<qulonglong>(pageKey));
    view->setProperty("_fioren_bg_rgba", QVariant::fromValue<quint32>(rgba));
    if (debugEnabled()) {
        std::fprintf(stderr, "[fioren-autohide] dark bg set view=%p page=%p color=%s\n",
                     static_cast<void *>(view), page, qPrintable(bg.name()));
    }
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
    int overlayBaseY = 0;
    int overlayOffsetY = 0;
    int animEndValue = 0;
    bool overlayDetached = false;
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

    void applyDarkSurfaces() {
        const QColor bg = darkBackdropColor();
        if (!bg.isValid())
            return;
        if (header)
            applyDarkWidgetPalette(header, bg, true);
        if (webArea) {
            applyDarkWidgetPalette(webArea, bg, true);
            for (QStackedWidget *sw : webArea->findChildren<QStackedWidget *>())
                applyDarkWidgetPalette(sw, bg, true);
        }
        if (win) {
            for (QWidget *child : win->findChildren<QWidget *>()) {
                if (child && child->inherits("QWebEngineView"))
                    applyDarkWebBackground(child);
            }
        }
    }

    // Anchor Y in parent coordinates: flush to bottom edge in bottom mode, else top.
    int overlayAnchorY() const {
        if (!header)
            return 0;
        if (bottomBarEnabled()) {
            QWidget *parent = header->parentWidget();
            if (parent && parent->height() > 0)
                return std::max(0, parent->height() - lastHeaderHeight);
        }
        return overlayBaseY;
    }

    int hiddenOffset() const {
        return bottomBarEnabled() ? lastHeaderHeight : -lastHeaderHeight;
    }

    // Detach NavigationContainer from its parent QVBoxLayout once so show/hide
    // animates purely via header->setGeometry(). The sibling web area stays at
    // full window height throughout — zero Chromium resize, zero tile drops.
    bool detachOverlayIfReady() {
        if (overlayDetached || !autohideEnabled() || !header || !header->isVisible())
            return overlayDetached;
        if (header->height() <= 20)
            return false;
        QWidget *parent = header->parentWidget();
        if (!parent || !parent->layout())
            return false;
        const int pw = parent->width();
        const int ph = parent->height();
        if (pw <= 0 || ph <= header->height())
            return false;

        applyHeaderOrderAndMargins(header, tabWidget, navBar);
        if (QLayout *hLay = header->layout()) {
            hLay->setEnabled(true);
            hLay->activate();
        }

        overlayBaseY = std::max(0, header->geometry().top());
        lastHeaderHeight = std::max(header->height(), header->sizeHint().height());
        if (lastHeaderHeight <= 20)
            lastHeaderHeight = header->height();
        overlayOffsetY = 0;

        const QColor bg = darkBackdropColor();
        if (bg.isValid())
            applyDarkWidgetPalette(header, bg, true);

        QLayout *parentLay = parent->layout();
        parentLay->removeWidget(header);
        parentLay->activate();

        header->setMinimumHeight(0);
        header->setMaximumHeight(QWIDGETSIZE_MAX);
        if (QLayout *hLay = header->layout()) {
            hLay->setEnabled(true);
            hLay->activate();
        }
        const int anchorY = overlayAnchorY();
        header->setGeometry(0, anchorY, pw, lastHeaderHeight);
        header->raise();
        overlayDetached = true;

        if (debugEnabled()) {
            std::fprintf(stderr,
                         "[fioren-autohide] detached overlay win=%p pos=%s parent=%p(%s) anchorY=%d h=%d parent=%dx%d\n",
                         static_cast<void *>(win.data()),
                         bottomBarEnabled() ? "bottom" : "top",
                         static_cast<void *>(parent),
                         parent->metaObject() ? parent->metaObject()->className() : "?",
                         anchorY, lastHeaderHeight, pw, ph);
        }
        return true;
    }

    void syncOverlayGeometry() {
        if (!overlayDetached || !header)
            return;
        QWidget *parent = header->parentWidget();
        if (!parent || parent->width() <= 0)
            return;
        const int y = overlayAnchorY() + overlayOffsetY;
        header->setGeometry(0, y, parent->width(), lastHeaderHeight);
        if (header->isVisible())
            header->raise();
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

    void applyAnimFrame(int val) {
        if (!header)
            return;
        if (overlayDetached) {
            const int span = std::max(1, lastHeaderHeight);
            if (bottomBarEnabled())
                overlayOffsetY = std::clamp(val, 0, span);
            else
                overlayOffsetY = std::clamp(val, -span, 0);
            syncOverlayGeometry();
            return;
        }
        const int clamped = std::clamp(val, 0, std::max(1, lastHeaderHeight));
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
        if (header && overlayDetached) {
            overlayOffsetY = targetShown ? 0 : hiddenOffset();
            syncOverlayGeometry();
            header->setVisible(targetShown);
            if (targetShown)
                header->raise();
        } else if (header) {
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
            std::fprintf(stderr, "[fioren-autohide] settled win=%p visible=%d overlay=%d offsetY=%d lastH=%d\n",
                         static_cast<void *>(win.data()), targetShown ? 1 : 0,
                         overlayDetached ? 1 : 0, overlayOffsetY, lastHeaderHeight);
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

        if (autohideEnabled() && !overlayDetached)
            detachOverlayIfReady();

        if (overlayDetached) {
            const int offHidden = hiddenOffset();
            const int endY = visible ? 0 : offHidden;
            if (targetShown == visible && (!animating || animEndValue == endY))
                return;

            const int lo = std::min(0, offHidden);
            const int hi = std::max(0, offHidden);
            int startY = overlayOffsetY;
            if (animating && anim && anim->state() == QAbstractAnimation::Running) {
                startY = anim->currentValue().toInt();
                reversing = true;
                anim->stop();
                reversing = false;
            } else {
                startY = header->isVisible() ? std::clamp(overlayOffsetY, lo, hi) : offHidden;
            }

            targetShown = visible;
            animEndValue = endY;

            if (!anim || startY == endY) {
                finishAnimation();
                return;
            }

            const double span = std::max(1.0, static_cast<double>(lastHeaderHeight));
            const double frac = std::clamp(std::abs(endY - startY) / span, 0.0, 1.0);
            const int baseDur = visible ? kShowAnimMs : kHideAnimMs;
            const int dur = std::max(70, static_cast<int>(std::lround(baseDur * frac)));

            animating = true;
            // Position off-screen first before showing so there is zero 1-frame jump at y=0.
            applyAnimFrame(startY);
            if (visible) {
                if (!header->isVisible())
                    header->setVisible(true);
                header->raise();
            }

            anim->setDuration(dur);
            anim->setEasingCurve(visible ? QEasingCurve::OutCubic : QEasingCurve::InOutCubic);
            anim->setStartValue(startY);
            anim->setEndValue(endY);

            if (debugEnabled()) {
                std::fprintf(stderr, "[fioren-autohide] anim-overlay win=%p %d->%d dur=%dms targetVisible=%d\n",
                             static_cast<void *>(win.data()), startY, endY, dur, visible ? 1 : 0);
            }
            anim->start();
            return;
        }

        if (targetShown == visible && (!animating || animEndValue == (visible ? lastHeaderHeight : 0)))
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
        animEndValue = endH;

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
        applyAnimFrame(startH);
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

    int targetHeaderTop() const {
        if (header) {
            if (overlayDetached) {
                QWidget *parent = header->parentWidget();
                return parent ? parent->mapTo(win, QPoint(0, overlayAnchorY())).y() : overlayAnchorY();
            }
            if (header->isVisible())
                return header->mapTo(win, QPoint(0, 0)).y();
            return win ? std::max(0, win->height() - lastHeaderHeight) : 0;
        }
        int top = win ? win->height() : 0;
        if (tabWidget && tabWidget->isVisible())
            top = std::min(top, tabWidget->mapTo(win, QPoint(0, 0)).y());
        if (navBar && navBar->isVisible())
            top = std::min(top, navBar->mapTo(win, QPoint(0, 0)).y());
        return top;
    }

    int targetHeaderBottom() const {
        if (header) {
            if (overlayDetached) {
                QWidget *parent = header->parentWidget();
                const int top = parent ? parent->mapTo(win, QPoint(0, overlayAnchorY())).y() : overlayAnchorY();
                return top + lastHeaderHeight;
            }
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
            t != QEvent::Wheel && t != QEvent::Resize && t != QEvent::Move &&
            t != QEvent::Show && t != QEvent::WindowActivate &&
            t != QEvent::ApplicationPaletteChange) {
            return false;
        }

        if (t == QEvent::ApplicationPaletteChange) {
            for (auto &kv : states_)
                kv.second.applyDarkSurfaces();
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

        if (t == QEvent::Show || (bottomBarEnabled() && (t == QEvent::Resize || t == QEvent::Move))) {
            QWidget *completer = nullptr;
            if (w->inherits("LocationCompleterView"))
                completer = w;
            else if (QWidget *p = w->parentWidget(); p && p->inherits("LocationCompleterView"))
                completer = p;
            if (completer) {
                if (t == QEvent::Show)
                    applyCompleterPalette(completer);
                if (bottomBarEnabled())
                    repositionCompleterAboveUrlBar(completer);
                return false;
            }
        }
        if (t == QEvent::Move)
            return false;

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
            if (w->inherits("QWebEngineView")) {
                applyDarkWebBackground(w);
                break;
            }
            // On first show of a main browser window, keep visible momentarily
            // so initial layout height is measured accurately, then slide away smoothly.
            if (!st->hasShownOnce && w == win) {
                st->hasShownOnce = true;
                QPointer<AutoHideFilter> self(this);
                QTimer::singleShot(0, win, [self, win] {
                    if (!self) return;
                    WindowState *s = self->lookup(win);
                    if (!s) return;
                    s->applyDarkSurfaces();
                    if (autohideEnabled())
                        s->detachOverlayIfReady();
                });
                if (autohideEnabled() && st->targetShown &&
                    st->hideTimer && !st->hideTimer->isActive() && !st->shouldKeepVisible()) {
                    st->hideTimer->start(kInitialHideMs);
                }
            }
            break;

        case QEvent::WindowActivate:
            st->applyDarkSurfaces();
            break;

        case QEvent::Resize:
            if (st->overlayDetached && st->header &&
                (w == win || w == st->header->parentWidget())) {
                st->syncOverlayGeometry();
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

    // Keep the URL autocomplete popup above the URL bar when the bar sits at the bottom.
    void repositionCompleterAboveUrlBar(QWidget *completer) {
        if (!completer)
            return;
        if (completer->property("_fioren_repositioning").toBool())
            return;
        QWidget *focus = QApplication::focusWidget();
        if (!focus)
            return;
        QWidget *win = focus->window();
        if (!win)
            return;
        WindowState *st = lookup(win);
        if (!st || !st->navBar)
            return;
        const int navTopInWin = st->navBar->mapTo(win, QPoint(0, 0)).y();
        const int navLeftInWin = st->navBar->mapTo(win, QPoint(0, 0)).x();
        const int ch = completer->height();
        if (ch <= 0)
            return;
        const int targetYInWin = std::max(0, navTopInWin - ch - 4);
        const int targetH = std::max(0, navTopInWin - 4 - targetYInWin);
        QPoint desiredPos;
        if (completer->isWindow()) {
            const QPoint origin = win->mapToGlobal(QPoint(0, targetYInWin));
            desiredPos = QPoint(completer->x(), origin.y());
            // Clamp X inside window if popup was placed relative to locationbar.
            if (desiredPos.x() == 0)
                desiredPos.setX(win->mapToGlobal(QPoint(navLeftInWin, 0)).x());
        } else if (QWidget *parent = completer->parentWidget()) {
            const QPoint inParent = parent->mapFrom(win, QPoint(0, targetYInWin));
            desiredPos = QPoint(completer->x(), std::max(0, inParent.y()));
        } else {
            return;
        }
        completer->setProperty("_fioren_repositioning", true);
        if (targetH > 0 && ch > targetH)
            completer->resize(completer->width(), targetH);
        if (completer->pos() != desiredPos)
            completer->move(desiredPos);
        completer->setProperty("_fioren_repositioning", false);
        if (debugEnabled()) {
            std::fprintf(stderr,
                         "[fioren-autohide] completer pos=%d,%d size=%dx%d isWin=%d navTopInWin=%d\n",
                         completer->x(), completer->y(), completer->width(), completer->height(),
                         completer->isWindow() ? 1 : 0, navTopInWin);
        }
    }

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
        if (bottomBarEnabled()) {
            const int winH = st->win ? st->win->height() : 0;
            if (winH <= 0)
                return;
            if (!st->targetShown) {
                if (y >= winH - kRevealEdgePx) {
                    if (st->animating || kRevealDelayMs <= 0) {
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
                const int top = st->targetHeaderTop();
                if (y >= top - kKeepBufferPx) {
                    st->shortcutPinned = false;
                    if (st->hideTimer)
                        st->hideTimer->stop();
                } else {
                    st->scheduleHide(kHideDelayMs);
                }
            }
            return;
        }
        if (!st->targetShown) {
            if (y <= kRevealEdgePx) {
                if (st->animating || kRevealDelayMs <= 0) {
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
            s->applyAnimFrame(v.toInt());
        });
        QObject::connect(anim, &QVariantAnimation::finished, win, [self, win] {
            if (!self) return;
            WindowState *s = self->lookup(win);
            if (!s) return;
            s->finishAnimation();
        });

        // Enable hover delivery on the window and its webview area so edge hover works on Wayland.
        win->setAttribute(Qt::WA_Hover, true);
        if (auto *web = win->findChild<QWidget *>(QStringLiteral("tabwidget"))) {
            ptr->webArea = web;
            web->setAttribute(Qt::WA_Hover, true);
        }

        // Put URL bar directly above the tab bar at the bottom edge (or top when opted out)
        // with balanced 8px Fioren grid margins.
        applyHeaderOrderAndMargins(container, tabWidget, navBar);
        if (!autohideEnabled() && bottomBarEnabled() && container && container->parentWidget()) {
            if (auto *pBox = qobject_cast<QBoxLayout *>(container->parentWidget()->layout())) {
                if (pBox->indexOf(container) >= 0) {
                    pBox->removeWidget(container);
                    pBox->addWidget(container);
                }
            }
        }
        // Disable Fusion's stray tab bar baseline rule underneath the add-tab button.
        if (auto *tb = qobject_cast<QTabBar *>(tabBar))
            tb->setDrawBase(false);
        for (QTabBar *tb : win->findChildren<QTabBar *>())
            tb->setDrawBase(false);

        ptr->applyDarkSurfaces();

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

// Intercept QWebEnginePage::setBackgroundColor() so Falkon's default pure-white
// BackgroundColorLoaded/Loading values never strobe bright white on dark themes
// during new tabs, page loads, or 2-finger swipe Back/Forward navigation.
extern "C" void _ZN14QWebEnginePage18setBackgroundColorERK6QColor(void *self, const QColor &color) {
    SetBgFn realSetBg = realSetBackgroundColor();
    if (!realSetBg || realSetBg == &_ZN14QWebEnginePage18setBackgroundColorERK6QColor)
        return;
    if (isFalkonApp() && isNearPureWhite(color)) {
        const QColor bg = darkBackdropColor();
        if (bg.isValid()) {
            if (debugEnabled()) {
                static int logged = 0;
                if (logged < 8) {
                    ++logged;
                    std::fprintf(stderr, "[fioren-autohide] override white page bg -> %s (page=%p)\n",
                                 qPrintable(bg.name()), self);
                }
            }
            realSetBg(self, bg);
            return;
        }
    }
    realSetBg(self, color);
}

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
                std::fprintf(stderr, "[fioren-autohide] installed on %s (autohide=%d pos=%s)\n",
                             qPrintable(appName), autohideEnabled() ? 1 : 0,
                             bottomBarEnabled() ? "bottom" : "top");
        }
    }
    return realExec();
}
