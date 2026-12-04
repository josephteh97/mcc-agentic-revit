// MCC BIM Studio entry point. The UI shell lands in task group 3.
#include <spdlog/spdlog.h>

#include "app/version.hpp"

int main() {
  spdlog::info("MCC BIM Studio {}", mcc::version());
  return 0;
}
