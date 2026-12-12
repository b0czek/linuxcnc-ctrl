#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "linuxcnc_grpc/hal/commands.hpp"

namespace linuxcnc::server {
namespace {

constexpr std::array<std::string_view, 13> kAllowedCommands{
    "addf",   "delf", "delsig", "linkpp", "linkps",  "linksp",  "loadrt",
    "newsig", "net",  "setp",   "sets",   "unlinkp", "unloadrt"};

bool is_space(char c) { return c == ' ' || c == '\t'; }

bool is_lower(char c) { return c >= 'a' && c <= 'z'; }

bool is_module_character(char c) {
  return is_lower(c) || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
         c == '_' || c == '-';
}

// The whitespace-delimited word starting at or after `*position`.
std::string_view next_word(std::string_view line, std::size_t* position) {
  auto start = *position;
  while (start < line.size() && is_space(line[start])) ++start;
  auto end = start;
  while (end < line.size() && !is_space(line[end])) ++end;
  *position = end;
  return line.substr(start, end - start);
}

}  // namespace

std::optional<std::string> reject_hal_command(std::string_view line) {
  if (line.size() > kMaxHalCommandLength)
    return "the line is longer than " + std::to_string(kMaxHalCommandLength) +
           " characters";
  // Line breaks would add commands; other control characters have no use.
  if (std::any_of(line.begin(), line.end(), [](char c) {
        const auto byte = static_cast<unsigned char>(c);
        return (byte < 0x20 && c != '\t') || byte == 0x7f;
      }))
    return "the line contains a line break or control character";
  auto trimmed_end = line.find_last_not_of(" \t");
  if (trimmed_end != std::string_view::npos && line[trimmed_end] == '\\')
    return "a line may not continue onto the next one";

  std::size_t position = 0;
  const auto command = next_word(line, &position);
  if (command.empty()) return "the line has no command";
  // A plain lowercase word cannot be quoted, commented or substituted into
  // another command by halcmd.
  if (!std::all_of(command.begin(), command.end(), is_lower))
    return "'" + std::string(command) + "' is not an allowed HAL command";
  if (std::find(kAllowedCommands.begin(), kAllowedCommands.end(), command) ==
      kAllowedCommands.end())
    return "'" + std::string(command) + "' is not an allowed HAL command";

  if (command == "loadrt" || command == "unloadrt") {
    const auto module = next_word(line, &position);
    if (module.empty()) return std::string(command) + " needs a module name";
    if (!std::all_of(module.begin(), module.end(), is_module_character))
      return "'" + std::string(module) +
             "' is not a plain module name (letters, digits, _ and -)";
  }
  return std::nullopt;
}

}  // namespace linuxcnc::server
