#include "services.h"

#include <string.h>

namespace fy::net {

namespace {
// D63: the first that has a key and answers; the extra fields go before "tools"
const Service SERVICES[] = {
    {"deepseek", "https://api.deepseek.com/chat/completions", "deepseek-flash", "deepseek.key", "\"thinking\":{\"type\":\"disabled\"},", nullptr},
    {"qwen", "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions", "qwen-plus", "qwen.key", "",
     // D145: the Model Studio vision guide's current example model (help.aliyun.com/zh/model-studio/vision, 12-02)
     "qwen3.7-plus"},
};
constexpr int N = sizeof SERVICES / sizeof SERVICES[0];
}  // namespace

int serviceCount() { return N; }
const Service &service(int i) { return SERVICES[i < 0 || i >= N ? 0 : i]; }
int serviceIndex(const char *name) {
    for (int i = 0; i < N; ++i)
        if (!strcmp(SERVICES[i].name, name)) return i;
    return -1;
}

}  // namespace fy::net
