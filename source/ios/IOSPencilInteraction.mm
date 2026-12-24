#include "IOSPencilInteraction.h"

#ifdef Q_OS_IOS

#import <UIKit/UIKit.h>
#include <cstdio>

// ============================================================================
// Native Apple Pencil Pro squeeze bridge.
//
// iPadOS 17.5+ delivers squeeze gestures to views that have a
// UIPencilInteraction installed. Apple HIG asks apps to honour the system-wide
// preferred squeeze action (Settings > Apple Pencil > Actions > Squeeze), so
// we forward both the gesture and the resolved action to Qt.
// ============================================================================

#if defined(__IPHONE_OS_VERSION_MAX_ALLOWED) && __IPHONE_OS_VERSION_MAX_ALLOWED >= 170500
#define SN_HAS_PENCIL_SQUEEZE 1
#else
#define SN_HAS_PENCIL_SQUEEZE 0
#endif

static std::function<void(int)> s_pencilSqueezeCallback;
#ifdef SN_HAS_PENCIL_SQUEEZE
static UIPencilInteraction* s_pencilInteraction = nil;
static __weak UIView* s_attachedView = nil;
static int s_installRetries = 0;
#endif

@interface SNPencilInteractionDelegate : NSObject <UIPencilInteractionDelegate>
@end

@implementation SNPencilInteractionDelegate

#if SN_HAS_PENCIL_SQUEEZE
- (void)pencilInteraction:(UIPencilInteraction*)interaction
       didReceiveSqueeze:(UIPencilInteractionSqueeze*)squeeze API_AVAILABLE(ios(17.5))
{
    Q_UNUSED(interaction);
    if (@available(iOS 17.5, *)) {
        // A squeeze is a continuous gesture; act once when it completes.
        if (squeeze.phase != UIPencilInteractionPhaseEnded)
            return;
        if (!s_pencilSqueezeCallback)
            return;

        const UIPencilPreferredAction pref = UIPencilInteraction.preferredSqueezeAction;
        int action = 0;
        switch (pref) {
        case UIPencilPreferredActionSwitchEraser:
            action = 1;
            break;
        case UIPencilPreferredActionSwitchPrevious:
            action = 2;
            break;
        default:
            action = 0;
            break;
        }
        s_pencilSqueezeCallback(action);
    }
}
#endif

@end

static SNPencilInteractionDelegate* s_pencilDelegate = nil;

namespace IOSPencilInteraction {

#ifdef SN_HAS_PENCIL_SQUEEZE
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
    s_pencilSqueezeCallback = std::move(callback);

#if SN_HAS_PENCIL_SQUEEZE
    if (@available(iOS 17.5, *)) {
        UIView* view = findKeyView();
        if (!view) {
            // Qt's UIWindow may not exist yet at Main.cpp startup; retry on
            // the main queue for a short window instead of silently losing it.
            if (s_installRetries < 20) {
                ++s_installRetries;
                dispatch_async(dispatch_get_main_queue(), ^{
                    install(s_pencilSqueezeCallback);
                });
            } else {
                fprintf(stderr, "[IOSPencilInteraction] no keyWindow after retries; squeeze disabled\n");
            }
            return;
        }

        if (s_attachedView == view && s_pencilInteraction)
            return;

        if (!s_pencilDelegate)
            s_pencilDelegate = [[SNPencilInteractionDelegate alloc] init];
        if (!s_pencilInteraction)
            s_pencilInteraction = [[UIPencilInteraction alloc] initWithDelegate:s_pencilDelegate];

        [view addInteraction:s_pencilInteraction];
        s_attachedView = view;
        s_installRetries = 0;
        fprintf(stderr, "[IOSPencilInteraction] squeeze interaction attached\n");
    } else {
        fprintf(stderr, "[IOSPencilInteraction] iPadOS < 17.5, squeeze unavailable\n");
    }
#else
    Q_UNUSED(callback);
    fprintf(stderr, "[IOSPencilInteraction] built with older SDK, squeeze unavailable\n");
#endif
}

int preferredSqueezeAction()
{
#if SN_HAS_PENCIL_SQUEEZE
    if (@available(iOS 17.5, *)) {
        switch (UIPencilInteraction.preferredSqueezeAction) {
        case UIPencilPreferredActionSwitchEraser:   return 1;
        case UIPencilPreferredActionSwitchPrevious: return 2;
        default:                                    return 0;
        }
    }
#endif
    return 0;
}

} // namespace IOSPencilInteraction

#endif // Q_OS_IOS
