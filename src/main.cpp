#include "cli.hpp"
#include "json.hpp"
#include "paths.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {

void report_err(bool json, const std::string& msg) {
  if (json) {
    capsule::Json err = capsule::Json::object();
    err["schema_version"] = capsule::kSchemaVersion;
    err["ok"] = false;
    err["error"] = msg;
    std::cout << err.dump() << std::endl;
  } else {
    std::cerr << "capsule: " << msg << "\n";
  }
}

} // namespace

int main(int argc, char** argv) {
  std::vector<std::string> args;
  args.reserve(static_cast<size_t>(argc > 0 ? argc - 1 : 0));
  bool json_mode = false;
  bool after_dd = false;
  for (int i = 1; i < argc; ++i) {
    std::string a(argv[i]);
    if (!after_dd) {
      if (a == "--") after_dd = true;
      else if (a == "--json") json_mode = true;
    }
    args.push_back(std::move(a));
  }

  auto paths = capsule::Paths::from_env();
  if (!paths) {
    report_err(json_mode, paths.error());
    return 1;
  }

  auto res = capsule::run_cli(args, *paths, json_mode);
  if (!res) {
    report_err(json_mode, res.error());
    return 1;
  }
  return 0;
}
