#pragma once

// pqrs::osx::json_file_monitor v3.0.0

// (C) Copyright Takayama Fumihiko 2019.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <exception>
#include <functional>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <pqrs/osx/file_monitor.hpp>
#include <pqrs/signal_slot/scoped_connection.hpp>
#include <pqrs/signal_slot/signal.hpp>
#include <string>
#include <utility>
#include <variant>

namespace pqrs::osx {
class json_file_monitor final : public dispatcher::extra::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::extra::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    std::function<void(const std::string& changed_file_path, std::shared_ptr<nlohmann::json> json)> json_file_changed{};
    std::function<void(const std::string& message)> error_occurred{};
    std::function<void(const std::string& file_path, const std::string& message)> json_error_occurred{};
  };

  // Omitted handlers are ignored. Handlers run on the dispatcher thread.
  // Callbacks must not let exceptions escape. A thrown exception propagates
  // to the dispatcher and terminates the process with its default settings.
  // Lvalues are copied. Rvalues are cleared when their handlers are taken.
  // Keep the connection while notifications are needed and reset or destroy
  // it outside its callbacks. Destroy the monitor outside its callbacks too.
  [[nodiscard]] signal_slot::scoped_connection connect(const handlers& callbacks) {
    return connect(handlers(callbacks));
  }

  [[nodiscard]] signal_slot::scoped_connection connect(handlers&& callbacks) {
    if (!callbacks.json_file_changed &&
        !callbacks.error_occurred &&
        !callbacks.json_error_occurred) {
      return {};
    }

    handlers stored;
    stored.json_file_changed.swap(callbacks.json_file_changed);
    stored.error_occurred.swap(callbacks.error_occurred);
    stored.json_error_occurred.swap(callbacks.json_error_occurred);
    return notifications_.connect([callbacks = std::move(stored)](const notification& event) {
      std::visit(
          [&](const auto& payload) {
            payload.deliver(callbacks);
          },
          event);
    });
  }

  json_file_monitor(std::weak_ptr<dispatcher::dispatcher> weak_dispatcher,
                    const file_monitor::parameters& parameters)
      : dispatcher_client(weak_dispatcher) {
    dispatcher_client_constructor_exception_guard_.initialize(
        [&] {
          file_monitor_ = std::make_unique<file_monitor>(weak_dispatcher,
                                                         parameters);

          file_monitor_connection_ = file_monitor_->connect({
              .file_changed = [this](const std::string& file_path, file_monitor::file_body_ptr body) {
                handle_file_changed(file_path, body);
              },
              .error_occurred = [this](const std::string& message) {
                notifications_(error_notification{message});
              },
          });
        });
  }

  ~json_file_monitor() override {
    detach_from_dispatcher();

    // Disconnect and wait for callbacks from the underlying monitor before
    // destroying it or the signal they forward to.
    file_monitor_connection_.reset();
    file_monitor_.reset();
  }

  void async_start() {
    file_monitor_->async_start();
  }

private:
  struct json_change_notification {
    const std::string& path;
    const std::shared_ptr<nlohmann::json>& json;

    void deliver(const handlers& callbacks) const {
      if (callbacks.json_file_changed) {
        callbacks.json_file_changed(path, json);
      }
    }
  };

  struct error_notification {
    const std::string& message;

    void deliver(const handlers& callbacks) const {
      if (callbacks.error_occurred) {
        callbacks.error_occurred(message);
      }
    }
  };

  struct json_error_notification {
    const std::string& path;
    const std::string& message;

    void deliver(const handlers& callbacks) const {
      if (callbacks.json_error_occurred) {
        callbacks.json_error_occurred(path, message);
      }
    }
  };

  void handle_file_changed(const std::string& file_path, const file_monitor::file_body_ptr& body) {
    std::shared_ptr<nlohmann::json> json;
    if (body) {
      try {
        json = std::make_shared<nlohmann::json>(nlohmann::json::parse(std::begin(*body), std::end(*body)));
      } catch (const std::exception& e) {
        const std::string message(e.what());
        notifications_(json_error_notification{file_path, message});
        return;
      }
    }

    notifications_(json_change_notification{file_path, json});
  }

  // Notifications borrow their values for synchronous delivery on the dispatcher.
  using notification = std::variant<json_change_notification, error_notification, json_error_notification>;
  signal_slot::signal<void(const notification&)> notifications_;

  std::unique_ptr<file_monitor> file_monitor_;
  signal_slot::scoped_connection file_monitor_connection_;
};
} // namespace pqrs::osx
