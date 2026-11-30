#include "npc/engine.hpp"
#include "npc/json.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

std::filesystem::path utf8_path(std::string_view path) {
    const auto* data = reinterpret_cast<const char8_t*>(path.data());
    return std::filesystem::path(std::u8string_view(data, path.size()));
}

std::string read_file(const std::string& path) {
    std::ifstream input(utf8_path(path), std::ios::binary);
    if (!input) throw std::runtime_error("cannot open save file: " + path);
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return buffer.str();
}

void write_file(const std::string& path, const std::string& data) {
    std::ofstream output(utf8_path(path), std::ios::binary | std::ios::trunc);
    if (!output) throw std::runtime_error("cannot create save file: " + path);
    output.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!output) throw std::runtime_error("cannot write save file: " + path);
}

std::string message_json(const std::string& status, const std::string& message) {
    return npc::json::Value(npc::json::Value::Object{
        {"status", npc::json::Value(status)}, {"message", npc::json::Value(message)}
    }).dump();
}

int run(const std::vector<std::string>& arguments) {
    if (arguments.size() < 3 || arguments.size() > 4 || (arguments.size() == 4 && arguments[3] != "--trace")) {
        std::cerr << "usage: npc_cli <content.json> <npc-id> [--trace]\n";
        return 2;
    }

    try {
        npc::Engine engine(arguments[1]);
        const std::string npc_id = arguments[2];
        const bool trace = arguments.size() == 4;
        unsigned long long sequence = 0;
        std::string line;
        while (std::getline(std::cin, line)) {
            try {
                if (line == "/quit") break;
                if (line.rfind("/say ", 0) == 0) {
                    const std::size_t separator = line.find(' ', 5);
                    if (separator == std::string::npos || separator + 1 >= line.size()) throw std::runtime_error("usage: /say <turn-id> <text>");
                    const std::string turn_id = line.substr(5, separator - 5);
                    const std::string input = line.substr(separator + 1);
                    const auto result = engine.respond(npc_id, input, turn_id);
                    std::cout << (trace ? npc::to_json(result) : result.text) << '\n';
                    continue;
                }
                if (line.rfind("/advance ", 0) == 0) {
                    std::istringstream command(line.substr(9));
                    int day = 0;
                    std::string slot;
                    std::string extra;
                    if (!(command >> day >> slot) || (command >> extra)) throw std::runtime_error("usage: /advance <day> <slot>");
                    engine.advance(day, slot);
                    std::cout << npc::json::Value(npc::json::Value::Object{
                        {"status", npc::json::Value("ok")}, {"day", npc::json::Value(day)}, {"slot", npc::json::Value(slot)}
                    }).dump() << '\n';
                    continue;
                }
                if (line.rfind("/save ", 0) == 0) {
                    write_file(line.substr(6), engine.save_state());
                    std::cout << message_json("ok", "saved") << '\n';
                    continue;
                }
                if (line.rfind("/load ", 0) == 0) {
                    engine.load_state(read_file(line.substr(6)));
                    std::cout << message_json("ok", "loaded") << '\n';
                    continue;
                }
                if (!line.empty() && line[0] == '/') throw std::runtime_error("unknown command");
                const auto result = engine.respond(npc_id, line, "cli-" + std::to_string(++sequence));
                std::cout << (trace ? npc::to_json(result) : result.text) << '\n';
            } catch (const std::exception& error) {
                std::cout << message_json("error", error.what()) << '\n';
            }
        }
        std::cout.flush();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#ifdef _WIN32
std::string utf8_from_wide(std::wstring_view input) {
    if (input.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) throw std::runtime_error("command-line argument is not valid UTF-16");
    std::string output(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, input.data(), static_cast<int>(input.size()), output.data(), size, nullptr, nullptr) != size) {
        throw std::runtime_error("cannot convert command-line argument to UTF-8");
    }
    return output;
}
#endif

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    try {
        std::vector<std::string> arguments;
        arguments.reserve(static_cast<std::size_t>(argc));
        for (int i = 0; i < argc; ++i) arguments.push_back(utf8_from_wide(argv[i]));
        return run(arguments);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
#else
int main(int argc, char** argv) {
    return run(std::vector<std::string>(argv, argv + argc));
}
#endif
