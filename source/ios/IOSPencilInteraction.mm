#include "IOSPencilInteraction.h"

#ifdef Q_OS_IOS

#import <UIKit/UIKit.h>
#include <QDateTime>
#include <QString>
#include <cstdio>

// ============================================================================
// Native Apple Pencil double-tap bridge (Apple Pencil 2 / Pro, iPadOS 12.1+).
//
// Apple HIG asks apps to honour the system-wide preferred double-tap action
// (Settings > Apple Pencil > Double Tap), so we forward both the gesture and
// the resolved preference to Qt. v50 hardens attachment: attach to the
// rootViewController.view (rather than only the UIWindow), re-attach on app
// activation / window changes, and expose in-app diagnostics.
// ============================================================================

#if defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 120100
#define SN_HAS_PENCIL_TAP 1
#else
#define SN_HAS_PENCIL_TAP 0
#endif

static std::function<void(int)> s_pencilTapCallback;
#ifdef SN_HAS_PENCIL_TAP
static UIPencilInteraction* s_pencilInteraction = nil;
static __weak UIView* s_attachedView = nil;
#endif
static int s_attachState = 0;      // 0 = unavailable, 1 = waiting for window, 2 = attached
static bool s_attachIsRootView = false;
static int s_installRetries = 0;
static int s_tapCount = 0;
static qint64 s_lastTapMs = 0;
static int s_forwardedCount = 0;
static qint64 s_lastForwardedMs = 0;

// 0 = Ignore (incl. palette / shortcut actions), 1 = SwitchEraser,
// 2 = SwitchPrevious -- the encoding PencilTapLogic::actionFromRaw expects.
static int systemTapAction()
{
#if SN_HAS_PENCIL_TAP
    if (@available(iOS 12.1, *)) {
        switch (UIPencilInteraction.preferredTapAction) {
        case UIPencilPreferredActionSwitchEraser:
            return 1;
        case UIPencilPreferredActionSwitchPrevious:
            return 2;
        default:
            return 0;
        }
    }
#endif
    return 0;
}

static void forwardTap()
{
    const int action = systemTapAction();
    ++s_tapCount;
    s_lastTapMs = QDateTime::currentMSecsSinceEpoch();
    if (s_pencilTapCallback) {
        ++s_forwardedCount;
        s_lastForwardedMs = QDateTime::currentMSecsSinceEpoch();
        fprintf(stderr, "[IOSPencilInteraction] double-tap received (systemAction=%d, count=%d, forwarded=%d)\n",
                action, s_tapCount, s_forwardedCount);
        s_pencilTapCallback(action);
    } else {
        fprintf(stderr, "[IOSPencilInteraction] double-tap received (systemAction=%d, count=%d) but NO Qt callback installed\n",
                action, s_tapCount);
    }
}

@interface SNPencilInteractionDelegate : NSObject <UIPencilInteractionDelegate>
@end

@implementation SNPencilInteractionDelegate

// iPadOS 17.5+: a discrete tap delivered through the modern callback. UIKit
// documents that when both tap callbacks are implemented only this one is
// called on 17.5+.
#if defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 170500
- (void)pencilInteraction:(UIPencilInteraction*)interaction
           didReceiveTap:(UIPencilInteractionTap*)tap API_AVAILABLE(ios(17.5))
{
    Q_UNUSED(interaction);
    Q_UNUSED(tap);
    forwardTap();
}
#endif

// iPadOS 12.1 - 17.4: the legacy callback is the only one UIKit invokes.
- (void)pencilInteractionDidTap:(UIPencilInteraction*)interaction
{
    Q_UNUSED(interaction);
    forwardTap();
}

@end

static SNPencilInteractionDelegate* s_pencilDelegate = nil;

#ifdef SN_HAS_PENCIL_TAP
static UIView* findTargetView(bool* outIsRootView)
{
    UIApplication* app = UIApplication.sharedApplication;
    UIWindow* keyWindow = nil;

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#if defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 130000
    if (@available(iOS 13.0, *)) {
        for (UIScene* scene in app.connectedScenes) {
            if (![scene isKindOfClass:[UIWindowScene class]]) continue;
            UIWindowScene* ws = (UIWindowScene*)scene;
            if (ws.activationState != UISceneActivationStateForegroundActive) continue;
            for (UIWindow* window in ws.windows) {
                if (window.isKeyWindow) {
                    keyWindow = window;
                    break;
                }
            }
            if (keyWindow) break;
        }
    }
#endif
    if (!keyWindow) keyWindow = app.keyWindow;
#pragma clang diagnostic pop
    if (!keyWindow) {
        for (UIWindow* window in app.windows) {
            if (window.isKeyWindow) {
                keyWindow = window;
                break;
            }
        }
    }
    if (!keyWindow) return nil;

    // UIKit delivers UIPencilInteraction through the hit-test view's
    // responder chain. Attaching to the root view (instead of only the
    // UIWindow) matches Apple's guidance and survives Qt window rebuilds.
    UIView* rootView = keyWindow.rootViewController.view;
    if (rootView) {
        if (outIsRootView) *outIsRootView = true;
        return rootView;
    }
    if (outIsRootView) *outIsRootView = false;
    return keyWindow;
}

