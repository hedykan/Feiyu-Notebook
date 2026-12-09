// A JSON reply with big base64 strings (pictures) onto the card, as it arrives (pix, and the
// http pack later): nothing of it has to fit in memory while the connection is open and the heap is
// at its lowest. Every string value of a "base64" key is decoded straight into <dir>/<n>.png (n =
// 0, 1, ... in the order they come; a "data:...;base64," prefix is skipped) and replaced in the JSON
// by "@<n>"; the rest of the JSON goes as it is to the json file. Read that file back once the
// connection is closed (it is small) and json::walk it: a "@3" tells which picture is which.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "net.h"

namespace fy::net {

class Spool : public Sink {
public:
    // paths in the file tree (written as System); dir must exist or be creatable
    Spool(const char *jsonPath, const char *dir);
    void begin(int status) override;
    bool data(const char *p, size_t n) override;
    void reset() override;
    bool finish();            // flush both; false when a write failed (why())
    int pictures() const { return n_; }
    uint32_t jsonBytes() const { return jsonBytes_; }
    const char *why() const { return why_; }
    int status() const { return status_; }

private:
    char json_[96], dir_[80], why_[96] = "";
    char jbuf_[512], pbuf_[512];
    int jn_ = 0, pn_ = 0, n_ = 0, status_ = 0;
    uint32_t jsonBytes_ = 0;
    // scanner: 0 JSON, 1 after "base64": (spaces, then the opening quote), 2 inside the picture
    int st_ = 0;
    char tail_[10] = "";   // the last non-space characters of the JSON, to see "base64":
    bool first_ = false;   // the picture's first character is next
    bool prefix_ = false;  // a data: URL prefix is being skipped (up to its comma)
    bool escaped_ = false;
    uint32_t acc_ = 0;
    int bits_ = 0;
    bool ok_ = true;
    void put(char c);
    void picByte(uint8_t b);
    bool flushJson();
    bool flushPic();
    void path(int n, char *out, int cap) const;
};

}  // namespace fy::net
