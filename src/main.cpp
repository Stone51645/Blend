#include "blend_core.h"
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "Usage: blend_cli <input> <output> <target_fps> [encoder]\n";
        std::cerr << "  encoder: auto (default), x264, nvenc\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string output_path = argv[2];
    int target_fps = std::stoi(argv[3]);
    if (target_fps <= 0) {
        std::cerr << "target_fps must be a positive integer\n";
        return 1;
    }

    const char* encoder = (argc >= 5) ? argv[4] : "auto";

    int ret = blend_run(input_path.c_str(), output_path.c_str(), target_fps,
                        encoder, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr,
                        0, "copy");

    if (ret != 0) {
        std::cerr << "Error: " << blend_get_last_error() << std::endl;
        return 1;
    }
    return 0;
}
