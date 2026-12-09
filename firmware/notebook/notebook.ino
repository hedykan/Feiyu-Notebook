// 肥鱼笔记本 firmware. src/core is the notebook's own core (D22: started from FEIYU-8's at feiyu-game
// 18abc11); src/nb is the notebook.
#include "src/core/app/app.h"
#include "src/nb/nb.h"

void setup() {
    fy::nb::registerNotebook();
    fy::app().begin(fy::nb::FIRST_ROUTE);
    fy::nb::afterBegin();
}
void loop() { fy::app().loop(); }
