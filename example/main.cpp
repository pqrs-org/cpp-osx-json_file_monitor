#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <pqrs/osx/autorelease_pool.hpp>
#include <pqrs/osx/json_file_monitor.hpp>

int main() {
  auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
  auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(
      time_source,
      pqrs::osx::autorelease_pool::execute_with_autorelease_pool);

  if (std::system("mkdir -p tmp") != 0 || std::system("echo '{}' > tmp/example.json") != 0) {
    std::cerr << "Failed to prepare the example JSON file." << std::endl;
    return 1;
  }

  std::mutex mutex;
  std::condition_variable condition;
  bool initial_received = false;
  bool change_received = false;
  bool parse_error_received = false;
  bool monitoring_failed = false;

  auto result = pqrs::osx::json_file_monitor::make({
      .dispatcher = dispatcher,
      .parameters = {.files = {"tmp/example.json"}},
      .handlers = {
          .json_file_changed = [&](const auto&,
                                   const auto& json) {
            if (json) {
              std::cout << "json: " << *json << std::endl;
              {
                std::lock_guard lock(mutex);
                initial_received = initial_received || (json->is_object() && json->empty());
                change_received = change_received || *json == nlohmann::json{{"hello",
                                                                              "world"}};
              }
              condition.notify_all();
            } else {
              std::cout << "json: null" << std::endl;
            }
          },
          .error_occurred = [&](const auto& message) {
            std::cerr << "error_occurred: " << message << std::endl;
            {
              std::lock_guard lock(mutex);
              monitoring_failed = true;
            }
            condition.notify_all();
          },
          .json_error_occurred = [&](const auto& file_path,
                                     const auto& message) {
            std::cerr << "json_error_occurred: " << file_path << " " << message << std::endl;
            {
              std::lock_guard lock(mutex);
              parse_error_received = true;
            }
            condition.notify_all();
          },
      },
  });
  if (!result) {
    std::cerr << "json_file_monitor::make failed: "
              << pqrs::osx::json_file_monitor::make_error_message(result.error()) << std::endl;
    return 1;
  }
  auto monitor = std::move(*result);

  const auto wait_for_notification = [&](const bool& received,
                                         const char* description) {
    std::unique_lock lock(mutex);
    if (!condition.wait_for(lock,
                            std::chrono::seconds(5), [&] {
                              return received || monitoring_failed;
                            })) {
      std::cerr << "Timed out waiting for " << description << std::endl;
      return false;
    }
    return !monitoring_failed;
  };

  // Write in a child process so FSEvents does not mark the writes as OwnEvent.
  // Await each notification before replacing its contents with the next case.
  const bool completed = wait_for_notification(initial_received,
                                               "the initial JSON") &&
                         std::system("echo '{\"hello\":\"world\"}' > tmp/example.json") == 0 &&
                         wait_for_notification(change_received,
                                               "the changed JSON") &&
                         std::system("echo '{\"hello\":\"world\"' > tmp/example.json") == 0 &&
                         wait_for_notification(parse_error_received,
                                               "the JSON parsing error");

  monitor.reset();
  dispatcher->terminate();
  return completed ? 0 : 1;
}
