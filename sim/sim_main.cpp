#include "sim_core.h"
#include "sim_controller.h"
#include "sim_server.h"
#include "sim_ui.h"
#include "sim_video.h"
#include "sim_hierarchy.h"
#include "games.h"
#include "M90.h"
#include "M90___024root.h"
#include "imgui_wrap.h"
#include "sim_sdram.h"
#include "verilated_fst_c.h"

#include <cstdio>
#include <memory>
#include <SDL.h>

int main(int argc, char **argv)
{
    // Make Verilog plusargs available on the model's private context.
    gSimCore.SetCommandArgs(argc, argv);

    bool serverMode = false;
    std::string target;

    for (int i = 1; i < argc; i++)
    {
        std::string arg = argv[i];
        if (arg == "--server" || arg == "--control-stdio")
        {
            serverMode = true;
        }
        else if (!arg.empty() && arg[0] != '-')
        {
            target = arg;
        }
    }

    if (serverMode)
    {
        return RunServer(gSimController);
    }

    UiInit("M90 Simulator");

    auto initResult = gSimController.Initialize(false);
    if (!initResult.ok)
    {
        fprintf(stderr, "Failed to initialize simulator: %s\n", initResult.errorMessage.c_str());
        ImguiShutdown();
        return -1;
    }

    if (target.empty())
    {
        target = "dynablst";
    }

    if (target.length() > 4 && target.substr(target.length() - 4) == ".mra")
    {
        auto loadResult = gSimController.LoadMra(target);
        if (!loadResult.ok)
        {
            fprintf(stderr, "Failed to load MRA: %s\n", loadResult.errorMessage.c_str());
            gSimController.Shutdown();
            ImguiShutdown();
            return -1;
        }
    }
    else
    {
        auto loadResult = gSimController.LoadGame(target);
        if (!loadResult.ok)
        {
            fprintf(stderr, "Failed to load game: %s\n", loadResult.errorMessage.c_str());
            gSimController.Shutdown();
            ImguiShutdown();
            return -1;
        }
        gSimController.Reset(100);
    }

    UiInitWindows();
    UiGameChanged();

    const Uint8 *keyboardState = SDL_GetKeyboardState(NULL);
    bool screenshotKeyPressed = false;

    bool running = true;
    while (running)
    {
        if (!UiBeginFrame())
        {
            running = false;
            break;
        }

        if (keyboardState && keyboardState[SDL_SCANCODE_F12] && !screenshotKeyPressed)
        {
            std::string filename = gSimCore.mVideo->GenerateScreenshotFilename("sim");
            gSimCore.mVideo->SaveScreenshot(filename.c_str());
            screenshotKeyPressed = true;
        }
        else if (keyboardState && !keyboardState[SDL_SCANCODE_F12])
        {
            screenshotKeyPressed = false;
        }

        // Push inputs into the model (keyboard player 1 + start/coin, see the
        // BTN_* layout in imgui_wrap.h; players 2-4 come from the controller).
        gSimCore.mTop->pause = gSimCore.mSystemPause;
        gSimController.ApplyInputState();

        if (gSimCore.mSimulationRun || gSimCore.mSimulationStep)
        {
            if (gSimCore.mSimulationStepVblank)
            {
                gSimCore.TickUntil([&] { return gSimCore.mTop->vblank == 0; }, 0);
                gSimCore.TickUntil([&] { return gSimCore.mTop->vblank != 0; }, 0);
            }
            else
            {
                gSimCore.Tick(gSimCore.mSimulationStepSize);
            }
            gSimCore.mVideo->UpdateTexture();
        }
        gSimCore.mSimulationStep = false;

        UiDraw();
        UiEndFrame();
    }

    gSimController.Shutdown();
    ImguiShutdown();
    return 0;
}
