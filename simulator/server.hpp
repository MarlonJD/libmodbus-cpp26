// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <deque>
#include <modbus/modbus.hpp>
#include <mutex>
#include <string>
#include <thread>

namespace simulator
{
constexpr int capacity = 4096;
constexpr unsigned history_size = 200;

enum class area {
    holding,
    inputs,
    coils,
    discrete
};
enum class behavior {
    normal,
    busy,
    silent
};
enum class kind {
    info,
    read,
    write,
    warning
};

struct settings {
    bool serial = false;
    std::string endpoint = "127.0.0.1";
    int port_or_baud = 1502;
    int unit = 1;
};

struct entry {
    kind type;
    std::string time, title, detail;
};

struct status {
    unsigned clients = 0;
    unsigned long long requests = 0;
    unsigned long long errors = 0;
    bool failed = false;
    std::deque<entry> events;
};

class server {
  public:
    server();
    // Returns the bound TCP port (0 requests an ephemeral port) or the RTU baud rate.
    int start(const settings &config);
    void stop();
    void set_behavior(behavior mode);
    void reset();
    void set(area table, int address, int value);
    int get(area table, int address);
    void tick();
    status poll();
    void clear();

  private:
    void tcp(std::stop_token stop, const settings &config, modbus::listener &listener);
    void rtu(std::stop_token stop, modbus::context &line);
    bool process(modbus::context &client, bool serial);
    void record(kind type, std::string title, std::string detail);

    std::mutex mutex_;
    modbus::mapping data_{
        {capacity, capacity, capacity, capacity}
    };
    behavior mode_ = behavior::normal;
    status state_;
    // Destroy the worker before the data it accesses.
    std::jthread worker_;
};
} // namespace simulator
