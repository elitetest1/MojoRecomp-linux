#include "window.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include "../debug_mode.h"
#include "../kernel/klog.h"

namespace {

std::atomic<SDL_Window*> g_window{nullptr};
std::atomic<bool> g_alive{false};
std::atomic<bool> g_focused{false};
std::atomic<bool> g_minimized{false};
std::array<std::atomic<bool>, SDL_SCANCODE_COUNT> g_keyDown{};
std::atomic<uint32_t> g_clientWidth{0};
std::atomic<uint32_t> g_clientHeight{0};
std::atomic<uint64_t> g_resizeGeneration{0};
std::mutex g_ownerMutex;
std::thread::id g_ownerThread{};
bool g_videoInitialized = false;
std::mutex g_titleMutex;
std::string g_pendingTitle;
bool g_hasPendingTitle = false;

bool IsOwnerThread()
{
    std::lock_guard lock(g_ownerMutex);
    return g_ownerThread == std::this_thread::get_id();
}

void SetOwnerThread(std::thread::id owner)
{
    std::lock_guard lock(g_ownerMutex);
    g_ownerThread = owner;
}

SDL_Scancode ToScancode(HostKey key)
{
    const auto value = static_cast<uint8_t>(key);
    const auto firstLetter = static_cast<uint8_t>(HostKey::A);
    const auto lastLetter = static_cast<uint8_t>(HostKey::Z);
    if (value >= firstLetter && value <= lastLetter)
        return static_cast<SDL_Scancode>(SDL_SCANCODE_A + value - firstLetter);

    switch (key)
    {
        case HostKey::Space: return SDL_SCANCODE_SPACE;
        case HostKey::Return: return SDL_SCANCODE_RETURN;
        case HostKey::Tab: return SDL_SCANCODE_TAB;
        case HostKey::LeftShift: return SDL_SCANCODE_LSHIFT;
        case HostKey::RightShift: return SDL_SCANCODE_RSHIFT;
        case HostKey::RightControl: return SDL_SCANCODE_RCTRL;
        case HostKey::Up: return SDL_SCANCODE_UP;
        case HostKey::Down: return SDL_SCANCODE_DOWN;
        case HostKey::Left: return SDL_SCANCODE_LEFT;
        case HostKey::Right: return SDL_SCANCODE_RIGHT;
        case HostKey::Semicolon: return SDL_SCANCODE_SEMICOLON;
        case HostKey::Comma: return SDL_SCANCODE_COMMA;
        case HostKey::Period: return SDL_SCANCODE_PERIOD;
        case HostKey::RightBracket: return SDL_SCANCODE_RIGHTBRACKET;
        case HostKey::LeftBracket: return SDL_SCANCODE_LEFTBRACKET;
        case HostKey::F1: return SDL_SCANCODE_F1;
        case HostKey::F2: return SDL_SCANCODE_F2;
        case HostKey::F3: return SDL_SCANCODE_F3;
        case HostKey::F4: return SDL_SCANCODE_F4;
        case HostKey::F6: return SDL_SCANCODE_F6;
        case HostKey::F7: return SDL_SCANCODE_F7;
        case HostKey::F9: return SDL_SCANCODE_F9;
        case HostKey::F10: return SDL_SCANCODE_F10;
        case HostKey::F12: return SDL_SCANCODE_F12;
        default: return SDL_SCANCODE_UNKNOWN;
    }
}

std::string ToUtf8(const wchar_t* text)
{
    std::string result;
    if (!text)
        return result;

    for (const wchar_t* current = text; *current; ++current)
    {
        uint32_t codePoint = static_cast<uint32_t>(*current);
        if (codePoint <= 0x7Fu)
            result.push_back(static_cast<char>(codePoint));
        else if (codePoint <= 0x7FFu)
        {
            result.push_back(static_cast<char>(0xC0u | (codePoint >> 6)));
            result.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        }
        else if (codePoint <= 0xFFFFu &&
                 (codePoint < 0xD800u || codePoint > 0xDFFFu))
        {
            result.push_back(static_cast<char>(0xE0u | (codePoint >> 12)));
            result.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
            result.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        }
        else if (codePoint <= 0x10FFFFu)
        {
            result.push_back(static_cast<char>(0xF0u | (codePoint >> 18)));
            result.push_back(static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu)));
            result.push_back(static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu)));
            result.push_back(static_cast<char>(0x80u | (codePoint & 0x3Fu)));
        }
    }
    return result;
}

