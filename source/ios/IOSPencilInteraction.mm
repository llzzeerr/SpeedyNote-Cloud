#include "IOSPencilInteraction.h"

#ifdef Q_OS_IOS

#import <UIKit/UIKit.h>
#include <cstdio>

// ============================================================================
// Native Apple Pencil double-tap bridge.
//
// Apple Pencil (2nd generation and later) delivers double-taps on the flat
// side of the barrel to views that have a UIPencilInteraction installed.
// Apple HIG asks apps to honour the system-wide preferred double-tap action
// (Settings > Apple Pencil > Double Tap), so we forward both the gesture and
// the resolved preference to Qt.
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
static int s_installRetries = 0;
#endif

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
    if (!s_pencilTapCallback)
        return;
    s_pencilTapCallback(systemTapAction());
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

namespace IOSPencilInteraction {

#ifdef SN_HAS_PENCIL_TAP
static UIView* findKeyView()
{
    UIApplication* app = UIApplication.sharedApplication;
    if (app.keyWindow)
        return app.keyWindow;
    for (UIWindow* window in app.windows) {
        if (window.isKeyWindow)
            return window;
    }
    return nil;
}
#endif

void install(std::function<void(int)> callback)
{
    s_pencilTapCallback = std::move(callback);

#if SN_HAS_PENCIL_TAP
    if (@available(iOS 12.1, *)) {
        UIView* view = findKeyView();
        if (!view) {
            // Qt's UIWindow may not exist yet at Main.cpp startup; retry on
            // the main queue for a short window instead of silently losing it.
            if (s_installRetries < 20) {
                ++s_installRetries;
                dispatch_async(dispatch_get_main_queue(), ^{
                    install(s_pencilTapCallback);
                });
            } else {
                fprintf(stderr, "[IOSPencilInteraction] no keyWindow after retries; double-tap disabled\n");
            }
            return;
        }

        if (s_attachedView == view && s_pencilInteraction)
            return;

        if (!s_pencilDelegate)
            s_pencilDelegate = [[SNPencilInteractionDelegate alloc] init];
        if (!s_pencilInteraction) {
            // -initWithDelegate: is iPadOS 17.5+; plain -init plus the
            // delegate property keeps iPadOS 16 / 17.0-17.4 working too.
            s_pencilInteraction = [[UIPencilInteraction alloc] init];
            s_pencilInteraction.delegate = s_pencilDelegate;
        }

        [view addInteraction:s_pencilInteraction];
        s_attachedView = view;
        s_installRetries = 0;
        fprintf(stderr, "[IOSPencilInteraction] double-tap interaction attached\n");
    } else {
        fprintf(stderr, "[IOSPencilInteraction] iPadOS < 12.1, double-tap unavailable\n");
    }
#else
    Q_UNUSED(callback);
    fprintf(stderr, "[IOSPencilInteraction] built with older SDK, double-tap unavailable\n");
#endif
}

int preferredTapAction()
{
    return systemTapAction();
}

} // namespace IOSPencilInteraction

#endif // Q_OS_IOS
