#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "api/http.h"

namespace eos::http {

using Handler = std::function<api::Response(const api::Request&)>;
struct Route {
  std::string pattern;  // regex on the path, e.g. "/rest/.*"
  Handler handler;
};

// Serves the routes through Drogon. Blocks until stop() is called from another thread.
// `listen` is "host:port" ("0.0.0.0:4540", "[::]:4540").
// `scratch_dir` is where Drogon may keep temporary upload files (it must be writable).
void run(const std::vector<Route>& routes, const std::string& listen, int threads, const std::string& scratch_dir);
void stop();

// Drogon's network layer (trantor) logs "FATAL ... no writing but write callback called"
// when a client resets the connection while a response is still being written (the
// socket reports hang-up and writable in the same poll). Nothing is wrong and the
// process keeps running, but the FATAL reads like a crash. run() keeps these lines at
// debug level and counts them; every other trantor line is printed as before.
bool is_client_gone_during_write(std::string_view trantor_line);
uint64_t client_gone_during_write_count();

}  // namespace eos::http
