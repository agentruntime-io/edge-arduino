// AgentRuntime Edge - the CBOR subset of the compact codec (spec 2.3, RFC 8949).
// SPDX-License-Identifier: MIT
//
// Definite lengths only, no tags, simple values false/true/null, half/single/double floats on read, single or double
// on write, nesting at most 16. Header-only; no allocation: the writer fills a caller's buffer, the reader walks one.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "../EdgeApi.h"

namespace edgecodec {
inline namespace EDGE_API_NS {

static const uint8_t kCborMaxDepth = 16;

class CborWriter {
 public:
  CborWriter(uint8_t* buf, size_t cap) : _b(buf), _cap(cap) {}
  void head(uint8_t major, uint64_t n) {
    uint8_t m = major << 5;
    if (n < 24) {
      put(m | (uint8_t)n);
    } else if (n <= 0xFF) {
      put(m | 24);
      put((uint8_t)n);
    } else if (n <= 0xFFFF) {
      put(m | 25);
      be(n, 2);
    } else if (n <= 0xFFFFFFFFull) {
      put(m | 26);
      be(n, 4);
    } else {
      put(m | 27);
      be(n, 8);
    }
  }
  void uint(uint64_t v) { head(0, v); }
  void sint(int64_t v) {
    if (v >= 0)
      head(0, (uint64_t)v);
    else
      head(1, (uint64_t)(-1 - v));
  }
  void boolean(bool v) { put(v ? 0xF5 : 0xF4); }
  void null() { put(0xF6); }
  void f32(float v) {
    uint32_t u;
    memcpy(&u, &v, 4);
    put(0xFA);
    be(u, 4);
  }
  void f64(double v) {
    float f = (float)v;
    if ((double)f == v) {
      f32(f);
      return;
    }
    uint64_t u;
    memcpy(&u, &v, 8);
    put(0xFB);
    be(u, 8);
  }
  void text(const char* s, size_t n) {
    head(3, n);
    raw(s, n);
  }
  void text(const char* s) { text(s, strlen(s)); }
  void bytes(const uint8_t* p, size_t n) {
    head(2, n);
    raw(p, n);
  }
  void array(size_t n) { head(4, n); }
  void map(size_t n) { head(5, n); }
  void raw(const void* p, size_t n) {
    if (_len + n > _cap) {
      _over = true;
      return;
    }
    memcpy(_b + _len, p, n);
    _len += n;
  }
  void be(uint64_t v, int n) {
    for (int i = n - 1; i >= 0; --i) put((uint8_t)(v >> (8 * i)));
  }
  size_t length() const { return _len; }
  bool overflow() const { return _over; }

 private:
  void put(uint8_t c) {
    if (_len >= _cap) {
      _over = true;
      return;
    }
    _b[_len++] = c;
  }
  uint8_t* _b;
  size_t _cap, _len = 0;
  bool _over = false;
};

// A decoded item head.
struct CborItem {
  uint8_t major = 0;  // 0 uint, 1 negative, 2 bytes, 3 text, 4 array, 5 map, 7 simple/float
  uint8_t info = 0;
  uint64_t arg = 0;
  const uint8_t* data = nullptr;  // bytes and text: the payload
};

class CborReader {
 public:
  CborReader(const uint8_t* p, size_t n) : _b(p), _n(n) {}
  bool ok() const { return !_err; }
  bool done() const { return _pos >= _n; }
  size_t pos() const { return _pos; }
  void seek(size_t p) { _pos = p; }

  // Reads one item head (and a string's payload pointer); arrays and maps leave their content to the caller.
  bool next(CborItem& it) {
    if (_err || _pos >= _n) return fail();
    uint8_t c = _b[_pos++];
    it.major = c >> 5;
    it.info = c & 0x1F;
    it.data = nullptr;
    if (it.info < 24) {
      it.arg = it.info;
    } else if (it.info >= 24 && it.info <= 27) {
      int w = 1 << (it.info - 24);
      if (_pos + w > _n) return fail();
      it.arg = 0;
      for (int i = 0; i < w; ++i) it.arg = (it.arg << 8) | _b[_pos++];
    } else {
      return fail();  // indefinite lengths and reserved values
    }
    if (it.major == 6) return fail();  // tags
    if (it.major == 2 || it.major == 3) {
      if (it.arg > _n - _pos) return fail();
      it.data = _b + _pos;
      _pos += (size_t)it.arg;
    }
    if (it.major == 7 && !(it.info == 20 || it.info == 21 || it.info == 22 || (it.info >= 25 && it.info <= 27))) return fail();
    return true;
  }

  // Skips one whole item.
  bool skip(uint8_t depth = 0) {
    CborItem it;
    if (depth > kCborMaxDepth || !next(it)) return fail();
    if (it.major == 4) {
      for (uint64_t i = 0; i < it.arg; ++i)
        if (!skip(depth + 1)) return false;
    } else if (it.major == 5) {
      for (uint64_t i = 0; i < 2 * it.arg; ++i)
        if (!skip(depth + 1)) return false;
    }
    return true;
  }

 private:
  bool fail() {
    _err = true;
    return false;
  }
  const uint8_t* _b;
  size_t _n, _pos = 0;
  bool _err = false;
};

// Number value of a CBOR item (integers and floats); false when the item is not a number.
inline bool cborNumber(const CborItem& it, double& out) {
  switch (it.major) {
    case 0:
      out = (double)it.arg;
      return true;
    case 1:
      out = -1.0 - (double)it.arg;
      return true;
    case 7:
      if (it.info == 26) {
        uint32_t u = (uint32_t)it.arg;
        float f;
        memcpy(&f, &u, 4);
        out = f;
        return true;
      }
      if (it.info == 27) {
        uint64_t u = it.arg;
        memcpy(&out, &u, 8);
        return true;
      }
      if (it.info == 25) {
        uint16_t h = (uint16_t)it.arg;
        int e = (h >> 10) & 0x1F;
        double frac = h & 0x3FF;
        double v = e == 0 ? frac / 16777216.0 : (1 + frac / 1024) * (double)(1ull << 31) / (double)(1ull << 31);
        if (e != 0) {
          int ex = e - 15;
          v = 1 + frac / 1024;
          while (ex > 0) v *= 2, --ex;
          while (ex < 0) v /= 2, ++ex;
        }
        out = (h & 0x8000) ? -v : v;
        return true;
      }
      return false;
  }
  return false;
}

}  // inline namespace
}  // namespace edgecodec
