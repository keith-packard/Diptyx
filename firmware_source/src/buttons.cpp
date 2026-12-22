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
#include "bluetooth.h"

extern int64_t last_interaction_time;

static const char *TAG = "EPD_MAIN";

// Act on the presses the buttons have latched, by the device's state: the menus, the
// reader, or a note being written. The main loop calls it, and the host's simulator
// (tools/simulator) too, so a press there takes the firmware's own path. Returns whether a
// note being written took input, which counts as using the device.
// Where a key goes, taken by the main loop in its place among the presses (Device::latchQueued):
// an open note takes every key, and an open text box (the keyboard panel) its typing;
// otherwise the keys that stand for buttons press them. The joystick moves only up and down,
// so left and right are the page buttons, as remotes that send arrows expect. Returns true
// when the key latched a press.
bool dispatchKey(const Device::ButtonEvent &event)
{
    Device &device = Device::getInstance();
    // A character typed on the soft keyboard goes where a keyboard's typing would.
    if (event.text) {
#if BOARD_NOTES
        if (NoteEditor::instance().takeText(event.character)) return false;
#endif
        if (device.state == Device::State::Menu && device.menuHandler && device.menuHandler->typingText()) {
            device.menuHandler->textCharacter(event.character);
            last_interaction_time = esp_timer_get_time();
        }
        return false;
    }
    Bluetooth::KeyEvent key = {event.page, event.usage, event.modifiers, event.down};
#if BOARD_NOTES
    if (NoteEditor::instance().takeKey(key)) return false;
#endif
    if (device.state == Device::State::Menu && device.menuHandler && device.menuHandler->typingText()) {
        device.menuHandler->textKey(key);
        last_interaction_time = esp_timer_get_time();
        return false;
    }
    Bluetooth::Key button;
    if (!Bluetooth::keyFor(key, button)) return false;
    // The arrows and page keys hold their buttons down while they are, so they repeat as the
    // buttons do; Enter and Escape are single presses, as repeating them would open or leave
    // one thing after another.
    static gpio_num_t heldPin[16] = {GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC,
                                     GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC, GPIO_NUM_NC};
    int k = (int)button;
    if (!event.down) {
        if (heldPin[k] != GPIO_NUM_NC) device.holdButton(heldPin[k], false);
        heldPin[k] = GPIO_NUM_NC;
        return false;
    }
    gpio_num_t pin;
    if (button == Bluetooth::Key::PageUp || button == Bluetooth::Key::PageDown) {
        // In a book they turn pages; in menus and the chapter and bookmark lists they jump a
        // page, as a double press of up or down does.
        bool page = device.state == Device::State::Reading && device.reader && device.reader->state == Reader::State::Reading;
        if (page) button = button == Bluetooth::Key::PageUp ? Bluetooth::Key::PageLeft : Bluetooth::Key::PageRight;
        else {
            device.latchPress(button == Bluetooth::Key::PageUp ? ARROW_UP_BUTTON : ARROW_DOWN_BUTTON, true, event.number, event.time);
            return true;
        }
    }
    switch (button) {
    case Bluetooth::Key::PageLeft: case Bluetooth::Key::Left: pin = PAGE_LEFT_BUTTON; break;
    case Bluetooth::Key::PageRight: case Bluetooth::Key::Right: pin = PAGE_RIGHT_BUTTON; break;
    case Bluetooth::Key::Up: pin = ARROW_UP_BUTTON; break;
    case Bluetooth::Key::Down: pin = ARROW_DOWN_BUTTON; break;
    case Bluetooth::Key::Back:
        // Escape goes back: in the menus as the page button that goes back does, and from a
        // book to the menus.
        pin = device.backButton();
        break;
    default: pin = MIDDLE_BUTTON; break;
    }
    device.latchPress(pin, false, event.number, event.time);
    if (button != Bluetooth::Key::Middle && button != Bluetooth::Key::Back) {
        heldPin[k] = pin;
        device.holdButton(pin, true);
    }
    return true;
}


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
#if BOARD_NOTES
    if(state==Device::State::Notes)
    {
        static const gpio_num_t noteButtons[] = {PAGE_LEFT_BUTTON, MIDDLE_BUTTON, ARROW_UP_BUTTON, ARROW_DOWN_BUTTON, PAGE_RIGHT_BUTTON};
        for(gpio_num_t pin : noteButtons)
            if(buttonFires(pin)) NoteEditor::instance().button(pin);
        if(NoteEditor::instance().poll()) interacted = true;
        // The presses were the editor's, even one that closed it: the menus below must not
        // take them too (Close's Center chose the menu's selected item as well).
        return interacted;
    }
#endif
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
    // In a right-to-left interface the menus are mirrored, the in-book menu too, and so are
    // their page buttons, as phones mirror back and forward: the right one goes back, the left
    // one forward.
    bool mirrored = renderer && renderer->mirroring();
    if(buttonFires(PAGE_LEFT_BUTTON))
    {
        if(state==Device::State::Menu)
        {
            if(mirrored) menuHandler->rightPageAction();
            else menuHandler->leftPageAction();
        }
        else if(state==Device::State::Reading)
        {
            if(mirrored) reader->rightPageAction();
            else reader->leftPageAction();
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
        ESP_LOGD("MAIN", "Main loop button press");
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
            if(mirrored) reader->leftPageAction();
            else reader->rightPageAction();
        }
    }
    return interacted;
}
