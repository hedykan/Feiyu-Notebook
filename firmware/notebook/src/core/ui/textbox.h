// The one text input every page uses (D31): typing, erasing a whole character (UTF-8), pinyin
// (Ctrl switches 中/EN for every box; letters gather above the line as candidates; 1-6 or Space
// picks, - = turn the page, Del takes a letter back, Enter types the letters as they are, ` drops
// them), and text put in from outside (what was said, M8 voice).
#pragma once
#include <stdint.h>

#include "../bus.h"
#include "../limits.h"
#include "../gfx/gfx.h"
#include "pinyin.h"

namespace fy {

class TextBox {
public:
    static constexpr int PAGE = 6;   // candidates on the bar
    static constexpr int ROOM = limits::BOX; // bytes of text a box holds (what is said has to fit whole)

    enum Act : uint8_t { IGNORED, TOOK, SUBMIT };   // SUBMIT: Enter on text (read text(), then clear())

    Act key(const KeyEvent &k);
    bool insert(const char *utf8);   // at the end, whole; false (nothing put in) when it does not fit
    void clear();

    const char *text() const { return text_; }
    const char *letters() const { return letters_; }
    bool empty() const { return !text_[0] && !letters_[0]; }
    bool composing() const { return letters_[0] != 0; }
    bool back();   // ` : drops the pinyin letters being typed; false when there were none (D104)
    static bool chinese();           // pinyin on (shared by every box)
    static void setChinese(bool on);

    // the line: text (its end when long), the letters being typed, the caret, and 中/EN at the right
    void drawLine(Gfx &g, int x, int y, int w, uint32_t now, const char *placeholder = nullptr) const;
    // the candidates, on a strip whose bottom is at y (nothing while not composing)
    void drawBar(Gfx &g, int x, int y, int w) const;
    // for /sys/page: "肥鱼|feiy" while composing; the candidates "1肥鱼 2飞 ..."
    void value(char *out, int cap) const;
    void candidates(char *out, int cap) const;

private:
    char text_[ROOM + 1] = "";
    char letters_[33] = "";
    int page_ = 0;
    void pick(int i);
};

}  // namespace fy
