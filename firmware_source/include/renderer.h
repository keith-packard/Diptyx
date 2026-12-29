#include <string_view>
#pragma once
#include "art.h"
#include "epd5in83b_V2.h"
#include "imageHandler.h"
#include "string"
#include <functional>
#include <set>
#include "fontHandler.h"
#include "textSetter.h"



extern "C" {

// Display resolution
//#define GLYPH_WIDTH 8
//#define GLYPH_HEIGHT 16

typedef unsigned int    UWORD;
typedef unsigned char   UBYTE;
typedef unsigned long   UDOUBLE;
}

int utf8ToCodePoints(const char* utf8, int* out, int maxOutLen);
std::vector<int> ISO8859_1ToCodePoints(const std::string& input);
void ISO8859_1ToCodePoints(std::string_view input, std::vector<int>& codepoints);
std::vector<int> utf8ToCodePoints(const std::string& utf8);
// These forms fill a vector the caller keeps, which then rarely needs allocating.
void utf8ToCodePoints(std::string_view utf8, std::vector<int>& codepoints);
// At most most code points of utf8, from its start: the bytes they took.
size_t utf8ToCodePoints(std::string_view utf8, std::vector<int>& codepoints, size_t most);
// Decode a text node's entities. Runs of white space collapse to one space, unless
// keepSpaces (white-space: pre) keeps spaces and tabs, and keepNewlines keeps line breaks
// as '\n'. A no-break space stays U+00A0, which is set as a space without a line break.
std::vector<int> decodeHtmlEntities(const std::vector<int>& input, bool keepSpaces = false, bool keepNewlines = false);
void decodeHtmlEntities(const std::vector<int>& input, std::vector<int>& output, bool keepSpaces = false, bool keepNewlines = false);


struct Engraving;

