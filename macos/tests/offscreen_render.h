// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 离屏出图固定 2× 倍率，与这台机器接的屏幕无关（ObjC 测试用；Swift 测试用 TestPixels.render）
#pragma once
#import <AppKit/AppKit.h>

static inline NSBitmapImageRep *s2a_render_offscreen(NSView *view) {
    NSRect b = view.bounds; const CGFloat scale = 2;
    if (b.size.width <= 0 || b.size.height <= 0) return nil;
    NSBitmapImageRep *rep = [[NSBitmapImageRep alloc] initWithBitmapDataPlanes:NULL
        pixelsWide:(NSInteger)llround(b.size.width * scale) pixelsHigh:(NSInteger)llround(b.size.height * scale)
        bitsPerSample:8 samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0];
    rep.size = b.size;
    [view cacheDisplayInRect:b toBitmapImageRep:rep];
    return rep;
}
