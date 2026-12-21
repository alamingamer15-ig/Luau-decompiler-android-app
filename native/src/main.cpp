#include "luau_dec/engine.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 4) {
        std::cerr << "Usage: luau-decompiler <input.luac> <output> <--decompile|--disassemble|--dump-cfg>\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string output_path = argv[2];
    luau_dec::Mode mode = luau_dec::Mode::Decompile;
    bool mode_set = false;

    for (int i = 3; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--disassemble") {
            mode = luau_dec::Mode::Disassemble;
            mode_set = true;
        } else if (arg == "--decompile") {
            mode = luau_dec::Mode::Decompile;
            mode_set = true;
        } else if (arg == "--dump-cfg") {
            mode = luau_dec::Mode::Cfg;
            mode_set = true;
        } else {
            std::cerr << "Unknown flag: " << arg << "\n";
            return 1;
        }
    }

    if (!mode_set) {
        std::cerr << "Specify one of --decompile, --disassemble, or --dump-cfg\n";
        return 1;
    }

    std::ifstream in(input_path, std::ios::binary | std::ios::ate);
    if (!in) {
        std::cerr << "Error opening input file: " << input_path << "\n";
        return 1;
    }
    auto size = in.tellg();
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> data(static_cast<size_t>(size));
    if (size > 0 && !in.read(reinterpret_cast<char*>(data.data()), size)) {
        std::cerr << "Error reading input file: " << input_path << "\n";
        return 1;
    }

    auto res = luau_dec::process_bytecode(data, mode);
    if (!res.ok) {
        std::cerr << "Error: " << res.error << "\n";
        return 1;
    }

    std::ofstream out(output_path, std::ios::binary);
    if (!out) {
        std::cerr << "Error opening output file: " << output_path << "\n";
        return 1;
    }
    out.write(res.output.data(), static_cast<std::streamsize>(res.output.size()));
    std::cout << "Done.\n";
    return 0;
}
