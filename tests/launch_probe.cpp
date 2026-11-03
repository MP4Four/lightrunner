#include "model.hpp"
#include "json.hpp"
#include <shellapi.h>
#include <fstream>
int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
  int argc = 0;
  auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  if (argc < 2) {
    LocalFree(argv);
    return 2;
  }
  wchar_t overrideOutput[32768]{};
  bool runtime = GetEnvironmentVariableW(L"LIGHT_LAUNCHER_TEST_OUTPUT", overrideOutput, 32768) != 0;
  nlohmann::json j;
  j["cwd"] = ll::utf8(std::filesystem::current_path().wstring());
  j["args"] = nlohmann::json::array();
  for (int n = runtime ? 1 : 2; n < argc; n++)
    j["args"].push_back(ll::utf8(argv[n]));
  std::ofstream file(std::filesystem::path(runtime ? overrideOutput : argv[1]), std::ios::binary);
  file << j.dump(2);
  LocalFree(argv);
  return file ? 0 : 1;
}
