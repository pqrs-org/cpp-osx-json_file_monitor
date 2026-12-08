#include <csignal>
#include <iostream>
#include <pqrs/osx/autorelease_pool.hpp>
#include <pqrs/osx/json_file_monitor.hpp>

int main() {
  auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
  auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(
      time_source,
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);

  system("mkdir -p tmp");
  system("echo '{}' > tmp/example.json");

  pqrs::osx::file_monitor::parameters parameters{
      .files = {
          "tmp/example.json",
      },
  };

  auto json_file_monitor = std::make_shared<pqrs::osx::json_file_monitor>(dispatcher,
                                                                          parameters);

  auto connection = json_file_monitor->connect({
      .json_file_changed = [](const auto&, const auto& json) {
        if (json) {
          std::cout << "json: " << *json << std::endl;
        } else {
          std::cout << "json: null" << std::endl;
        }
      },
      .error_occurred = [](const auto& message) {
        std::cerr << "error_occurred: " << message << std::endl;
      },
      .json_error_occurred = [](const auto& file_path, const auto& message) {
        std::cerr << "json_error_occurred: " << file_path << " " << message << std::endl;
      },
  });

  json_file_monitor->async_start();

  // ============================================================

  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  system("echo '{\"hello\":\"world\"}' > tmp/example.json");

  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  system("echo '{\"hello\":\"world\"' > tmp/example.json");

  std::this_thread::sleep_for(std::chrono::milliseconds(500));

  // ============================================================

  json_file_monitor = nullptr;

  dispatcher->terminate();
  dispatcher = nullptr;

  return 0;
}
