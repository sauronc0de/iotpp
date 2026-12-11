#pragma once

#include "esp_err.h"
#include "dex_server.hpp"

esp_err_t start_monitor_poliwhirl_task();
esp_err_t restore_monitor_poliwhirl_config();
bool is_monitor_poliwhirl_peripheral(std::uint8_t id); // Any configured Poliwhirl instance.
dex::ProcessResult process_monitor_poliwhirl_request(const dex::Request &request, std::uint8_t *response, std::size_t capacity);
