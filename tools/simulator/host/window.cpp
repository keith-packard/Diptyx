/*
 * SPDX-License-Identifier: MIT
 *
 * Copyright © 2026 Keith Packard
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy of this
 * software and associated documentation files (the "Software"), to deal in the Software
 * without restriction, including without limitation the rights to use, copy, modify, merge,
 * publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons
 * to whom the Software is furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all copies or
 * substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR
 * PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE
 * FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
 * OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
 * DEALINGS IN THE SOFTWARE.
 */
// The simulator's window (SDL3): the two pages side by side as the panels show them, and the
// keyboard for the buttons, as a page-turn remote's keys press them on the device:
//   Left, Page Up: Page Left     Right, Page Down: Page Right
//   Up, Down: the joystick       Enter, Space: Center      Escape, Backspace: back (Page Left)
//   F12: a picture of the pages, diptyx-N.png in the current folder
#ifdef HAVE_SDL3
#include "sim.h"

#include <SDL3/SDL.h>
#include <cstdio>
#include <string>
#include <vector>

void simCommand(const std::string &command);
void simPass();
bool simQuitting();

static const int BORDER = 24, PAGE_W = 480, PAGE_H = 648;
static const int WIDTH = 2 * PAGE_W + 3 * BORDER, HEIGHT = PAGE_H + 2 * BORDER;

static const char *buttonFor(SDL_Keycode key)
{
    switch (key) {
    case SDLK_LEFT: case SDLK_PAGEUP: case SDLK_ESCAPE: case SDLK_BACKSPACE: return "pageleft";
    case SDLK_RIGHT: case SDLK_PAGEDOWN: return "pageright";
    case SDLK_UP: return "up";
    case SDLK_DOWN: return "down";
    case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: return "middle";
    default: return nullptr;
    }
}

int windowLoop(double scale)
{
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    SDL_Window *window = SDL_CreateWindow("Diptyx", (int)(WIDTH * scale), (int)(HEIGHT * scale), SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, WIDTH, HEIGHT) : nullptr;
    if (!texture) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    // Scaled in whole pixels when it can be, so the panels' pixels stay sharp.
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
    SDL_SetRenderLogicalPresentation(renderer, WIDTH, HEIGHT, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    std::vector<uint8_t> pixels(WIDTH * HEIGHT * 3, 160);
    uint32_t drawn = ~0u;
    int shots = 0;
    while (!simQuitting()) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) simCommand("quit");
            else if (event.type == SDL_EVENT_KEY_DOWN) {
                if (event.key.key == SDLK_F12) {
                    std::string name = "diptyx-" + std::to_string(++shots) + ".png";
                    simCommand("shot " + name);
                } else if (const char *button = buttonFor(event.key.key)) {
                    simCommand(std::string("press ") + button);
                }
            }
        }
        simPass();
        if (Sim::updates() != drawn) {
            drawn = Sim::updates();
            for (int side = 0; side < 2; side++) {
                const std::vector<uint8_t> &page = Sim::page(side == 0);
                for (int y = 0; y < PAGE_H; y++) {
                    uint8_t *row = &pixels[((BORDER + y) * WIDTH + BORDER + side * (PAGE_W + BORDER)) * 3];
                    for (int x = 0; x < PAGE_W; x++) row[3 * x] = row[3 * x + 1] = row[3 * x + 2] = page[y * PAGE_W + x];
                }
            }
            SDL_UpdateTexture(texture, nullptr, pixels.data(), WIDTH * 3);
        }
        SDL_RenderClear(renderer);
        SDL_RenderTexture(renderer, texture, nullptr, nullptr);
        SDL_RenderPresent(renderer);
        SDL_Delay(10);
    }
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
#endif
