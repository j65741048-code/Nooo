#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Implemented in android_main.cpp (decodes via android.graphics.BitmapFactory through JNI).
// Output: non-premultiplied ARGB pixels, row-major, top row first.
bool AndroidDecodeImage(std::string const & path, int & width, int & height, std::vector<uint32_t> & argb);
