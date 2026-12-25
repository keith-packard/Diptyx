#pragma once
#include <array>
#include <string>
#include <list>
#include <vector>
#include <string.h>
#include "htmlParser.h"
#include <Epub.h>
#include <dirent.h>
#include "esp_log.h"
#include "renderer.h"
#include <map>
#include <memory>
#include <functional>
#include "bookHandler.h"
#include "engravings.h"
#include "translation.h"
#include "label.h"

// Menu layout at the menu text size, in pixels.
struct MenuMetrics {
    int pixels;       // text size, per em
    int ascent, descent, line; // descent is positive, below the baseline
    int pad;          // above and below each item's text
    int titlePixels, titleAscent, titleDescent, titleHeight; // the title's size also sets ↩'s
    int statusTop;    // the status line's band above the title (Renderer::menuStatusHeight)
};
MenuMetrics menuMetrics(Renderer *renderer);

enum class UIElementType {
    Menu,
    Value,
    Book,
    Folder,
    Action,
    DropdownSub,
    HorizontalAction,
    HorizontalMenu,
    Unknown
};

class UIElement : public std::enable_shared_from_this<UIElement> {
public:
    // UIElement(Renderer* renderer,std::string name = "", std::string desc = "")
    //     : renderer(renderer), elementName(std::move(name)), elementDescription(std::move(desc)) {}

    UIElement(Renderer* renderer,Label name = "", Label desc = "",Label extraDesc="")
: renderer(renderer), elementName(std::move(name)), elementDescription(std::move(desc)), elementExtraDescription(std::move(extraDesc)) {}

    void setParent(std::shared_ptr<UIElement> p) { parent = p; }
    std::shared_ptr<UIElement> getParent() const { return parent.lock(); }

    Renderer *renderer;

    //virtual void enterElement() = 0;

    //virtual void renderElement() = 0;
    virtual UIElementType getType() const = 0;
    virtual int getElementHeight() const;
    virtual int textLines() const; // the name, then each description
    virtual bool isEntry() const { return true; } // part of the list's content, for its guide words
    // Choosing it leads somewhere (a menu, a book, the keyboard), marked ❭; an item that
    // acts at once, or shows a value, is not.
    virtual bool leads() const { return false; }
    void renderElement();
    virtual void renderIcon(int y,bool Highlight);

    // In English, as written (N_), which the console and settings go by; drawn translated.
    Label elementName;
    Label elementDescription;
    Label elementExtraDescription;
    // Whether its name is interface text to translate, or data (a book's title, a folder's
    // or font's name) shown as it is.
    virtual bool translated() const { return true; }
    std::string shownName() const { return translated() ? Translation::text(elementName.c_str()) : elementName.c_str(); }
    std::string shownDescription() const { return Translation::text(elementDescription.c_str()); }
    std::string shownExtra() const { return Translation::text(elementExtraDescription.c_str()); }
    bool onRight = false; // last drawn on the right page, in a menu spread across both

protected:
    void drawLines(int y, bool highlight, const std::vector<std::string> &lines, int reserve);
    void drawOpenMark(int y, bool highlight);
    std::weak_ptr<UIElement> parent; // weak to avoid cyclic ownership
};

class UIHorizontalElement : public std::enable_shared_from_this<UIHorizontalElement> {
public:
    // UIElement(Renderer* renderer,std::string name = "", std::string desc = "")
    //     : renderer(renderer), elementName(std::move(name)), elementDescription(std::move(desc)) {}

    UIHorizontalElement(Renderer* renderer,std::string name = "")
: renderer(renderer), elementName(std::move(name)) {}

    void setParent(std::shared_ptr<UIElement> p) { parent = p; }
    std::shared_ptr<UIElement> getParent() const { return parent.lock(); }

    Renderer *renderer;

    //virtual void enterElement() = 0;

    //virtual void renderElement() = 0;
    virtual UIElementType getType() const = 0;
    virtual void renderIcon(int y, int centerX, bool Highlight);
    virtual int getElementWidth() const { return 0; }
    std::string elementName; // English, as written (N_); drawn translated
    std::string shownName() const { return Translation::text(elementName); }

protected:
    std::weak_ptr<UIElement> parent; // weak to avoid cyclic ownership
};


class MenuElement : public UIElement {

    public:
    using UIElement::UIElement;
    void addChild(std::shared_ptr<UIElement> child) {
        child->setParent(shared_from_this());
        children.push_back(child);
    }

