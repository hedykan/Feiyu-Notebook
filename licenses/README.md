# Third-party components

The project is MIT (see `../LICENSE`). These parts come from elsewhere and keep their own licences:

| Component | Where | Licence |
|:--|:--|:--|
| Lua 5.4 | `firmware/notebook/src/core/lua/` | MIT (see the headers there) |
| TLSF allocator (Matthew Conte) | `firmware/notebook/src/core/mem/tlsf/` | BSD-3-Clause (see the header) |
| Fusion Pixel font | `firmware/notebook/src/core/gfx/font_data.cpp` (generated) | SIL OFL 1.1, [OFL-Fusion-Pixel.txt](OFL-Fusion-Pixel.txt) |
| pypinyin, jieba dictionary | `firmware/notebook/src/core/ui/pinyin_data.cpp` (generated) | MIT |

Built against, not included: M5GFX (MIT) and the ESP32 Arduino core / ESP-IDF (Apache-2.0).