class Renderer {
public:
    void init(void);
    void renderChecker(void);
    void drawScreen(bool screenID);
    void drawClearScreen(bool screenID);
    void drawRectangle(int startx, int starty, int lengthx, int lengthy, bool ink);
    // The menus in a right-to-left interface language are mirrored: each item's place on its
    // page (text at the right, marks and values at the left), and which page a spread begins
    // on (MenuElement::renderElement). The text itself is drawn as it reads. Only the menus'
    // drawing mirrors (the interface functions below, and drawUiRectangle), never a book's.
    bool mirroring() const;
    int unmirrored = 0; // drawing that is not mirrored (the status line), while above 0
    // Where a box x to x + width goes on the page, mirrored or not.
    int mirrorX(int x, int width) const { return mirroring() ? EPD_HEIGHT - x - width : x; }
    void drawUiRectangle(int startx, int starty, int lengthx, int lengthy, bool ink) { drawRectangle(mirrorX(startx, lengthx), starty, lengthx, lengthy, ink); }
    void drawPaddedBox(int startx, int starty, int lengthx, int lengthy, int padding, bool value);
    void drawPixel(int x, int y, bool ink);
    // A pixel at a level of ink: 0 white, 1 light gray, 2 dark gray, 3 black (frame.h).
    void drawLevel(int x, int y, int level);
    long imagePixels = 0; // picture pixels drawn, counted per spread by the parsers
    int levelAt(int x, int y) const;
    // Move the page's rows from to to (rows counted down from the page's top, as the layout
    // counts them) down by rows, clearing the rows they leave: room for a float at the top of
    // a page already set (ContentParser::parseBlockFloat).
    void moveRowsDown(int from, int to, int rows);
    // Copy what is drawn in a rectangle of another framebuffer (page coordinates: x, and rows
    // down from the top) to one at (x, y) of this one.
    void copyRect(const unsigned char *source, int sourceX, int sourceY, int width, int height, int x, int y);
    // A glyph's pixel at a level of ink over what is there: ink (color) darkens it to the
    // level, white text on black lightens it to the level's inverse.
    void inkLevel(int x, int y, int level, bool color);
    // Draw a notice's picture (engravings.h): a page of a vignette, or the logo.
    void drawBitmap(const Engraving *engraving);
    // Draw a picture with its top left corner at x, top (y grows up the page).
    void drawBitmap(const Engraving *engraving, int x, int top);
    // Draw an inset engraving (INSET_WIDTH by INSET_HEIGHT) centered on the page.
    void drawInset(const Engraving *engraving);
    // Returns the width in pixels of interface text drawn with drawString.
    int textWidth(const std::string &utf8String, bool bold = false, int size = 1);
    // Interface text, set as books set theirs (TextSetter) from a style: the menus' (uiStyle,
    // the menu font) or, over a book, its font's (bookTextStyle), in the interface's
    // language. setText makes a line's characters, shaped; drawTextLine draws them in the
    // bidirectional algorithm's order and returns where it ended.
    FontHandler::TextStyle uiStyle(int pixels, bool bold);
    FontHandler::TextStyle bookTextStyle(bool bold);
    // The menus' titles: Didymus Bold (FontHandler::TITLE_FAMILY), its missing
    // characters from the interface's fonts, as any text's.
    FontHandler::TextStyle titleStyle(int pixels);
    TextContext interfaceContext(const FontHandler::TextStyle &style);
    void setText(const std::vector<int> &codes, const FontHandler::TextStyle &style, std::vector<TextCharacter> &chars);
    int textLineWidth(const std::vector<TextCharacter> &chars);
    // The paragraph's direction is found from the text (rules P2 and P3), else is direction
    // (0 left to right, 1 right to left).
    int drawTextLine(int x, int baseline, const std::vector<int> &codes, const std::vector<TextCharacter> &chars, bool color = true, int direction = 0);
    int textWidthIn(const std::string &utf8, const FontHandler::TextStyle &style);
    int drawTextIn(int x, int baseline, const std::string &utf8, const FontHandler::TextStyle &style, bool color = true);
    // Fit text to a width: shortened with an ellipsis, cut where a letter keeps its marks; or
    // broken into lines where a book's lines may break (spaces, East Asian text, and as a last
    // resort the clusters of scripts without spaces).
    std::string fitText(const std::string &utf8, const FontHandler::TextStyle &style, int width);
    std::vector<std::string> wrapText(const std::string &utf8, const FontHandler::TextStyle &style, int width);
    // Text put into a label of the interface (a title, a name), set apart as an isolate (FSI
    // and PDI), so it keeps its own direction and the label its order: "Arabic title –
    // Tamil title" reads left to right, each title in its own direction.
    static std::string isolated(const std::string &text) { return "\u2068" + text + "\u2069"; }
    // Measure and draw interface text at a pixel size, placed by its baseline (y grows up
    // the page).
    int uiTextWidth(const std::string &utf8String, bool bold, int pixels);
    int drawUiCharacter(int x, int baseline, int codepoint, int pixels, bool bold, bool color = true);
    void drawUiText(int x, int baseline, const std::string &utf8String, int pixels, bool bold, bool color = true);
    // Text in a face of its own, in gray: its width, and drawing it. Both return -1, drawing
    // nothing, when the face lacks one of its characters.
    int faceTextWidth(OutlineFont &face, const std::string &utf8String);
    int drawFaceText(OutlineFont &face, int x, int baseline, const std::string &utf8String, bool color = true);
    // This draws a name picture (FontHandler::namePicture) with its pen at x on baseline.
    void drawNamePicture(const FontHandler::NamePicture &picture, int x, int baseline, bool color = true);
    // Returns the menu text size in pixels per em, which interface text outside books uses.
    int uiPixels();
    // Returns the book font's size, which interface text drawn over a book uses.
    int bookPixels();
    // Book text (the interface over a book) at this size in pixels rather than the book's,
    // when above 0: the in-book bar's words set a little smaller to fit.
    int bookTextSize = 0;
    // Interface text drawn over a book (the in-book menu, the status line) is set in the
    // book font, with characters it lacks from the interface fonts at its size. In safe
    // boot, with Unifont as the book font, it is all interface font.
    bool bookTextInBookFont();
    void bookTextMetrics(int &ascender, int &descender, int &lineHeight);
    int bookTextWidth(const std::string &utf8String, bool bold);
    void drawBookText(int x, int baseline, const std::string &utf8String, bool bold, bool color = true);
    std::string fitBookText(std::string text, bool bold, int width);
    // Fit text to a width, either shortened with an ellipsis or broken into lines at spaces.
    std::string fitUiText(std::string text, bool bold, int pixels, int width);
    std::vector<std::string> wrapUiText(const std::string &text, bool bold, int pixels, int width);
    // Returns the height in pixels of the status line at the bottom of book pages (page
    // number, battery). It is set in the book font's size, like everything over the book.
    int statusHeight();
    int menuStatusHeight();
    // Draw a message centered in a white band across the bottom of the page; returns the
    // band's width and height.
    void drawStandbyBand(const std::string &message, int &width, int &height);
    // The power button's center, on the bottom edge under the right page, in pixels from the
    // right page's left edge: the keys standby and power-off draw are centered over it.
    // Measured from diptyx.dev's top view photo with the screen corners "capture --photo"
    // fits: the button at x 1046 of the panel's bottom edge, which runs from 901.8 to 1419.4
    // for the page's 480 pixels.
    static const int POWER_BUTTON_X = 134;
    int drawCharacter(int x, int y, int UTF8Index, bool bold=false,bool italics=false,int size=1,bool color = true, bool uniFont = true);
    // Draw an outline font's glyph with its origin at x and baseline, overstruck for a
    // synthesized bold and slanted for a synthesized italic, its pixels scale wide.
    void drawOutlineGlyph(int x, int baseline, const OutlineFont::Glyph &glyph, bool overstrike, bool slanted, int scale,
                          bool color);
    // Draw a character of book text in a style with its baseline at y; returns its advance.
    int drawTextCharacter(int x, int baseline, int index, const FontHandler::TextStyle &style, bool color = true);
    // Draw shaped glyphs (OutlineFont::shape) in a style's face from x, left to right, with
    // their baseline at y; returns their width, as shapedWidth gives it.
    int drawShapedGlyphs(int x, int baseline, const std::vector<OutlineFont::Shaped> &glyphs,
                         const FontHandler::TextStyle &style, bool color = true);
    // The width of shaped glyphs in a style: their advances' sum, rounded, and a pixel more
    // for a bold the face synthesizes.
    int shapedWidth(const std::vector<OutlineFont::Shaped> &glyphs, const FontHandler::TextStyle &style);
    void drawText(int x, int y, int* text, int text_length, int size, bool* boldMask=nullptr,bool* italicsMask=nullptr);
    void drawText(int x, int y, int* text, int text_length, int size, bool* boldMask=nullptr,bool* italicsMask=nullptr,bool color=true);
    void drawText(int x, int y, int* text, int text_length, int size, bool bold,bool italics);
    void drawString(int x, int y, std::string utf8String, int size, bool bold,bool italics,bool color = true);
    void drawString(int x, int y, std::vector<int> intArray,int size, std::vector<int> boldMask,std::vector<int> italicsMask,bool color = true, bool uniFont = true);
    // The page number and the total, or the percentage read; each part resting on estimated
    // chapter page counts is set in italics.
    void drawPageOverlay(unsigned char* framebuffer,int currentPage,int totalPages,bool pageEstimated=false,bool totalEstimated=false);
    void drawVoltage(unsigned char* framebuffer,float voltage);
    // Over a book page (or the sample page in Book settings), the battery is labeled in the
    // book font; otherwise, in the interface font at the menu text size.
    void drawBattery(unsigned char* framebuffer,int level,bool overBook = true);
    void drawImage(Image& image, int x, int y);
    void drawImageUnguarded(Image& image, int x, int y);
    // A picture drawn in rows as it is decoded (Image::drawInBands), in drawImage's
    // coordinates: beginPicture marks its width by height area as a picture's, then each row
    // y of dithered levels (255, 170, 85, 0) is set, or an area filled with one level.
    void beginPicture(int x, int y, int width, int height);
    void drawPictureRow(int x, int y, int row, const uint8_t *levels, int width);
    void fillPicture(int x, int y, int width, int height, uint8_t level);
    // Draw a bookmarked page's dog-ear (value true; false does nothing, as a removed mark
    // is cleared by drawing the page again).
    void drawBookMark(unsigned char* framebuffer,bool value);
    // The dog-ear into the current frame, at its threshold (DisplayList replays it).
    void drawDogEar();
    // One of the logo's pictures (art.h), its top left corner at x and top (a row's y, which
    // counts up from the page's bottom); paintPicture draws it without recording it.
    void drawPicture(Art::Picture picture, int x, int top);
    void paintPicture(Art::Picture picture, int x, int top);
    // Pictures made as the firmware runs, in the art's form (art.h: the width and height,
    // then runs of 2-bit ink), held in a few slots numbered after the art's own, which
    // drawPicture draws, and the display list draws again, as any of the art: the menus'
    // titles (menuTitle.h). A slot is taken over by the next picture held after the one
    // after it, so a page may show the last two held.
    static const int HELD_PICTURES = 2;
    Art::Picture holdPicture(std::vector<uint8_t> runs);
    // What the renderer keeps for the pages shown let go, as a mode ends (Memory::enterMode):
    // the pictures held and the pages marked full-bleed. The display list, which names them,
    // is cleared before (FontHandler::closeForMode).
    void endMode();
    int pictureWidth(Art::Picture picture);
    int pictureHeight(Art::Picture picture);
    // What draw draws, each pixel's ink at its darkest, kept in a rectangle (page coordinates,
    // its top a row's y, counting up from the page's bottom) rather than drawn into a frame or
    // recorded, and returned in the art's form: text set once, to be drawn as a picture after.
    // draw is called once for each band of the rectangle's rows, a few at a time, so it must
    // draw the same each time.
    std::vector<uint8_t> capture(int x, int top, int width, int height, const std::function<void()> &draw);
    void drawProgressBar(int y, int percent); // across the page, sized for the menu text
    // Returns the progress bar's left edge and width. Its partial updates are limited to
    // them, so they send nothing else in its rows.
    void progressBarSpan(int &x, int &width);
    // Pages filled by a full-panel image (a cover), on which the page number and battery
    // are omitted.
    std::set<const unsigned char *, std::less<const unsigned char *>, Memory::Mode<const unsigned char *>> fullBleed;
    void clearScreenBuffer(void);
    void clearScreenBuffer(unsigned char* framebuffer);
    void drawScreenPartial(bool screenID,int partialMinX,int partialMinY,int partialMaxX,int partialMaxY);
    void deepSleep(void);
    unsigned char* framebuffer;
    // On a board of one plane, the level of ink a pixel needs to be inked in the frame: 1 as
    // drawn, 2 or 3 while the display list draws the panel's other planes (displayList.h).
    int threshold = 1;
    Epd epd;
    FontHandler fontHandler;
    // Characters set, measured, and drawn as books and the interface both set them.
    TextSetter text{this};
private:
    gpio_num_t ankerpin;
};