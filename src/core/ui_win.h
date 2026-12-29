// GENERIC (Windows). What the UI_* contract needs from Windows besides drawing: picture files for
// UI_DRAW_IMAGE and the pointer for UI_MOUSE.
//
// Pictures: plugins name them relative to <game>\shvi\images\ ("vehicles/0x1A2B3C4D", extension optional:
// .png, .jpg, .jpeg, .webp are tried). Absolute paths, drive letters and ".." are refused, so a plugin can
// only point the renderer at that folder. Lookups are cached; the folder is read, never written.
//
// Pointer: while a menu asks for it every frame (UI_MOUSE(1)), the OS cursor is let out of any clip the
// host set (larp pins it to the window centre for mouse look), its position is read relative to the
// window the overlay draws on, and the overlay draws its own arrow (the host may have hidden the OS
// cursor). When the menu stops asking for ~1 s the clip the host had is put back.
#pragma once
#include <cstdint>
#include <string>
#include <string_view>

struct HWND__;

namespace shvi::uiwin {

void SetImageRoot(const std::wstring& dir);  // <game>\shvi\images\ (with or without the trailing slash)
std::string ResolveImage(std::string_view relative);  // UTF-8 full path, or "" (refused or no such file)

// The window the overlay draws on, and the part of its client area the menu is laid out in (pixels).
void SetView(HWND__* hwnd, float clientW, float clientH);
// From the script thread: draw::kMouse* bits (draw.h).
std::uint64_t PollMouse(bool want);
// From the present thread: releases the pointer once the menu stopped asking; true (and the position in
// 0..1 of the view) while the arrow should be drawn.
bool CursorForPresent(float* nx, float* ny, bool own);  // own: the menu draws its own pointer (the OS one is hidden for it)
// The window's WM_SETCURSOR: true (and the OS cursor hidden) while a menu draws its own pointer.
bool HideOsCursor();
// The wheel: the window procedure adds WM_MOUSEWHEEL deltas while a menu has the pointer (true: eaten);
// PollMouse hands out whole notches in bits 48..55 (signed).
bool AddWheel(int delta);
// A menu asked for the pointer in the last ~1 s (exported to the host: larp lets go of mouse look).
bool WantsPointer();

}  // namespace shvi::uiwin
