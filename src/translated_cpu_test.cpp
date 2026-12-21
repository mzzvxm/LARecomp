#include <cstdlib>
#include <string>

int main() {
  std::string command = std::string("\"") + LARECOMP_TEST_CMAKE + "\" \"-DTEST_COMPILER=" +
                        LARECOMP_TEST_COMPILER + "\" -P \"" +
                        LARECOMP_TEST_SCRIPT + "\"";
#ifdef _WIN32
  command = "\"" + command + "\"";
#endif
  return std::system(command.c_str()) == 0 ? 0 : 1;
}