    void renderElement(unsigned char *rightPage = nullptr);
    void renderIcon(int y,bool Highlight) override;
    int textLines() const override;
    // The spreads the menu's items take, laid out as renderElement lays them.
    int spreadsNeeded();
    int columnEnd(int first, const MenuMetrics &m);
    // A line under the title at the text size, or none: a letter range's first and last
    // entries ("Allan – Christie"), too long for the title's size. It makes the title band a
    // line taller on both pages.
    std::string subtitle;
    // Its heading, interface text marked to translate (N_), lowercase in English as the logo
    // is; drawn as its translation gives it. Without one, its name is its heading, as for a
    // menu named for what it holds (an author, a folder, a catalog).
    const char *title = nullptr;
    std::string shownTitle() const { return title ? Translation::text(title) : shownName(); }
    int titleBand(const MenuMetrics &m) const;
    UIElementType getType() const override { return UIElementType::Menu; }
    bool leads() const override { return true; }

    std::vector<std::shared_ptr<UIElement>> children;
    // As the menu is entered from its parent, and as it is left back to it: a menu made on
    // demand (the X3's library, from the catalog) makes its items, and gives them up.
    virtual void entering() {}
    virtual void left() {}
    int selectedChildIndex = 0;
    bool firstElementOnPage = false;
    bool lastElementOnPage = false;
    int stepFrom = -1;  // the item a step of up or down started from, for a double press
    void nextPage();
    void prevPage();
    // Page Down and Page Up: the next page's first item, or the previous page's, from wherever
    // the selection is (a double press's first press has already moved one).
    void pageDown();
    void pageUp();
    int pageStart = -1; // the first item on the page last drawn
    int pageEnd = -1;   // and the one after its last
    std::vector<int> pageStarts; // the first item of each page or spread, up to the one last drawn
    const Engraving *inset = ENGRAVING_MENU_INSET; // the engraving on an otherwise empty right page
    bool rules = true; // a rule between items; the font picker's names stand without them
    // A move of the selection within the page last drawn redraws only the rows it changes, the
    // item left and the item selected, over the pages as renderElement left them; false when
    // the whole menu must be drawn again (another page, an item changed, an open dropdown or
    // picker drawn over others).
    bool renderSelection(unsigned char *leftPage, unsigned char *rightPage);
    private:
    // Where renderElement drew each item of the page, from pageStart, and which it selected.
    struct Row { const UIElement *item; int y; unsigned char *page; };
    std::vector<Row> rows;
    int drawnSelection = -1;

};

class HorizontalMenuElement : public UIElement {

    public:
    using UIElement::UIElement;
    void addChild(std::shared_ptr<UIHorizontalElement> child) {
        child->setParent(shared_from_this());
        children.push_back(child);
    }

    //void renderElement();
    void renderIcon(int y, bool Highlight) override;
    UIElementType getType() const override { return UIElementType::HorizontalMenu; }
    int getElementHeight() const override;
    bool isEntry() const override { return false; } // a control, such as the library's sorting

    std::vector<std::shared_ptr<UIHorizontalElement>> children;
    int selectedChildIndex = 0;
    private:

};

class ValueElement : public UIElement {

    public:
    ValueElement(Renderer* renderer,Label name, Label desc, std::vector<int> vals,std::vector<Label> valDescriptions, int *valueAdress)
        : UIElement(renderer,std::move(name), std::move(desc)), values(std::move(vals)),valueDescriptions(std::move(valDescriptions)),valueAdress(valueAdress) {}
    // Choices made as the firmware runs (font names, sizes), each copied.
    ValueElement(Renderer* renderer,Label name, Label desc, std::vector<int> vals,const std::vector<std::string> &valDescriptions, int *valueAdress)
        : ValueElement(renderer, std::move(name), std::move(desc), std::move(vals), std::vector<Label>(valDescriptions.begin(), valDescriptions.end()), valueAdress) {}
    UIElementType getType() const override { return UIElementType::Value; }

