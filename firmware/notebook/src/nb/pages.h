// The notebook's pages (pages.cpp), registered with the core router by route name.
#pragma once

namespace fy::nb {
void registerPages();
// front task (her nb open / nb show): a file of the vault ("笔记/待办/x.md") on the reading page; a page
// by name (home inbox dir cats). false: no such file or page
void refresh();             // the vault changed (she edited a note): the pages read it again
const char *underRoute();   // the page the person is on (under her page and the recording sheet)
const char *currentNote();  // the note open on it ("" when none)
bool openNote(const char *rel, char *why, int cap);
bool show(const char *what, char *why, int cap);
// not the front task: the todos not ticked, as the home page finds them (the latest 30 notes, dated first),
// one line each "date｜text｜note path"; the count, -1 when the storage task was busy (nb todos)
int todoLines(char *out, int cap);
// front task (nb pose): her pose now, or the one for a step's progress line ("第 2 步 · sh nb web x"), by name
const char *herPose(const char *progress);
}
