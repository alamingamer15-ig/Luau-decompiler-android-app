#include "luau_dec/engine.hpp"

#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc < 3) {
        std::cerr << "Usage:\n"
                  << "  luau-decompiler <input.luac|-> <--decompile|--disassemble|--dump-cfg>            (streams to stdout)\n"
                  << "  luau-decompiler <input.luac|-> <output|-> <--decompile|--disassemble|--dump-cfg> (file or stdout)\n";
        return 1;
    }

    std::string input_path = argv[1];
    std::string output_path = "-";
    int flag_start = 2;

    // If argv[2] is not a flag, treat it as the output path (or "-" for stdout).
    if (argv[2][0] != '-' || std::string(argv[2]) == "-") {
        output_path = argv[2];
        flag_start = 3;
    }

    luau_dec::Mode mode = luau_dec::Mode::Decompile;
    bool mode_set = false;

    for (int i = flag_start; i < argc; ++i) {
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

    std::vector<uint8_t> data;
    if (input_path == "-") {
        data.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    } else {
        std::ifstream in(input_path, std::ios::binary | std::ios::ate);
        if (!in) {
            std::cerr << "Error opening input file: " << input_path << "\n";
            return 1;
        }
        auto size = in.tellg();
        in.seekg(0, std::ios::beg);
        data.resize(static_cast<size_t>(size));
        if (size > 0 && !in.read(reinterpret_cast<char*>(data.data()), size)) {
            std::cerr << "Error reading input file: " << input_path << "\n";
            return 1;
        }
    }

    std::string err;
    if (output_path == "-") {
        if (!luau_dec::stream_bytecode(data, mode, std::cout, err)) {
            std::cerr << "Error: " << err << "\n";
            return 1;
        }
        return 0;
    }

    std::ofstream out(output_path, std::ios::binary);
    if (!out) {
        std::cerr << "Error opening output file: " << output_path << "\n";
        return 1;
    }
    if (!luau_dec::stream_bytecode(data, mode, out, err)) {
        std::cerr << "Error: " << err << "\n";
        return 1;
    }
    std::cout << "Done.\n";
    return 0;
}
