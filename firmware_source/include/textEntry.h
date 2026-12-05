#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "renderer.h"

// A keyboard for typing text with the device's controls, such as a Wi-Fi password, laid
// out as the iPhone's is: letters, then "123" for digits and common symbols, and "#+=" for
// the rest, all printable ASCII. The page buttons move left and right along a row, wrapping
// at its ends; up and down move between rows, to the key under the same place; the middle
// button types the highlighted key. The bottom row holds the layout key, Cancel, arrows
// that move the insertion point through the text, the space bar, and Done.
//
// Everything is set in the menu font and sized from the menu text size. The keyboard is a
// panel that rises from the bottom of the page over what the page showed: the title, the
// prompt, the box holding the text, and the keys, squares 2.5 em on a side, half an em
// apart. When a row of ten does not fit on the left page, the keys span both pages, each
// row split at the hinge where the iPhone keyboard's halves are.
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
    const std::string &text() const { return typed; }
    // Redraw after a held button's repeats end.
    void cleanup();

    enum class Kind { Character, Shift, Layout, Delete, Space, Back, Forward, Cancel, Done };
    struct Key {
        std::string label;
        Kind kind;
        int width;      // in hundredths of the row; a letter key is 10
        int layout;     // the layout a Layout key switches to
    };
    struct Row {
        int indent;     // hundredths of the row before the first key
        std::vector<Key> keys;
        int split;      // the number of keys on the left page when spread
    };

private:
    enum Layout { LETTERS, NUMBERS, SYMBOLS };
    enum Shift { LOWER, ONCE, LOCKED };
    std::vector<Row> rows() const;
    // Where a key is drawn: on which page, and its box, in pixels with y growing up.
    struct Place {
        bool right;
        int x, y, width, height;
    };
    std::vector<std::vector<Place>> places(const std::vector<Row> &keyRows) const;
public:
    bool spread() const;
    struct KeySize {
        int key, gap;
        int width(int tenths) const { return tenths * (key + gap) / 10 - gap; }
    };
private:
    // The layout, in pixels with y growing up: the top of the keys and of their ground, the
    // framed box above, and the text box in it.
    struct Panel {
        KeySize size;
        std::vector<std::string> prompt;
        int keysTop, top, dialogBottom, dialogTop, boxBottom, boxHeight;
    };
    Panel panel() const;
    void drawGround(const Panel &p);
    void drawText(const Panel &p);
    void drawKeys();
    void redraw(bool text, bool keys);
    void updateText();
    void updateKeys();
    Outcome move(int rowStep, int columnStep);

    Renderer *renderer;
    unsigned char *leftPage, *rightPage;
    std::string title, prompt, typed;
    Layout layout = LETTERS;
    Shift shift = LOWER;
    int row = 0, column = 0;
    size_t cursor = 0; // where typing inserts, in bytes of typed
    std::vector<uint8_t> leftUnder, rightUnder; // the pages as they were, under the panel
};
