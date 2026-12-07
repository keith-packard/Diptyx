#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "renderer.h"
#include "softKeyboard.h"

// A box for typing text with the device's controls, such as a Wi-Fi password: a panel that
// rises from the bottom of the page over what the page showed, holding the title, the
// prompt, the box with the text, and the soft keyboard (softKeyboard.h), whose Cancel and
// Done end it and whose arrows move the insertion point through the text. Everything is set
// in the menu font and sized from the menu text size.
class TextEntry {
public:
    enum class Outcome { Typing, Done, Cancelled };

    // initial is the text to start from, such as a saved password, to be edited.
    TextEntry(Renderer *renderer, unsigned char *leftPage, unsigned char *rightPage,
              std::string title, std::string prompt, std::string initial = "");
    // Draw the panel over the pages as they are, the first time.
    void show();
    Outcome up();
    Outcome down();
    Outcome left();
    Outcome right();
    Outcome press();
    // Typing from a keyboard: text inserted, the character before the insertion point erased,
    // and the insertion point moved.
    void type(const std::string &text);
    void erase();
    void moveInsertion(int step);
    const std::string &text() const { return typed; }
    // Redraw after a held button's repeats end.
    void cleanup();
    bool spread() const { return keyboard.spread(); }

private:
    // The layout, in pixels with y growing up: the top of the keyboard, the framed box above,
    // and the text box in it.
    struct Panel {
        std::vector<std::string> prompt;
        int top, dialogBottom, dialogTop, boxBottom, boxHeight;
    };
    Panel panel();
    void drawGround(const Panel &p);
    void drawText(const Panel &p);
    void redraw(bool text, bool keys);
    void updateText();
    void updateKeys();

    Renderer *renderer;
    unsigned char *leftPage, *rightPage;
    std::string title, prompt, typed;
    SoftKeyboard keyboard;
    size_t cursor = 0; // where typing inserts, in bytes of typed
    std::vector<uint8_t> leftUnder, rightUnder; // the pages as they were, under the panel
};
