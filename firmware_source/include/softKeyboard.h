#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "renderer.h"

// A keyboard drawn on the pages and typed with the device's controls, laid out as the
// iPhone's is: letters, then "123" for digits and common symbols, and "#+=" for the rest,
// all printable ASCII. The page buttons move left and right along a row, wrapping at its
// ends; up and down move between rows, to the key under the same place; the middle button
// presses the highlighted key. The bottom row holds the layout key, two keys named by
// whatever uses the keyboard (Cancel and Done for a text box), arrows, and the space bar.
//
// Keys are set in the menu font, sized from the menu text size, squares 2.5 em on a side and
// half an em apart, shrunk together when the room given is short. They rise from the bottom
// of the page; when a row of ten does not fit on the left page, they span both pages, each
// row split at the hinge where the iPhone keyboard's halves are. y grows up the page, as
// the renderer counts it.
class SoftKeyboard {
public:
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
    struct KeySize {
        int key, gap;
        int width(int tenths) const { return tenths * (key + gap) / 10 - gap; }
    };
    // What a press did: a character typed (with its text), or one of the other keys. Shift
    // and Layout change the keyboard and type nothing.
    struct Pressed {
        Kind kind;
        std::string text;
    };

    SoftKeyboard(Renderer *renderer, std::string cancel = "Cancel", std::string done = "Done");
    // Size the keys for at most room pixels of height, with their margins; returns the height
    // the keyboard takes, its ground's top.
    int fit(int room);
    int top() const { return groundTop; }
    // Whether the keys span both pages.
    bool spread() const;
    // Highlight the bottom row's last key, as a text box does when it starts with text.
    void selectLast();
    // Draw the ground, white under a rule, and the keys on the pages.
    void draw(unsigned char *leftPage, unsigned char *rightPage);
    void up();
    void down();
    void left();
    void right();
    Pressed press();

private:
    enum Layout { LETTERS, NUMBERS, SYMBOLS };
    enum Shift { LOWER, ONCE, LOCKED };
    // Where a key is drawn: on which page, and its box.
    struct Place {
        bool right;
        int x, y, width, height;
    };
    std::vector<Row> rows() const;
    std::vector<std::vector<Place>> places(const std::vector<Row> &keyRows) const;
    void move(int rowStep, int columnStep);

    Renderer *renderer;
    std::string cancelLabel, doneLabel;
    KeySize size = {0, 0};
    int keysTop = 0, groundTop = 0;
    Layout layout = LETTERS;
    Shift shift = LOWER;
    int row = 0, column = 0;
};
