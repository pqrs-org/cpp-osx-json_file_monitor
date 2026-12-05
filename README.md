[![Build Status](https://github.com/pqrs-org/cpp-osx-json_file_monitor/workflows/CI/badge.svg)](https://github.com/pqrs-org/cpp-osx-json_file_monitor/actions)
[![License](https://img.shields.io/badge/license-Boost%20Software%20License-blue.svg)](https://github.com/pqrs-org/cpp-osx-json_file_monitor/blob/main/LICENSE.md)

# cpp-osx-json_file_monitor

An extension of pqrs::osx::file_monitor for json.

## Requirements

cpp-osx-json_file_monitor depends the following classes.

- [json](https://github.com/nlohmann/json)
- [pqrs::osx::file_monitor](https://github.com/pqrs-org/cpp-osx-file_monitor)

## Install

Copy `include/pqrs` and `vendor/vendor/include` directories into your include directory.

## Refreshing vendored dependencies

Run the following command from the repository root.

```shell
make -C vendor update
```
