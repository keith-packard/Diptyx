#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "renderer.h"

// A bar that rises from the bottom of the left page over what it showed, next to the
// buttons that drive it: a message, then a row of buttons drawn as the keyboard's keys.
// The page buttons move between them, and the middle button chooses one.
class ChoiceBar {
public:
    ChoiceBar(Renderer *renderer, unsigned char *leftPage, std::string message, std::vector<std::string> choices,
              int selected = 0);
    void show();
    void left();
    void right();
    int chosen() const { return selected; }

private:
    void draw();
    Renderer *renderer;
    unsigned char *leftPage;
    std::string message;
    std::vector<std::string> choices;
    int selected;
    std::vector<uint8_t> under; // the page as it was, under the bar
};
