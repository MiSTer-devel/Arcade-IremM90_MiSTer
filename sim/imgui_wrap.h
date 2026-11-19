#if !defined(IMGUI_WRAP_H)
#define IMGUI_WRAP_H 1

#define IMGUI_DEFINE_MATH_OPERATORS

#include <stdint.h>   // uint32_t: not pulled in transitively by newer libstdc++

#include "imgui.h"
#include "imgui_internal.h"

#include <string>
#include <vector>

bool ImguiInit(const char *title);
void ImguiShutdown();
void ImguiInitWindows();
bool ImguiBeginFrame();
void ImguiEndFrame();
void ImguiSetTitle(const char *title);

// Button word: player 1 directions/buttons in bits 0-9 (MiSTer joystick
// order, as m90's p*_input expects), start1-4 in bits 16-19, coin1-4 in 20-23.
#define BTN_RIGHT 0x0001
#define BTN_LEFT 0x0002
#define BTN_DOWN 0x0004
#define BTN_UP 0x0008
#define BTN_BTN1 0x0010
#define BTN_BTN2 0x0020
#define BTN_BTN3 0x0040
#define BTN_BTN4 0x0080
#define BTN_START1 0x00010000
#define BTN_START2 0x00020000
#define BTN_COIN1 0x00100000
#define BTN_COIN2 0x00200000

uint32_t ImguiGetButtons();
void ImguiSetButtons(uint32_t buttons);
void ImguiSetButtonBits(uint32_t bits);
void ImguiClearButtonBits(uint32_t bits);

struct SDL_Renderer;
SDL_Renderer *ImguiGetRenderer();

class Window
{
  public:
    Window(const char *name, ImGuiWindowFlags flags = 0);
    virtual ~Window();

    // Called before first frame and after sim is initialized

    void Update();

    virtual void Init() = 0;
    virtual void Draw() = 0;

    static void SortWindows();
    static void *SettingsHandlerReadOpen(ImGuiContext *, ImGuiSettingsHandler *, const char *name);
    static void SettingsHandlerReadLine(ImGuiContext *, ImGuiSettingsHandler *, void *entry, const char *line);
    static void SettingsHandlerWriteAll(ImGuiContext *, ImGuiSettingsHandler *handler, ImGuiTextBuffer *buf);

    std::string mTitle;
    bool mEnabled;
    ImGuiWindowFlags mFlags;

    Window *mNext;
    static Window *gHead;
    static std::vector<Window *> gWindows;
};

#endif // IMGUI_WRAP_H