static void attachToCurrentWindow()
{
#if SN_HAS_PENCIL_TAP
    if (@available(iOS 12.1, *)) {
        bool isRootView = false;
        UIView* view = findTargetView(&isRootView);
        if (!view) {
            s_attachState = 1;
            return;
        }

        if (!s_pencilDelegate)
            s_pencilDelegate = [[SNPencilInteractionDelegate alloc] init];
        if (!s_pencilInteraction) {
            // -initWithDelegate: is iPadOS 17.5+; plain -init plus the
            // delegate property keeps iPadOS 16 / 17.0-17.4 working too.
            s_pencilInteraction = [[UIPencilInteraction alloc] init];
            s_pencilInteraction.delegate = s_pencilDelegate;
        }

        UIView* attached = s_attachedView;
        if (attached == view && attached.window && s_pencilInteraction) {
            s_attachState = 2;
            s_attachIsRootView = isRootView;
            return;
        }

        if (attached && s_pencilInteraction)
            [attached removeInteraction:s_pencilInteraction];

        [view addInteraction:s_pencilInteraction];
        s_attachedView = view;
        s_attachIsRootView = isRootView;
        s_attachState = 2;
        s_installRetries = 0;
        fprintf(stderr, "[IOSPencilInteraction] double-tap attached to %s\n",
                isRootView ? "rootViewController.view" : "keyWindow");
    }
#endif
}
#endif // SN_HAS_PENCIL_TAP

namespace IOSPencilInteraction {

void install(std::function<void(int)> callback)
{
    // v52: the Qt callback is stateless (it always looks up the active
    // MainWindow), so register it once instead of letting every MainWindow
    // construction overwrite it.
    if (callback && !s_pencilTapCallback) s_pencilTapCallback = std::move(callback);

#if SN_HAS_PENCIL_TAP
    if (@available(iOS 12.1, *)) {
        static dispatch_once_t onceToken;
        dispatch_once(&onceToken, ^{
            // Qt may replace its UIWindow/root view on fullscreen, rotation or
            // Launcher -> MainWindow transitions. Re-check on every activation
            // so the interaction never silently detaches.
            [NSNotificationCenter.defaultCenter
                addObserverForName:UIApplicationDidBecomeActiveNotification
                            object:nil
                             queue:NSOperationQueue.mainQueue
                        usingBlock:^(NSNotification* note) {
                            Q_UNUSED(note);
                            attachToCurrentWindow();
                        }];
        });

        attachToCurrentWindow();
        if (s_attachState != 2 && s_installRetries < 30) {
            ++s_installRetries;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.1 * NSEC_PER_SEC)),
                           dispatch_get_main_queue(), ^{
                               install(nullptr);
                           });
        } else if (s_attachState != 2) {
            fprintf(stderr, "[IOSPencilInteraction] no keyWindow after retries; double-tap disabled\n");
        }
    } else {
        s_attachState = 0;
        fprintf(stderr, "[IOSPencilInteraction] iPadOS < 12.1, double-tap unavailable\n");
    }
#else
    s_attachState = 0;
    fprintf(stderr, "[IOSPencilInteraction] built with older SDK, double-tap unavailable\n");
#endif
}

int preferredTapAction()
{
    return systemTapAction();
}

QString diagnosticSummary()
{
    // v52: diagnostics must be read-only. Re-attaching here made opening the
    // panel mutate the very state it was reporting on.
    QString status;
    switch (s_attachState) {
    case 2:
        status = s_attachIsRootView
            ? QStringLiteral("Attached (root view)")
            : QStringLiteral("Attached (window)");
        break;
    case 1:
        status = QStringLiteral("Waiting for window");
        break;
    default:
        status = QStringLiteral("Unavailable (SDK < 12.1)");
        break;
    }

    const int action = systemTapAction();
    const QString actionName = action == 1 ? QStringLiteral("Switch Eraser")
                             : action == 2 ? QStringLiteral("Switch Previous Tool")
                                           : QStringLiteral("Ignore / palette / other");

    auto formatLast = [](qint64 ms) -> QString {
        if (ms <= 0) return QStringLiteral("never");
        const qint64 elapsed = QDateTime::currentMSecsSinceEpoch() - ms;
        return elapsed < 1000 ? QStringLiteral("just now")
                              : QStringLiteral("%1s ago").arg(elapsed / 1000);
    };
    const QString last = formatLast(s_lastTapMs);

    const QString callback = s_pencilTapCallback
        ? QStringLiteral("installed (forwarded: %1, last: %2)")
              .arg(s_forwardedCount).arg(formatLast(s_lastForwardedMs))
        : QStringLiteral("MISSING (taps cannot reach the app)");

    QString hint;
    if (action != 1 && action != 2)
        hint = QStringLiteral("\nHint: set iPadOS Double-Tap to Switch Eraser, or enable Force Eraser mode in the Pencil settings.");

    return QStringLiteral("Interaction: %1\nSystem double-tap: %2 (%3)\nQt callback: %4\nTaps received: %5, last: %6%7")
        .arg(status, actionName)
        .arg(action)
        .arg(callback)
        .arg(s_tapCount)
        .arg(last)
        .arg(hint);
}

} // namespace IOSPencilInteraction

#endif // Q_OS_IOS
