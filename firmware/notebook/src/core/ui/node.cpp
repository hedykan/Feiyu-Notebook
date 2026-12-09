#include "node.h"

#include "../fs/log.h"

#include "../text/text.h"
#include "i18n.h"

#include <stdio.h>
#include <string.h>

namespace fy {

const char *roleName(Role r) {
    static const char *names[] = {"page", "header", "tab", "list", "section", "item", "button",
                                  "toggle", "slider", "text", "cart", "input", "message", "status"};
    return names[static_cast<uint8_t>(r)];
}

// a cut string must not end inside a multi-byte character (the JSON would be invalid)
void trimUtf8(char *s) { s[text::whole(s, strlen(s))] = 0; }   // one implementation (core/text, D125)

static void copy(char *dst, const char *src, size_t cap) {
    if (!src) src = "";
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
    trimUtf8(dst);
}

Node &NodeList::add(const char *key, Role role, const char *label, int x, int y, int w, int h, uint8_t flags) {
    if (out_) {
        close();
        out_->str("{\"key\":");
        out_->json(key);
        out_->str(",\"role\":\"");
        out_->str(roleName(role));
        out_->str("\",\"label\":");
        out_->json(label ? label : "");
        open_ = true;
        valueOut_ = false;
    }
    if (!out_ && count_ == MAX) {   // past what a page keeps: said once a key (D125 A27; pages are built every frame)
        static char said[24] = "";
        if (strncmp(said, key, sizeof said - 1)) {
            snprintf(said, sizeof said, "%s", key);
            logs::put(logs::ERR, "page: more than %d nodes, %s and those after it are not kept (focus / act cannot reach them)", MAX, key);
        }
    }
    Node &n = !out_ && count_ < MAX ? n_[count_++] : spare_;
    copy(n.key, key, sizeof(n.key));
    n.role = role;
    copy(n.label, label, sizeof(n.label));
    n.value[0] = 0;
    n.x = x, n.y = y, n.w = w, n.h = h;
    n.flags = flags;
    return n;
}

void NodeList::value(Node &n, const char *s) {
    copy(n.value, s, sizeof n.value);
    if (out_ && open_ && &n == &spare_) {
        out_->str(",\"value\":");
        out_->json(s ? s : "");
        valueOut_ = true;
    }
}

void NodeList::source(Node &n, const char *path, int line, int lines, uint32_t bytes) {
    if (!out_ || !open_ || &n != &spare_) return;
    out_->str(",\"src\":{\"path\":");
    out_->json(path);
    out_->fmt(",\"line\":%d,\"lines\":%d,\"bytes\":%u}", line, lines, (unsigned)bytes);
}

void NodeList::beginStream(fs::TextOut *out, int focus) {
    out_ = out;
    focus_ = focus;
    ordinal_ = 0;
    open_ = false;
}

void NodeList::endStream() {
    close();
    out_ = nullptr;
}

// the end of the open node: what pages set after add() (a value written in place, flags)
void NodeList::close() {
    if (!open_) return;
    open_ = false;
    Node &d = spare_;
    if (!valueOut_ && d.value[0]) {
        trimUtf8(d.value);
        out_->str(",\"value\":");
        out_->json(d.value);
    }
    bool focused = false;
    if (d.is(NF_FOCUSABLE)) focused = ordinal_++ == focus_;
    if (focused || d.is(NF_FOCUSED)) out_->str(",\"focused\":true");
    if (d.is(NF_SELECTED)) out_->str(",\"selected\":true");
    if (d.is(NF_ON)) out_->str(",\"on\":true");
    if (d.is(NF_DISABLED)) out_->str(",\"disabled\":true");
    out_->str("}\n");
}

Node *NodeList::find(const char *key) {
    for (int i = 0; i < count_; ++i)
        if (!strcmp(n_[i].key, key)) return &n_[i];
    return nullptr;
}

int NodeList::focusables() const {
    int c = 0;
    for (int i = 0; i < count_; ++i) c += n_[i].is(NF_FOCUSABLE) ? 1 : 0;
    return c;
}

Node *NodeList::focusable(int ordinal) {
    for (int i = 0; i < count_; ++i)
        if (n_[i].is(NF_FOCUSABLE) && ordinal-- == 0) return &n_[i];
    return nullptr;
}

int NodeList::ordinalOf(const char *key) const {
    int o = 0;
    for (int i = 0; i < count_; ++i) {
        if (!n_[i].is(NF_FOCUSABLE)) continue;
        if (!strcmp(n_[i].key, key)) return o;
        ++o;
    }
    return -1;
}

}  // namespace fy
