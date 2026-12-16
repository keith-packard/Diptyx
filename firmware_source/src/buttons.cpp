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
#include "device.h"
#include "menuHandler.h"
#include "reader.h"
#include "renderer.h"
#include "noteEditor.h"
#include "esp_log.h"

static const char *TAG = "EPD_MAIN";

// Act on the presses the buttons have latched, by the device's state: the menus, the
// reader, or a note being written. The main loop calls it, and the host's simulator
// (tools/simulator) too, so a press there takes the firmware's own path. Returns whether a
// note being written took input, which counts as using the device.
gpio_num_t Device::backButton()
{
    if(state==Device::State::Reading) return MIDDLE_BUTTON;
    return state==Device::State::Menu && renderer && renderer->mirroring() ? PAGE_RIGHT_BUTTON : PAGE_LEFT_BUTTON;
}

bool Device::dispatchPresses()
{
    bool interacted = false;
    // A note being written takes the buttons, its keys, and its saves, unless the device
    // is asking about USB.
    if(state==Device::State::Notes)
    {
        static const gpio_num_t noteButtons[] = {PAGE_LEFT_BUTTON, MIDDLE_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, PAGE_RIGHT_BUTTON};
        for(gpio_num_t pin : noteButtons)
            if(buttonFires(pin)) NoteEditor::instance().button(pin);
        if(NoteEditor::instance().poll()) interacted = true;
    }
    // The notice that memory ran out takes no press but Close, above Page Left, which
    // shows the menu.
    if(memoryNoticeShown)
    {
        // Every button is asked, as the dispatch below asks each, so a press it leaves
        // unanswered is still taken, and owed "ready".
        bool close = buttonFires(PAGE_LEFT_BUTTON);
        for(gpio_num_t pin : {PAGE_RIGHT_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, ARROW_LEFT_BUTTON, ARROW_RIGHT_BUTTON, MIDDLE_BUTTON})
            buttonFires(pin);
        if(close)
        {
            memoryNoticeShown = false;
            ESP_LOGI(TAG, "memory: notice closed");
            menuHandler->drawMenu();
        }
        return interacted;
    }
    // In a right-to-left interface the menus are mirrored, and so are their page buttons, as
    // phones mirror back and forward: the right one goes back, the left one forward.
    bool mirrored = state==Device::State::Menu && renderer && renderer->mirroring();
    if(buttonFires(PAGE_LEFT_BUTTON))
    {
        if(state==Device::State::Menu)
        {
            if(mirrored) menuHandler->rightPageAction();
            else menuHandler->leftPageAction();
        }
        else if(state==Device::State::Reading)
        {
            reader->leftPageAction();
        }
    }
    if(buttonFires(MIDDLE_BUTTON))
    {
        if(usb_state==Device::usbState::FileTransfer)
        {

        }
        else if(state==Device::State::Menu)
        {
            menuHandler->middleButtonAction();
        }
        else if(state==Device::State::Reading)
        {
            reader->middleButtonAction();
        }
    }
    if(buttonFires(ARROW_UP_BUTTON))
    {
        if(state==Device::State::Menu)
        {
            menuHandler->upButtonAction();
        }
        else if(state==Device::State::Reading)
        {
            reader->upButtonAction();
        }
    }
    if(buttonFires(ARROW_DOWN_BUTTON))
    {   
        ESP_LOGI("MAIN", "Main loop button press");
        if(state==Device::State::Menu)
        {
            menuHandler->downButtonAction();
        }
        else if(state==Device::State::Reading)
        {
            reader->downButtonAction();
        }
    }
    if(buttonFires(PAGE_RIGHT_BUTTON))
    {
        if(state==Device::State::Menu)
        {
            if(mirrored) menuHandler->leftPageAction();
            else menuHandler->rightPageAction();
        }
        else if(state==Device::State::Reading)
        {
            reader->rightPageAction();
        }
    }
    return interacted;
}
