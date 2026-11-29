/*
 * SPDX-FileCopyrightText: 2026 Zeal 8-bit Computer <contact@zeal8bit.com>
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "app/keymap.h"
#include "app/screen_view.h"
#include <FL/Fl.H>
#include <FL/Fl_Window.H>
#include <FL/platform.H>
#import <AppKit/AppKit.h>
#import <Carbon/Carbon.h>

extern "C" {
#include "hw/keys.h"
}

namespace zui::app {

/* Cocoa can consume the Help-position key-down before FLTK delivers it
 * to the screen widget. Forward its physical transitions before dispatch. */
int mac_insert_event(void* native_event, void*)
{
    NSEvent* event = (NSEvent*)native_event;
    const NSEventType type = event.type;
    if (type != NSEventTypeKeyDown && type != NSEventTypeKeyUp && type != NSEventTypeFlagsChanged)
        return 0;
    if (event.keyCode != kVK_Help)
        return 0;
    auto* screen = dynamic_cast<ScreenView*>(Fl::focus());
    if (!screen || !screen->window() || event.window != (NSWindow*)fl_mac_xid(screen->window()))
        return 0;
    const bool down = type == NSEventTypeFlagsChanged
        ? (event.modifierFlags & NSEventModifierFlagHelp) != 0 : type == NSEventTypeKeyDown;
    fz_key_event(ZEAL_KEY_INSERT, down);
    return 1;
}

} // namespace zui::app
