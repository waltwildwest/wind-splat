// SPDX-License-Identifier: MIT
// The website calls the same decoder as the C++ tool. One module per worker.
// The returned range belongs to the decoder and expires on the next call.
#include "windsplat/codec.hpp"
#include <emscripten.h>
#include <exception>
#include <memory>

namespace {
std::unique_ptr<windsplat::Decoder> reader;
std::string error;
} // namespace

extern "C" {
EMSCRIPTEN_KEEPALIVE const char* wsp_error() { return error.c_str(); }

EMSCRIPTEN_KEEPALIVE unsigned wsp_open() {
    reader.reset();
    error.clear();
    try {
        reader = std::make_unique<windsplat::Decoder>("/sample.wsp");
        return reader->version();
    } catch (const std::exception& e) {
        error = e.what();
        return 0;
    }
}

EMSCRIPTEN_KEEPALIVE const std::uint8_t* wsp_frame(unsigned index) {
    if (!reader || index >= reader->index().size()) {
        error = "No such drawing";
        return nullptr;
    }
    try {
        const auto& bytes = reader->decode(index);
        error.clear();
        return bytes.data();
    } catch (const std::exception& e) {
        error = e.what();
        return nullptr;
    }
}

// Only requested by the interactive predictor inspector. Re-decode a chosen
// packet so the player does not have to keep extra arrays for the whole clip.
EMSCRIPTEN_KEEPALIVE const std::uint8_t* wsp_prediction(unsigned index) {
    if (!reader || index >= reader->index().size())
        return nullptr;
    try {
        const auto& guide = reader->inspect(index);
        return guide.empty() ? nullptr : guide.data();
    } catch (const std::exception& e) {
        error = e.what();
        return nullptr;
    }
}

EMSCRIPTEN_KEEPALIVE unsigned wsp_size(unsigned index) {
    if (!reader || index >= reader->index().size())
        return 0;
    return reader->index()[index].count * reader->options().stride;
}

EMSCRIPTEN_KEEPALIVE void wsp_close() { reader.reset(); }
}
