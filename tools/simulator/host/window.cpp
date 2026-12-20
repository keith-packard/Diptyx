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
// keyboard for the buttons:
//   Left, Right: the page buttons       Up, Down: the joystick      Enter, Space: Center
//   Page Up, Page Down: a chapter in a book, a page of a menu or list
//   Escape, Backspace: back, from a book to its menu or up a level
//   F12: a picture of the pages, duodecimo-N.png in the current folder
// While a note or a text box is open, the keyboard types into it, as a Bluetooth keyboard
// does, in the computer's layout; Ctrl+V pastes the computer's clipboard, and what a note
// cuts or copies goes onto it.
#ifdef HAVE_SDL3
#include "sim.h"
#include "board.h"
#include "bluetooth.h"
#include "device.h"

#include <SDL3/SDL.h>
#include <cstdio>
#include <string>
#include <vector>

void simCommand(const std::string &command);
void simPass();
bool simQuitting();

// The board's pages (board.h), upright, side by side.
static const int BORDER = 24, PAGE_W = EPD_HEIGHT, PAGE_H = EPD_WIDTH;
static const int WIDTH = BOARD_PAGES * PAGE_W + (BOARD_PAGES + 1) * BORDER, HEIGHT = PAGE_H + 2 * BORDER;

// A key's command (host/sim.cpp's run), as a Bluetooth keyboard's keys press the buttons.
static const char *commandFor(SDL_Keycode key)
{
    switch (key) {
    case SDLK_LEFT: return "press pageleft";
    case SDLK_RIGHT: return "press pageright";
    case SDLK_UP: return "press up";
    case SDLK_DOWN: return "press down";
    case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: return "press middle";
    case SDLK_PAGEDOWN: return "jump forward";
    case SDLK_PAGEUP: return "jump back";
    case SDLK_ESCAPE: case SDLK_BACKSPACE: return "back";
    default: return nullptr;
    }
}

// SDL's modifier keys as a keyboard's report gives them: left Ctrl, Shift, Alt, and GUI in the
// low bits, the right ones above.
static uint8_t hidModifiers(SDL_Keymod mod)
{
    uint8_t m = 0;
    if (mod & SDL_KMOD_LCTRL) m |= 0x01;
    if (mod & SDL_KMOD_LSHIFT) m |= 0x02;
    if (mod & SDL_KMOD_LALT) m |= 0x04;
    if (mod & SDL_KMOD_LGUI) m |= 0x08;
    if (mod & SDL_KMOD_RCTRL) m |= 0x10;
    if (mod & SDL_KMOD_RSHIFT) m |= 0x20;
    if (mod & SDL_KMOD_RALT) m |= 0x40;
    if (mod & SDL_KMOD_RGUI) m |= 0x80;
    return m;
}

// Each code point of UTF-8 text.
static std::vector<uint32_t> codePoints(const char *text)
{
    std::vector<uint32_t> out;
    for (const unsigned char *p = (const unsigned char *)text; *p;) {
        uint32_t c = *p++;
        int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if (more) c &= 0x3F >> more;
        while (more-- > 0 && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F);
        out.push_back(c);
    }
    return out;
}

// A key typing into a note or text box. Keys that make characters come as text input, in the
// computer's layout; the rest (Enter, Backspace, arrows, and keys with Ctrl, Alt, or GUI) go
// as a keyboard's, by their USB usage, which SDL's scancodes are.
static void typeKey(const SDL_KeyboardEvent &key)
{
    bool command = key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI);
    bool character = !(key.key & SDLK_SCANCODE_MASK) && key.key >= 0x20 && key.key != SDLK_DELETE;
    if (character && !command) return;
    if (command && (key.mod & SDL_KMOD_CTRL) && key.key == SDLK_V) {
        // Paste: the computer's clipboard, typed (host/sim.cpp's paste).
        if (!key.down) return;
        if (char *text = SDL_GetClipboardText()) {
            if (*text) simCommand(std::string("paste ") + text);
            SDL_free(text);
        }
        return;
    }
    Bluetooth::deliver({7, (uint16_t)key.scancode, hidModifiers(key.mod), key.down});
}

int windowLoop(double scale)
{
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    // Titled with the board simulated.
    SDL_Window *window = SDL_CreateWindow("Duodecimo (" BOARD_NAME ")", (int)(WIDTH * scale), (int)(HEIGHT * scale),
                                          SDL_WINDOW_RESIZABLE);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    SDL_Texture *texture = renderer ? SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGB24, SDL_TEXTUREACCESS_STREAMING, WIDTH, HEIGHT) : nullptr;
    if (!texture) {
        fprintf(stderr, "SDL: %s\n", SDL_GetError());
        return 1;
    }
    // Shown in front, and not minimized however the program was started.
    if (SDL_GetWindowFlags(window) & SDL_WINDOW_MINIMIZED) SDL_RestoreWindow(window);
    SDL_RaiseWindow(window);
    // Typing comes as text input, in the computer's keyboard layout.
    SDL_StartTextInput(window);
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
            else if (event.type == SDL_EVENT_TEXT_INPUT && Sim::typing()) {
                for (uint32_t c : codePoints(event.text.text)) Device::getInstance().queueText(c);
            } else if ((event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) && Sim::typing() &&
                       event.key.key != SDLK_F12) {
                typeKey(event.key);
            } else if (event.type == SDL_EVENT_KEY_DOWN) {
                if (event.key.key == SDLK_F12) {
                    std::string name = "duodecimo-" + std::to_string(++shots) + ".png";
                    simCommand("shot " + name);
                } else if (const char *command = commandFor(event.key.key)) {
                    simCommand(command);
                }
            }
        }
        simPass();
        std::string copied = Sim::takeCopied();
        if (!copied.empty()) SDL_SetClipboardText(copied.c_str());
        if (Sim::updates() != drawn) {
            drawn = Sim::updates();
            for (int side = 0; side < BOARD_PAGES; side++) {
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