void PublishClientExtent(SDL_Window* window, bool minimized)
{
    int width = 0;
    int height = 0;
    if (window)
        minimized = minimized ||
                    ((SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) != 0);
    if (window && !minimized)
        SDL_GetWindowSizeInPixels(window, &width, &height);

    const uint32_t clientWidth = static_cast<uint32_t>(std::max(width, 0));
    const uint32_t clientHeight = static_cast<uint32_t>(std::max(height, 0));
    g_clientWidth.store(clientWidth, std::memory_order_release);
    g_clientHeight.store(clientHeight, std::memory_order_release);
    const bool isMinimized = minimized || clientWidth == 0 || clientHeight == 0;
    g_minimized.store(isMinimized, std::memory_order_release);
    if (isMinimized)
        g_focused.store(false, std::memory_order_release);
    g_resizeGeneration.fetch_add(1, std::memory_order_acq_rel);
}

void ClearKeys()
{
    for (auto& key : g_keyDown)
        key.store(false, std::memory_order_release);
}

void CloseFromUser()
{
    KLOG("host window closed by user; terminating runtime\n");
    std::_Exit(0);
}

void ApplyPendingTitle()
{
    std::string title;
    {
        std::lock_guard lock(g_titleMutex);
        if (!g_hasPendingTitle)
            return;
        title = std::move(g_pendingTitle);
        g_pendingTitle.clear();
        g_hasPendingTitle = false;
    }

    if (SDL_Window* window = g_window.load(std::memory_order_acquire))
        SDL_SetWindowTitle(window, title.c_str());
}

} // namespace

