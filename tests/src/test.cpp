#include <CoreServices/CoreServices.h>
#include <atomic>

namespace {
std::atomic<bool> fail_next_native_queue{false};
dispatch_queue_t create_monitor_queue(const char* label, dispatch_queue_attr_t attributes) {
  if (fail_next_native_queue.exchange(false)) {
    return nullptr;
  }
  return dispatch_queue_create(label,
                               attributes);
}
} // namespace

#include <boost/ut.hpp>
#define dispatch_queue_create create_monitor_queue
#include <pqrs/osx/json_file_monitor.hpp>
#undef dispatch_queue_create

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <mutex>
#include <utility>

namespace {
class test_dispatcher_client final : public pqrs::dispatcher::dispatcher_client {
public:
  explicit test_dispatcher_client(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher)
      : dispatcher_client(dispatcher) {}
  ~test_dispatcher_client() override { detach_from_dispatcher(); }
};

template <typename Function>
void run_on_dispatcher(std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher, Function function) {
  test_dispatcher_client context(dispatcher);
  auto task = std::make_shared<std::packaged_task<void()>>(std::move(function));
  auto done = task->get_future();
  if (!context.enqueue_to_dispatcher([task] {
        (*task)();
      }) ||
      done.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
    std::abort();
  }
  done.get();
}

} // namespace

template <typename T>
concept has_async_start = requires(T& instance) { instance.async_start(); };
static_assert(!has_async_start<pqrs::osx::json_file_monitor>);

