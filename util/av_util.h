#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <sstream>
#include <iomanip>

class AVUtil {
public:
    static std::string hex_dump(const uint8_t *data, size_t size, int line_size = 16) {
        std::stringstream ss;
        for (size_t i = 0; i < size; ++i) {
            ss << std::hex << std::setw(2) << std::setfill('0') << (int)data[i] << " ";
            if ((i + 1) % line_size == 0) {
                ss << "\n";
            }
        }
        return ss.str();
    }
};
