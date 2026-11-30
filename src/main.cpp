#include "modes.hpp"

#include <engine/log.hpp>

#include <exception>

int main() {
  engine::log::init();
  try {
    return runGame();
  } catch (const std::exception &error) {
    engine::log::error("{}", error.what());
    return 1;
  }
}
