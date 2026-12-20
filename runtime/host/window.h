#pragma once

#include <cstdint>

enum class HostKey : uint8_t
{
    A, B, C, D, E, F, G, H, I, J, K, L, M,
    N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    Space, Return, Tab, LeftShift, RightShift, RightControl,
    Up, Down, Left, Right, Semicolon, Comma, Period,
    RightBracket, LeftBracket, F1, F2, F3, F4, F6, F7, F9, F10, F12,
};

// Host window and key seams keep platform handles and key codes out of runtime
// callers. Windows owns a Win32 message thread; Linux initializes and pumps SDL3
// on the process main thread.
bool HostWindow_Init(uint32_t width, uint32_t height, bool hidden, bool fullscreen = false);
// Linux callers must run this on the thread that initialized the SDL video subsystem.
void HostWindow_Pump();
void HostWindow_Shutdown();
void* HostWindow_NativeHandle();
bool HostWindow_Alive();
bool HostWindow_AcceptsInput();
void HostWindow_SetTitle(const wchar_t* title);
bool HostWindow_KeyDown(HostKey key);
bool HostWindow_ConsumeResize(uint64_t& generation, uint32_t& width,
                              uint32_t& height, bool& minimized);