    bool selected = false;
    // An on/off setting, its choices Off and On, which Center flips in place rather than
    // opening the choices. (A setting of two other choices, such as Internal and SD, opens
    // them: changing it may do more than it seems.)
    bool toggles() const { return valueDescriptions.size() == 2 && valueDescriptions[0] == "Off" && valueDescriptions[1] == "On"; }
    void renderIcon(int y,bool Highlight) override;
    void writeValue();
    void ReadValue();
    int selectedValueIndex = 0;
    std::vector<int> values;
    std::vector<Label> valueDescriptions;
    int *valueAdress;
    bool infinitescrolling = false;
    // When selected, a picker shows a list of values over the menu, moved through with up
    // and down, rather than stepping through them in place with left and right.
    bool picker = false;
    void renderPicker();
    std::string shownValue(int i) const { return Translation::text(valueDescriptions[i].c_str()); }
    int textLines() const override;
    int pickerX = 0, pickerY = 0, pickerWidth = 0, pickerHeight = 0; // the list's area, for partial updates
    int valueWidth() const; // pixels: the widest value, as drawn while selected
    int drawValueXPos = 0;
    int drawValueYPos = 0; //these are determined dynamically, but we need these for drawing the values with partial updates..
    int drawValueHeight = 0;

    private:

};

class BookElement : public UIElement {

public:
    bool translated() const override { return false; }
    BookElement(Renderer* renderer, Book* book)
        : UIElement(
            renderer,
            book ? Label(book->title) : Label(),
            book ? Label(std::to_string(book->currentPage + 1) + "/" +
                (book->totalPageCount > 0
                    ? std::to_string(book->totalPageCount) : "?")) : Label(),
            book && book->favorite ? Label("❤") : Label()
        ),
        book(book) {}

    Book* book;
    UIElementType getType() const override { return UIElementType::Book; }
    bool leads() const override { return book != nullptr; }
    void renderIcon(int y, bool Highlight) override;
    int textLines() const override { return 2; } // the title, then the progress
};

class RecentBookElement : public BookElement {

public:
    RecentBookElement(Renderer* renderer)
        : BookElement(renderer, nullptr) {}

    void renderIcon(int y, bool Highlight) override;
    int textLines() const override { return 3; } // "Recently opened", the title, the progress
};

// Returns the books in title order, ignoring case. Each sorts by the title the book gives
// for sorting, or else by its title without a leading "The", "A", or "An".
std::vector<Book*> sortedByTitle(std::vector<Book*> books);
// The title a book sorts by: the book's own sort title, else its title without a leading
// article.
const char *sortTitle(const Book *book);
// A name as it sorts, without a leading "The", "A", or "An".
const char *withoutArticle(const char *name);
// The books of an author or a folder in the order chosen (BookOrder).
std::vector<Book*> sortedBooks(std::vector<Book*> books, BookOrder order);

// A run of a sorted list, [first, end), and its label: the shortest prefixes of its first and
// last keys that tell them from the keys either side ("A–C", "Sa–Sm", "D").
struct LetterRange {
    int first = 0, end = 0;
    std::string label;
};
// Cuts a list sorted by keys into at most groups runs of about equal size, each cut where the
// keys' first letters change if one is near, else their first two, then three.
std::vector<LetterRange> letterRanges(const std::vector<std::string> &keys, int groups);
// The same, from each key's first three letters, folded (letterPrefix), 0 past its end: all
// the cutting looks at, so a long list's keys need not be kept whole, only 12 bytes each.
using LetterPrefix = std::array<char32_t, 3>;
std::vector<LetterRange> letterRanges(const std::vector<LetterPrefix> &prefixes, int groups);
LetterPrefix letterPrefix(const std::string &key);
// A key's first three letters as a range's label shows them ("Wod"), for ranges cut evenly.
std::string prefixLabelOf(const std::string &key);

// A range of the library's list when it is too long for one spread, named by its letters,
// which are data, not looked up.
class LetterGroupElement : public MenuElement {
public:
    using MenuElement::MenuElement;
    bool translated() const override { return false; }
};

// A menu of the X3's library, read from the catalog: its items made by fill as it is
// entered, and given up as it is left, so only the levels open hold any. Named as the
// library names it (an author, a letter range), untranslated.
class CatalogMenuElement : public MenuElement {
public:
    CatalogMenuElement(Renderer *renderer, const std::string &name, const std::string &description,
                       std::function<void(MenuElement &)> fill)
        : MenuElement(renderer, name, description), fill(std::move(fill)) {}
    bool translated() const override { return false; }
    void entering() override
    {
        left();
        fill(*this);
    }
    void left() override
    {
        std::vector<std::shared_ptr<UIElement>>().swap(children);
        selectedChildIndex = 0;
        pageStart = pageEnd = -1;
        pageStarts.clear();
    }

private:
    std::function<void(MenuElement &)> fill;
};

