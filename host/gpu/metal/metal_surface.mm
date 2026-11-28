// metal_surface.mm - the CAMetalLayer side of the swapchain: refresh rate and
// the layer a test uses when it has no window.
#include "metal_device.h"

#import <QuartzCore/QuartzCore.h>

#import <TargetConditionals.h>
#if TARGET_OS_IPHONE
#import <UIKit/UIKit.h>
#else
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#endif
#include <SDL3/SDL.h>
#include <SDL3/SDL_metal.h>

namespace gpu {

double MetalDevice::refresh_period(Swapchain s) {
    CAMetalLayer *layer = nil;
    const double now = CACurrentMediaTime();
    {
        std::lock_guard lock(mutex_);
        auto it = swapchains_.find(s.id);
        if (it == swapchains_.end())
            return 1.0 / 60;
        if (it->second.period_at >= 0 && now - it->second.period_at < 1.0)
            return it->second.period;
        layer = it->second.layer;
    }
    double hz = 0;
#if TARGET_OS_IPHONE
    (void)layer;
    hz = [UIScreen mainScreen].maximumFramesPerSecond;
#else
    // The screen the window is on, else the main one. An adaptive (ProMotion)
    // panel reports no display-mode rate, and reading that as 60 paced every
    // present to 60 Hz on a 120 Hz screen; the screen's own maximum is right.
    NSScreen *screen = nil;
    id delegate = layer.delegate;
    if ([delegate isKindOfClass:[NSView class]])
        screen = ((NSView *)delegate).window.screen;
    if (!screen)
        screen = [NSScreen mainScreen];
    if (@available(macOS 12.0, *))
        hz = screen ? (double)screen.maximumFramesPerSecond : 0.0;
    if (hz <= 1.0)
        if (CGDisplayModeRef mode = CGDisplayCopyDisplayMode(CGMainDisplayID())) {
            hz = CGDisplayModeGetRefreshRate(mode);
            CGDisplayModeRelease(mode);
        }
#endif
    const double period = hz > 1.0 ? 1.0 / hz : 1.0 / 60;
    std::lock_guard lock(mutex_);
    auto it = swapchains_.find(s.id);
    if (it != swapchains_.end()) {
        it->second.period = period;
        it->second.period_at = now;
    }
    return period;
}

void *metal_native_surface_for_window(void *sdl_window) {
    SDL_MetalView view = SDL_Metal_CreateView(static_cast<SDL_Window *>(sdl_window));
    return view ? SDL_Metal_GetLayer(view) : nullptr;
}

void metal_release_window_surface(void *) {
    // The view is owned by the window; SDL_DestroyWindow releases it.
}

void *metal_test_native_surface(int w, int h) {
    CAMetalLayer *layer = [CAMetalLayer layer];
    layer.drawableSize = CGSizeMake(w, h);
    return (__bridge_retained void *)layer;
}

} // namespace gpu