bool HostWindow_Init(uint32_t width, uint32_t height, bool hidden, bool fullscreen)
{
    if (g_window.load(std::memory_order_acquire))
        return IsOwnerThread();

    SetOwnerThread(std::this_thread::get_id());
    if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
    {
        KLOG("host window: SDL video initialization failed: %s\n", SDL_GetError());
        SetOwnerThread({});
        return false;
    }
    g_videoInitialized = true;

    SDL_WindowFlags flags = SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE;
    if (hidden)
        flags |= SDL_WINDOW_HIDDEN;
    if (fullscreen)
        flags |= SDL_WINDOW_FULLSCREEN;

    SDL_Window* window = SDL_CreateWindow(
        "MojoRecomp - Crash of the Titans",
        static_cast<int>(width), static_cast<int>(height), flags);
    if (!window)
    {
        KLOG("host window: SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        g_videoInitialized = false;
        SetOwnerThread({});
        return false;
    }

    g_focused.store((SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0,
                    std::memory_order_release);
    g_window.store(window, std::memory_order_release);
    g_alive.store(true, std::memory_order_release);
    g_resizeGeneration.store(0, std::memory_order_release);
    PublishClientExtent(window, false);
    KLOG("host window ready: SDL3 client=%ux%u hidden=%u fullscreen=%u ownerTid=%zu\n",
         width, height, hidden ? 1u : 0u, fullscreen ? 1u : 0u,
         std::hash<std::thread::id>{}(std::this_thread::get_id()));
    return true;
}

void HostWindow_Pump()
{
    if (!IsOwnerThread() || !g_alive.load(std::memory_order_acquire))
        return;

    SDL_Event event{};
    while (SDL_PollEvent(&event))
    {
        if (event.type == SDL_EVENT_QUIT)
        {
            CloseFromUser();
        }
        else if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP)
        {
            const int scancode = static_cast<int>(event.key.scancode);
            if (scancode > SDL_SCANCODE_UNKNOWN && scancode < SDL_SCANCODE_COUNT)
                g_keyDown[static_cast<std::size_t>(scancode)].store(
                    event.type == SDL_EVENT_KEY_DOWN, std::memory_order_release);
        }
        else if (event.type >= SDL_EVENT_WINDOW_FIRST &&
                 event.type <= SDL_EVENT_WINDOW_LAST)
        {
            SDL_Window* window = g_window.load(std::memory_order_acquire);
            if (!window || event.window.windowID != SDL_GetWindowID(window))
                continue;

            switch (event.type)
            {
                case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
                    CloseFromUser();
                    break;
                case SDL_EVENT_WINDOW_FOCUS_GAINED:
                    g_focused.store(true, std::memory_order_release);
                    break;
                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    g_focused.store(false, std::memory_order_release);
                    ClearKeys();
                    break;
                case SDL_EVENT_WINDOW_MINIMIZED:
                    PublishClientExtent(window, true);
                    break;
                case SDL_EVENT_WINDOW_RESTORED:
                    g_focused.store(
                        (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0,
                        std::memory_order_release);
                    PublishClientExtent(window, false);
                    break;
                case SDL_EVENT_WINDOW_RESIZED:
                case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                    PublishClientExtent(window, false);
                    break;
                default:
                    break;
            }
        }
    }

    ApplyPendingTitle();
    mojorecomp::debug::PollHotkeys();
}

void HostWindow_Shutdown()
{
    if (!IsOwnerThread())
        return;

    SDL_Window* window = g_window.exchange(nullptr, std::memory_order_acq_rel);
    if (window)
        SDL_DestroyWindow(window);
    if (g_videoInitialized)
    {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
        g_videoInitialized = false;
    }
    ClearKeys();
    g_focused.store(false, std::memory_order_release);
    g_alive.store(false, std::memory_order_release);
    g_minimized.store(true, std::memory_order_release);
    g_clientWidth.store(0, std::memory_order_release);
    g_clientHeight.store(0, std::memory_order_release);
    g_resizeGeneration.fetch_add(1, std::memory_order_acq_rel);
    SetOwnerThread({});
}

void* HostWindow_NativeHandle()
{
    return static_cast<void*>(g_window.load(std::memory_order_acquire));
}

bool HostWindow_Alive()
{
    return g_alive.load(std::memory_order_acquire) &&
           g_window.load(std::memory_order_acquire) != nullptr;
}

bool HostWindow_AcceptsInput()
{
    return HostWindow_Alive() && !g_minimized.load(std::memory_order_acquire) &&
           g_focused.load(std::memory_order_acquire);
}

bool HostWindow_KeyDown(HostKey key)
{
    const SDL_Scancode scancode = ToScancode(key);
    if (scancode <= SDL_SCANCODE_UNKNOWN || scancode >= SDL_SCANCODE_COUNT)
        return false;
    return g_keyDown[static_cast<std::size_t>(scancode)].load(std::memory_order_acquire);
}

void HostWindow_SetTitle(const wchar_t* title)
{
    if (!title || !*title || !HostWindow_Alive())
        return;

    std::string utf8 = ToUtf8(title);
    if (utf8.empty())
        return;
    std::lock_guard lock(g_titleMutex);
    g_pendingTitle = std::move(utf8);
    g_hasPendingTitle = true;
}

bool HostWindow_ConsumeResize(uint64_t& generation, uint32_t& width,
                              uint32_t& height, bool& minimized)
{
    const uint64_t current = g_resizeGeneration.load(std::memory_order_acquire);
    if (current == generation)
        return false;
    width = g_clientWidth.load(std::memory_order_acquire);
    height = g_clientHeight.load(std::memory_order_acquire);
    minimized = g_minimized.load(std::memory_order_acquire);
    generation = current;
    return true;
}