class FolderElement : public MenuElement {
public:
    // A folder is named by its books' author or folder, as they are, except the names the
    // reader gives: books at the card's top, and those naming no author.
    bool translated() const override { return elementName == "Root" || elementName == "unknown author"; }
    FolderElement(Renderer* renderer, Folder* folder)
    : MenuElement(renderer,
                  folder ? folder->name : "Favorites",
                  Translation::format(_("Books: %s"), {std::to_string(folder ? folder->bookList.size() : 0)})),
      folder(folder)
    {
        inset = ENGRAVING_LIBRARY_INSET;
    }

    // The folder's books, made once: the folder given is the library's sorted copy, which is
    // gone once the library menu is made, so it is let go of here.
    void initChildren() {
        if (!folder) return;
        children.clear();
        for (Book* book : sortedByTitle(folder->bookList)) {
            auto bookElement = std::make_shared<BookElement>(renderer, book);
            addChild(bookElement);
        }
        folder = nullptr;
    }

    UIElementType getType() const override { return UIElementType::Folder; }
    Folder* folder;
};

class FavoritesFolderElement : public FolderElement {
public:
    bool translated() const override { return true; }
    FavoritesFolderElement(Renderer* renderer)
        : FolderElement(renderer, nullptr)
    {}

    void initChildren();
    bool isEntry() const override { return false; } // kept first, whatever the order
};


class ActionElement : public UIElement {

public:
    using ActionCallback = std::function<void()>;

    ActionElement(Renderer* renderer,
                  Label name,
                  Label desc,
                  ActionCallback callback,
                  Label extraDesc = "")
        : UIElement(renderer,
                    std::move(name),
                    std::move(desc),
                    std::move(extraDesc)),
          action(std::move(callback))
    {}

    UIElementType getType() const override {
        return UIElementType::Action;
    }
    bool leads() const override { return leadsTo && action; }
    bool leadsTo = false; // choosing it leads somewhere (MenuHandler's leading)
    void setAction(ActionCallback callback) { action = std::move(callback); }


    void trigger() {
        ESP_LOGI("UIElements", "Action called");
        if (action) {
            action();
        }
    }

private:
    ActionCallback action;
};

// A family in the font picker, its name set in its own regular face, as tall in capitals as
// the menu's text, so faces are chosen by their look; in the menu font when the face cannot
// set its name. The first of a group carries the group's heading above it, not selectable.
class FontEntryElement : public ActionElement {
public:
    bool translated() const override { return false; }
    FontEntryElement(Renderer *renderer, int family, std::string name, std::string heading, ActionCallback choose)
        : ActionElement(renderer, std::move(name), "", std::move(choose)), family(family), heading(std::move(heading)) {}
    int family;
    std::string heading;
    int textLines() const override { return 1; }
    int getElementHeight() const override; // a row for the name, and one for the heading above it
    void renderIcon(int y, bool highlight) override;
};

class DropdownElement : public UIHorizontalElement {

    public:
    using ActionCallback = std::function<void()>;
    DropdownElement(Renderer* renderer,std::string name, std::vector<int> vals,std::vector<std::string> valDescriptions, int *valueAdress,ActionCallback callback)
        : UIHorizontalElement(renderer,std::move(name)), values(std::move(vals)),valueDescriptions(std::move(valDescriptions)),valueAdress(valueAdress),action(std::move(callback)) {}
    UIElementType getType() const override { return UIElementType::DropdownSub; }

    bool selected = false;
    void renderIcon(int y, int centerX,bool Highlight) override;
    void writeValue();
    void ReadValue();
    int selectedValueIndex = 0;
    std::vector<int> values;
    std::vector<std::string> valueDescriptions;
    int *valueAdress;
    int drawValueXPos = 0;
    int drawValueYPos = 0; //these are determined dynamically, but we need these for drawing the values with partial updates..
    int getElementWidth() const override;
    int labelWidth() const;
    int columnWidth() const;
    ActionCallback action;
    private:
    
};

class HorizontalActionElement : public UIHorizontalElement {

public:
    using ActionCallback = std::function<void()>;

    HorizontalActionElement(Renderer* renderer,
                  std::string name,
                  ActionCallback callback,
                  std::string extraDesc = "")
        : UIHorizontalElement(renderer,
                    std::move(name)),
          action(std::move(callback))
    {}

    UIElementType getType() const override {
        return UIElementType::HorizontalAction;
    }


    void trigger() {
        ESP_LOGI("UIElements", "Action called");
        if (action) {
            action();
        }
    }

private:
    ActionCallback action;
};