int main() {
  using namespace boost::ut;
  using namespace boost::ut::literals;

  "json_file_monitor"_test = [] {
    using namespace std::string_literals;

    auto time_source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(time_source);

    {
      std::shared_ptr<nlohmann::json> last_json;
      size_t json_file_changed_count = 0;
      std::string last_error_message;
      std::string last_json_error_file_path;
      std::string last_json_error_message;
      size_t json_error_occurred_count = 0;
      std::mutex mutex;
      std::condition_variable condition;

      std::cout << "." << std::flush;

      const auto file_path = std::filesystem::absolute(std::filesystem::path("tmp/example.json"));
      const auto file_path_string = file_path.string();
      std::filesystem::remove_all(file_path.parent_path());
      expect(std::system("mkdir -p tmp") == 0);
      expect(std::system("echo '[1,2,3]' > tmp/example.json") == 0);

      pqrs::osx::file_monitor::parameters parameters{
          .files = {file_path_string},
      };

      auto created_json_file_monitor = pqrs::osx::json_file_monitor::make({
          .dispatcher = dispatcher,
          .parameters = parameters,
          .handlers = {
              .json_file_changed = [&](const auto& changed_file_path,
                                       const auto& json) {
                expect(dispatcher->dispatcher_thread());
                expect(changed_file_path == file_path_string);

                std::lock_guard lock(mutex);
                last_json = json;
                ++json_file_changed_count;
                condition.notify_all();
              },
              .error_occurred = [&](const auto& message) {
                expect(dispatcher->dispatcher_thread());

                std::lock_guard lock(mutex);
                last_error_message = message;
                condition.notify_all();
              },
              .json_error_occurred = [&](const auto& file_path,
                                         const auto& message) {
                expect(dispatcher->dispatcher_thread());

                std::lock_guard lock(mutex);
                last_json_error_file_path = file_path;
                last_json_error_message = message;
                ++json_error_occurred_count;
                condition.notify_all();
              },
          },
      });
      auto json_file_monitor = std::move(created_json_file_monitor).value();

      expect(json_file_monitor->attached());

      auto wait_for = [&](auto&& predicate) {
        std::unique_lock lock(mutex);
        return condition.wait_for(lock,
                                  std::chrono::seconds(5),
                                  std::forward<decltype(predicate)>(predicate));
      };

      if (expect(wait_for([&] {
            return last_json != nullptr ||
                   !last_error_message.empty();
          }))) {
        std::lock_guard lock(mutex);
        expect(last_error_message.empty());
        if (last_json) {
          expect(*last_json == nlohmann::json::array({1,
                                                      2,
                                                      3}));
          expect(json_file_changed_count == 1);
          expect(last_json_error_file_path.empty());
          expect(last_json_error_message.empty());
        }
      }

      // Use an external process to avoid kFSEventStreamEventFlagOwnEvent.
      expect(std::system("echo '{}' > tmp/example.json") == 0);
      expect(wait_for([&] {
        return json_file_changed_count >= 2;
      }));
      const auto json_file_changed_count_before_json_error = [&] {
        std::lock_guard lock(mutex);
        return json_file_changed_count;
      }();

      // Use an external process to avoid kFSEventStreamEventFlagOwnEvent.
      expect(std::system("echo '[1' > tmp/example.json") == 0);

      if (expect(wait_for([&] {
            return json_error_occurred_count >= 1;
          }))) {
        std::lock_guard lock(mutex);
        expect(last_json_error_file_path == file_path_string);
        expect(last_json != nullptr);
        expect(json_file_changed_count == json_file_changed_count_before_json_error);
        expect(last_error_message.empty());
        expect(last_json_error_message == "[json.exception.parse_error.101] parse error at line 2, column 1: syntax error while parsing array - unexpected end of input; expected ']'");
      }

      expect(std::system("rm tmp/example.json") == 0);

      expect(wait_for([&] {
        return last_json == nullptr;
      }));

      json_file_monitor.reset();
    }

    dispatcher->terminate();
    dispatcher = nullptr;

    std::cout << std::endl;
  };

  "native factory failure is returned and recreation succeeds"_test = [] {
    using namespace std::chrono_literals;
    using monitor = pqrs::osx::json_file_monitor;
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    std::filesystem::create_directories("tmp");
    std::ofstream("tmp/retry.json") << "[42]";
    std::atomic<int> errors{0};
    auto capture = std::make_shared<int>(42);
    std::weak_ptr<int> weak = capture;
    fail_next_native_queue = true;
    auto failure = monitor::make({
        .dispatcher = dispatcher,
        .parameters = {.files = {"tmp/retry.json"}},
        .handlers = {
            .json_file_changed = [capture](const auto&,
                                           const auto&) {
              expect(false);
            },
            .error_occurred = [&](const auto&) {
              ++errors;
            },
        },
    });
    capture.reset();
    expect(!failure.has_value()) << fatal;
    expect(failure.error() == monitor::make_error::native_queue_unavailable);
    expect(weak.expired());
    expect(errors == 0);

    std::promise<void> loaded;
    auto result = monitor::make({
        .dispatcher = dispatcher,
        .parameters = {.files = {"tmp/retry.json"}},
        .handlers = {
            .json_file_changed = [&](const auto&,
                                     const auto& json) {
              expect(json && *json == nlohmann::json::array({42}));
              loaded.set_value();
            },
            .error_occurred = [&](const auto&) {
              ++errors;
            },
        },
    });
    expect(result.has_value()) << fatal;
    auto instance = std::move(*result);
    expect(loaded.get_future().wait_for(5s) == std::future_status::ready);
    instance.reset();
    expect(errors == 0);
    dispatcher->terminate();
  };

  "immediate destruction cancels automatic child startup"_test = [] {
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    run_on_dispatcher(dispatcher, [&] {
      auto capture = std::make_shared<int>(42);
      std::weak_ptr<int> weak = capture;
      auto created_instance = pqrs::osx::json_file_monitor::make({
          .dispatcher = dispatcher,
          .parameters = {.files = {"tmp/not_started.json"}},
          .handlers = {
              .json_file_changed = [capture](const auto&,
                                             const auto&) {
                expect(false);
              },
          },
      });
      auto instance = std::move(created_instance).value();
      capture.reset();

      instance.reset();
      expect(weak.expired());
    });
    dispatcher->terminate();
  };

  "wrapper destruction waits for a forwarded child notification"_test = [] {
    using namespace std::chrono_literals;
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    std::filesystem::create_directories("tmp");
    std::ofstream("tmp/destructor_wait.json") << "{}";
    std::promise<void> entered, release, destroying;
    auto entered_result = entered.get_future();
    auto released = release.get_future().share();
    auto capture = std::make_shared<int>(42);
    std::weak_ptr<int> weak = capture;
    auto created_instance = pqrs::osx::json_file_monitor::make({
        .dispatcher = dispatcher,
        .parameters = {.files = {"tmp/destructor_wait.json"}},
        .handlers = {
            .json_file_changed = [&, capture](const auto&,
                                              const auto&) {
              entered.set_value();
              released.wait();
            },
        },
    });
    auto instance = std::move(created_instance).value();
    capture.reset();

    const auto started = entered_result.wait_for(5s);
    auto destruction = std::async(std::launch::async, [&] {
      destroying.set_value();
      instance.reset();
    });
    destroying.get_future().wait();
    const auto before_release = destruction.wait_for(100ms);
    release.set_value();
    expect(started == std::future_status::ready);
    expect(before_release == std::future_status::timeout);
    expect(destruction.wait_for(5s) == std::future_status::ready) << fatal;
    destruction.get();
    expect(weak.expired());
    dispatcher->terminate();
  };

  "factory and destruction do not wait for unrelated dispatcher work"_test = [] {
    using namespace std::chrono_literals;
    using monitor = pqrs::osx::json_file_monitor;
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    {
      test_dispatcher_client blocker(dispatcher);
      std::promise<void> entered, release;
      auto released = release.get_future().share();
      expect(blocker.enqueue_to_dispatcher([&] {
        entered.set_value();
        released.wait();
      }));
      expect(entered.get_future().wait_for(5s) == std::future_status::ready) << fatal;
      auto lifecycle = std::async(std::launch::async, [&] {
        auto result = monitor::make({
            .dispatcher = dispatcher,
            .parameters = {.files = {"tmp/pending_startup.json"}},
            .handlers = {.json_file_changed = [](const auto&,
                                                 const auto&) {
              expect(false);
            }},
        });
        expect(result.has_value()) << fatal;
      });
      const auto before_release = lifecycle.wait_for(2s);
      release.set_value();
      expect(before_release == std::future_status::ready);
      lifecycle.get();
    }
    dispatcher->terminate();
  };

  "make rejects an expired or terminated dispatcher and releases handlers"_test = [] {
    using monitor = pqrs::osx::json_file_monitor;
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    dispatcher->terminate();
    for (bool expired : {false,
                         true}) {
      if (expired) {
        dispatcher.reset();
      }
      auto capture = std::make_shared<int>(42);
      std::weak_ptr<int> weak = capture;
      auto result = monitor::make({
          .dispatcher = dispatcher,
          .handlers = {.json_file_changed = [capture](const auto&,
                                                      const auto&) {
            expect(false);
          }},
      });
      capture.reset();
      expect(!result.has_value()) << fatal;
      expect(result.error() == monitor::make_error::dispatcher_unavailable);
      expect(weak.expired());
    }
  };

  "file size limits are installed before the initial notification"_test = [] {
    using namespace std::chrono_literals;
    using monitor = pqrs::osx::json_file_monitor;
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    std::filesystem::create_directories("tmp");
    std::ofstream("tmp/size_limit.json") << "[1,2,3]";
    for (size_t limit : {3,
                         7}) {
      std::promise<std::shared_ptr<nlohmann::json>> delivered;
      auto result = monitor::make({
          .dispatcher = dispatcher,
          .parameters = {.files = {"tmp/size_limit.json"},
                         .max_file_size = limit},
          .handlers = {
              .json_file_changed = [&](const auto&,
                                       const auto& json) {
                delivered.set_value(json);
              },
              .json_error_occurred = [](const auto&,
                                        const auto&) {
                expect(false);
              },
          },
      });
      expect(result.has_value()) << fatal;
      auto instance = std::move(*result);
      auto notification = delivered.get_future();
      expect(notification.wait_for(5s) == std::future_status::ready) << fatal;
      auto json = notification.get();
      if (limit == 3) {
        expect(!json);
      } else {
        expect(json && *json == nlohmann::json::array({1,
                                                       2,
                                                       3}));
      }
    }
    dispatcher->terminate();
  };

  "a handler can enqueue destruction after returning"_test = [] {
    using namespace std::chrono_literals;
    using monitor = pqrs::osx::json_file_monitor;
    auto source = std::make_shared<pqrs::dispatcher::hardware_time_source>();
    auto dispatcher = std::make_shared<pqrs::dispatcher::dispatcher>(source);
    std::filesystem::create_directories("tmp");
    std::ofstream("tmp/deferred_destruction.json") << "{}";
    std::unique_ptr<monitor> instance;
    std::promise<void> destroyed;
    run_on_dispatcher(dispatcher, [&] {
      auto result = monitor::make({
          .dispatcher = dispatcher,
          .parameters = {.files = {"tmp/deferred_destruction.json"}},
          .handlers = {.json_file_changed = [&](const auto&,
                                                const auto&) {
            expect(instance->enqueue_to_dispatcher([&] {
              instance.reset();
              destroyed.set_value();
            }));
          }},
      });
      expect(result.has_value()) << fatal;
      instance = std::move(*result);
    });
    expect(destroyed.get_future().wait_for(5s) == std::future_status::ready) << fatal;
    expect(!instance);
    dispatcher->terminate();
  };

  return 0;
}
