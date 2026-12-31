#pragma once

// pqrs::osx::json_file_monitor v4.2.0

// (C) Copyright Takayama Fumihiko 2019.
// Distributed under the Boost Software License, Version 1.0.
// (See https://www.boost.org/LICENSE_1_0.txt)

#include <exception>
#include <expected>
#include <functional>
#include <iterator>
#include <memory>
#include <nlohmann/json.hpp>
#include <pqrs/dispatcher.hpp>
#include <pqrs/osx/file_monitor.hpp>
#include <string>
#include <utility>

namespace pqrs::osx {
class json_file_monitor final : public dispatcher::dispatcher_client {
private:
  // Keep the guard first so member initialization failures also detach.
  pqrs::dispatcher::dispatcher_client_constructor_exception_guard dispatcher_client_constructor_exception_guard_{*this};

public:
  struct handlers final {
    std::function<void(const std::string& changed_file_path,
                       std::shared_ptr<nlohmann::json> json)>
        json_file_changed;
    std::function<void(const std::string& message)> error_occurred;
    std::function<void(const std::string& file_path,
                       const std::string& message)>
        json_error_occurred;
  };

  using make_error = file_monitor::make_error;

  [[nodiscard]] static const char* make_error_message(make_error error) noexcept {
    return file_monitor::make_error_message(error);
  }

  struct make_parameters final {
    // Keep this dispatcher alive until monitor destruction finishes.
    std::weak_ptr<pqrs::dispatcher::dispatcher> dispatcher;
    file_monitor::parameters parameters{};
    json_file_monitor::handlers handlers{};
  };

  // Install one handler group and automatically start monitoring. Handlers
  // run on the dispatcher and may run before make returns. Create and assign
  // on the dispatcher if a handler references the owning variable. Omitted
  // handlers are ignored. Handlers must not throw or destroy this monitor
  // directly; enqueue destruction after they return.
  // Return the underlying file monitor's setup failures here. Later monitoring
  // and JSON parsing errors remain asynchronous notifications. Unavailable
  // files are reported as a null JSON pointer. Allocation failures may throw.
  [[nodiscard]] static std::expected<std::unique_ptr<json_file_monitor>, make_error> make(make_parameters parameters) {
    auto dispatcher = parameters.dispatcher.lock();
    if (!dispatcher) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto result = std::unique_ptr<json_file_monitor>(new json_file_monitor(dispatcher,
                                                                           std::move(parameters.handlers)));
    if (!result->attached()) {
      return std::unexpected(make_error::dispatcher_unavailable);
    }
    auto child = file_monitor::make({
        .dispatcher = dispatcher,
        .parameters = std::move(parameters.parameters),
        .handlers = {
            .file_changed = [state = result.get()](const std::string& file_path,
                                                   file_monitor::file_body_ptr body) {
              state->handle_file_changed(file_path,
                                         body);
            },
            .error_occurred = [state = result.get()](const std::string& message) {
              state->notify<&handlers::error_occurred>(message);
            },
        },
    });
    if (!child) {
      return std::unexpected(child.error());
    }
    result->file_monitor_ = std::move(*child);
    return result;
  }

  json_file_monitor(const json_file_monitor&) = delete;

  // Discard queued work and wait for child callbacks and native cleanup.
  // Destroy the monitor before terminating its dispatcher.
  ~json_file_monitor() override {
    detach_from_dispatcher();
    // Finish child callbacks before releasing their forwarding target.
    file_monitor_.reset();
  }

private:
  json_file_monitor(std::weak_ptr<dispatcher::dispatcher> weak_dispatcher, handlers callbacks)
      : dispatcher_client(weak_dispatcher),
        callbacks_(std::move(callbacks)) {
    dispatcher_client_constructor_exception_guard_.initialize();
  }

  template <auto Member, typename... Args>
  void notify(const Args&... args) {
    if (const auto& callback = callbacks_.*Member) {
      callback(args...);
    }
  }

  void handle_file_changed(const std::string& file_path, const file_monitor::file_body_ptr& body) {
    std::shared_ptr<nlohmann::json> json;
    if (body) {
      try {
        json = std::make_shared<nlohmann::json>(nlohmann::json::parse(std::begin(*body),
                                                                      std::end(*body)));
      } catch (const std::exception& e) {
        const std::string message(e.what());
        notify<&handlers::json_error_occurred>(file_path,
                                               message);
        return;
      }
    }

    notify<&handlers::json_file_changed>(file_path,
                                         json);
  }

  const handlers callbacks_;

  std::unique_ptr<file_monitor> file_monitor_;
};
} // namespace pqrs::osx
