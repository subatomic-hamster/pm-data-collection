#pragma once

#include <boost/json.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace pmdata::net {

struct HttpResponse {
  long status = 0;
  std::string body;
  std::int64_t elapsed_ns = 0;
};

using QueryParams = std::vector<std::pair<std::string, std::string>>;

// Blocking HTTPS client (libcurl). Used for discovery, metadata, snapshots and
// reconciliation -- never on the WebSocket ingest path.
class HttpClient {
 public:
  explicit HttpClient(std::string user_agent, std::chrono::seconds timeout = std::chrono::seconds(20));
  ~HttpClient();
  HttpClient(const HttpClient&) = delete;
  HttpClient& operator=(const HttpClient&) = delete;

  // Retries transient failures (connection errors, 429, 5xx) with exponential
  // backoff plus jitter. Returns nullopt only when every attempt failed.
  std::optional<HttpResponse> get(const std::string& url, const QueryParams& params = {},
                                  int max_attempts = 3);

  std::optional<boost::json::value> get_json(const std::string& url, const QueryParams& params = {},
                                             int max_attempts = 3);

  // Per-thread: one client is shared by several REST worker threads, and an
  // error string is only ever meaningful to the caller that saw the failure.
  const std::string& last_error() const;

 private:
  static std::string& error_slot();

  std::string user_agent_;
  std::chrono::seconds timeout_;
};

std::string url_encode(std::string_view s);

}  // namespace pmdata::net
