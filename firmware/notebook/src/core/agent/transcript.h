// The mascot's transcript (D101): every question, step, note, reasoning, command, file change,
// sprite, test and reply as one line of /agent/chat.log, so the chat page shows what she did and
// the person can scroll back to any earlier question.
//
// A line: <kind><step>\t<time>\t<field>\t<field>...\n, fields escaped (\\ \t \n). The file grows to
// ROTATE_AT, then becomes OLD_PATH (the one before goes) and a new one starts. Both read as one
// stream: an offset counts from OLD_PATH's start through PATH's end.
//
// The page holds a window of that stream in RAM (WINDOW bytes, whole lines). New entries go into it
// at once when it is at the end, and to the card soon after (the storage task); older or newer
// parts are read back when the page scrolls past it.
#pragma once
#include <stdint.h>

namespace fy::transcript {

enum Kind : char {
    ASK = 'Q',     // the person: text
    SAY = 'S',     // her reply: text
    NOTE = 'N',    // her one-line note for a step: text
    THINK = 'R',   // her reasoning for a step: its start (up to THINK_MAX), characters in all
    CMD = 'C',     // a command: line, the result's status line, "1" ok / "0" failed
    READ = 'F',    // a file read: path, first line, lines
    EDIT = 'E',    // an edit: path, line, old text, new text (each its first DIFF_LINES lines), old lines, new lines
    WRITE = 'W',   // a write: path, lines, "new" or "over", its first two lines
    SPRITE = 'P',  // sprites drawn: game/cart/chatlog (cart, rectangle, sizes, palette, pixels)
    TEST = 'T',    // a test run ended: game/cart/chatlog (cart, ticks, passed, result, asserts, thumbnail)
    SAID = 'U',    // the person's words while she worked (taken in at her next step): text
    HELP = 'H',    // her last words when she stopped to ask (the round's steps used up, or stuck, D102): text
    LOOK = 'L',    // she looked at the screen (look, D145): what the vision model saw, screen|test, her question
};

constexpr const char *PATH = "/agent/chat.log";
constexpr const char *OLD_PATH = "/agent/chat.1.log";
constexpr uint32_t ROTATE_AT = 256 * 1024;
constexpr int WINDOW = 3072;      // bytes of the stream held for the page
constexpr int PENDING = 1536;     // lines waiting for the card
constexpr int THINK_MAX = 1000;   // reasoning kept for a step (a line fits PENDING escaped)
constexpr int DIFF_LINES = 6;     // lines of an edit kept each way
constexpr int FIELDS = 14;

struct Field {
    const char *p;
    int n;   // -1: up to the NUL
};

// any task
void add(Kind k, const Field *f, int n);
void add(Kind k, const char *a = nullptr, const char *b = nullptr, const char *c = nullptr, const char *d = nullptr);
void setStep(int n);   // stamped into the entries from now on (0: between questions)
int step();

// a task that may use the card (not the front one): pending lines to the file now
void flush();
void begin();   // the front task, once the card is up: the window becomes the stream's end

// ---- the window (front task; read it inside a View)

struct View {   // holds the window still while it is read
    View();
    ~View();
    View(const View &) = delete;
};
struct Entry {
    Kind kind;
    int step;
    uint32_t time;
    uint32_t off;   // in the stream
    int nf;
    Field f[FIELDS];   // escaped (unescape() to show)
};
int count();                    // entries in the window
bool at(int i, Entry &e);
uint32_t start();               // the stream offset of the window's first entry
uint32_t end();                 // past its last
uint32_t total();               // the stream's length (what is pending included)
bool atEnd();                   // new entries arrive into the window
bool loading();
int fresh();                    // entries added since the window left the end
uint32_t version();             // changes whenever the window does

void back();                    // earlier entries (the window moves up by half)
void forward();                 // later entries
void jump(uint32_t off);        // the window from the entry at off
void toEnd();

int unescape(const char *s, int n, char *out, int cap);   // bytes written (NUL-terminated)

// ---- history (not the front task: reads the files)

struct Question {
    uint32_t off;      // in the stream
    uint32_t time;
    int steps;
    char text[48];     // its start, unescaped
};
int history(Question *out, int cap);   // newest first; the count found (up to cap)

// tests
void resetForTest();

}  // namespace fy::transcript
