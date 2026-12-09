/**
 * games_sdl.cpp - play ESR Arcade on a PC (built when SDL2 is found).
 *
 *   ./build_desktop/esr_games
 *
 * Keyboard
 *   Player 1 : W A S D  + Space / F   (button)
 *   Player 2 : arrows   + Enter / L   (button)
 *   Esc      : quit
 *
 * Gamepad (mirrors the device: one pad, two sticks)
 *   Left stick  + LB / L3 / LT : player 1
 *   Right stick + RB / R3 / RT : player 2
 *   With two pads connected, pad 2's left stick + A drive player 2.
 */
#if __has_include(<SDL2/SDL.h>)
#include <SDL2/SDL.h>
#else
#include <SDL.h>
#endif

#include <stdio.h>

#include "esr/esr.h"
#include "game.h"
#include "games_workers.hpp"

static uint8_t  s_color[GAME_H][GAME_W][3];
static uint16_t s_depth[GAME_H][GAME_W];

static float axis(SDL_GameController* c, SDL_GameControllerAxis a) {
    const float v = (float)SDL_GameControllerGetAxis(c, a) / 32767.0f;
    return (v > -0.15f && v < 0.15f) ? 0.0f : v;
}

static void merge(game_stick_t& s, float x, float y, bool down) {
    if (x * x + y * y > s.x * s.x + s.y * s.y) {
        s.x = x;
        s.y = y;
    }
    s.down = s.down || down;
}

int main(int, char**) {
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    const int scale = 4;
    SDL_Window* win = SDL_CreateWindow("ESR Arcade", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                       GAME_W * scale, GAME_H * scale, SDL_WINDOW_RESIZABLE);
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_PRESENTVSYNC) : nullptr;
    if (!ren && win) ren = SDL_CreateRenderer(win, -1, 0);
    SDL_Texture* tex = ren ? SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGB24,
                                               SDL_TEXTUREACCESS_STREAMING, GAME_W, GAME_H)
                           : nullptr;
    if (!tex) {
        fprintf(stderr, "SDL window setup failed: %s\n", SDL_GetError());
        return 1;
    }
    SDL_RenderSetLogicalSize(ren, GAME_W, GAME_H);

    const esr_config_t cfg = {&s_color[0][0][0], &s_depth[0][0], GAME_W, GAME_H};
    if (esr_init(&cfg) != ESR_OK || !games_init(&s_color[0][0][0], ESR_FORMAT_RGB888)) {
        fprintf(stderr, "ESR / games init failed\n");
        return 1;
    }
    // Render on two threads like the ESP32 does on its two cores.
    GameWorkers workers;
    if (games_set_workers(2, GAMES_SPLIT_AUTO, &cfg, ESR_FORMAT_RGB888)) workers.start(2);

    SDL_GameController* pads[2] = {nullptr, nullptr};
    Uint64 last = SDL_GetPerformanceCounter();
    bool running = true;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            if (e.type == SDL_QUIT) running = false;
            if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE) running = false;
            if (e.type == SDL_CONTROLLERDEVICEADDED) {
                for (SDL_GameController*& p : pads) {
                    if (!p) {
                        p = SDL_GameControllerOpen(e.cdevice.which);
                        break;
                    }
                }
            }
            if (e.type == SDL_CONTROLLERDEVICEREMOVED) {
                for (SDL_GameController*& p : pads) {
                    if (p && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(p)) ==
                                 e.cdevice.which) {
                        SDL_GameControllerClose(p);
                        p = nullptr;
                    }
                }
            }
        }

        const Uint8* k = SDL_GetKeyboardState(nullptr);
        game_input_t in = {};
        in.p[0].x = (float)(k[SDL_SCANCODE_D] - k[SDL_SCANCODE_A]);
        in.p[0].y = (float)(k[SDL_SCANCODE_W] - k[SDL_SCANCODE_S]);
        in.p[0].down = k[SDL_SCANCODE_SPACE] || k[SDL_SCANCODE_F];
        in.p[1].x = (float)(k[SDL_SCANCODE_RIGHT] - k[SDL_SCANCODE_LEFT]);
        in.p[1].y = (float)(k[SDL_SCANCODE_UP] - k[SDL_SCANCODE_DOWN]);
        in.p[1].down = k[SDL_SCANCODE_RETURN] || k[SDL_SCANCODE_L];

        if (pads[0]) {
            SDL_GameController* c = pads[0];
            merge(in.p[0], axis(c, SDL_CONTROLLER_AXIS_LEFTX), -axis(c, SDL_CONTROLLER_AXIS_LEFTY),
                  SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_LEFTSHOULDER) ||
                      SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_LEFTSTICK) ||
                      axis(c, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 0.5f ||
                      (!pads[1] && SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_A)));
            if (!pads[1]) {
                merge(in.p[1], axis(c, SDL_CONTROLLER_AXIS_RIGHTX),
                      -axis(c, SDL_CONTROLLER_AXIS_RIGHTY),
                      SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) ||
                          SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_RIGHTSTICK) ||
                          axis(c, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 0.5f);
            }
        }
        if (pads[1]) {
            SDL_GameController* c = pads[1];
            merge(in.p[1], axis(c, SDL_CONTROLLER_AXIS_LEFTX), -axis(c, SDL_CONTROLLER_AXIS_LEFTY),
                  SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_A) ||
                      SDL_GameControllerGetButton(c, SDL_CONTROLLER_BUTTON_LEFTSHOULDER));
        }

        const Uint64 now = SDL_GetPerformanceCounter();
        const float dt = (float)(now - last) / (float)SDL_GetPerformanceFrequency();
        last = now;
        workers.frame(&in, dt);
        const esr_result_t err = esr_get_error();
        if (err != ESR_OK) fprintf(stderr, "ESR error: %s\n", esr_result_string(err));

        SDL_UpdateTexture(tex, nullptr, s_color, GAME_W * 3);
        SDL_RenderClear(ren);
        SDL_RenderCopy(ren, tex, nullptr, nullptr);
        SDL_RenderPresent(ren);
    }

    for (SDL_GameController* p : pads)
        if (p) SDL_GameControllerClose(p);
    esr_shutdown();
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
