#include "net/http.h"

#include <curl/curl.h>

#include <mutex>
#include <random>
#include <thread>

#include "core/clock.h"
#include "core/log.h"

namespace pmdata::net {
namespace {

std::once_flag g_curl_init;

void ensure_curl_initialised() {
  std::call_once(g_curl_init, [] { ::curl_global_init(CURL_GLOBAL_DEFAULT); });
}

std::size_t write_body(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
  auto* out = static_cast<std::string*>(userdata);
  out->append(ptr, size * nmemb);
  return size * nmemb;
}

std::int64_t jittered_backoff_ms(int attempt) {
  static thread_local std::mt19937 rng{std::random_device{}()};
  const std::int64_t base = 250LL << std::min(attempt, 5);
  std::uniform_int_distribution<std::int64_t> jitter(0, base / 2);
  return base + jitter(rng);
}

}  // namespace

std::string url_encode(std::string_view s) {
  ensure_curl_initialised();
  CURL* curl = ::curl_easy_init();
  char* encoded = ::curl_easy_escape(curl, s.data(), static_cast<int>(s.size()));
  std::string out = encoded != nullptr ? encoded : std::string();
  ::curl_free(encoded);
  ::curl_easy_cleanup(curl);
  return out;
}

HttpClient::HttpClient(std::string user_agent, std::chrono::seconds timeout)
    : user_agent_(std::move(user_agent)), timeout_(timeout) {
  ensure_curl_initialised();
}

HttpClient::~HttpClient() = default;

std::string& HttpClient::error_slot() {
  static thread_local std::string error;
  return error;
}

const std::string& HttpClient::last_error() const { return error_slot(); }

std::optional<HttpResponse> HttpClient::get(const std::string& url, const QueryParams& params,
                                            int max_attempts) {
  std::string full = url;
  if (!params.empty()) {
    full += (url.find('?') == std::string::npos) ? '?' : '&';
    bool first = true;
    for (const auto& [k, v] : params) {
      if (!first) full += '&';
      first = false;
      full += url_encode(k);
      full += '=';
      full += url_encode(v);
    }
  }

  for (int attempt = 0; attempt < max_attempts; ++attempt) {
    if (attempt > 0) {
      const auto delay = jittered_backoff_ms(attempt - 1);
      log_debug("http_retry", {{"url", full}, {"attempt", attempt}, {"delay_ms", delay}});
      std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    }

    CURL* curl = ::curl_easy_init();
    if (curl == nullptr) {
      error_slot() = "curl_easy_init failed";
      continue;
    }

    HttpResponse response;
    const std::int64_t start = mono_now_ns();
    ::curl_easy_setopt(curl, CURLOPT_URL, full.c_str());
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, user_agent_.c_str());
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_body);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response.body);
    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    ::curl_easy_setopt(curl, CURLOPT_TIMEOUT, static_cast<long>(timeout_.count()));
    ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    ::curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    ::curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    ::curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
    ::curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

    const CURLcode rc = ::curl_easy_perform(curl);
    ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);
    ::curl_easy_cleanup(curl);
    response.elapsed_ns = mono_now_ns() - start;

    if (rc != CURLE_OK) {
      error_slot() = ::curl_easy_strerror(rc);
      continue;
    }
    if (response.status == 429 || response.status >= 500) {
      error_slot() = "http status " + std::to_string(response.status);
      continue;
    }
    return response;
  }

  log_warn("http_request_failed", {{"url", full}, {"error", error_slot()}});
  return std::nullopt;
}

std::optional<boost::json::value> HttpClient::get_json(const std::string& url,
                                                       const QueryParams& params, int max_attempts) {
  const auto response = get(url, params, max_attempts);
  if (!response) return std::nullopt;
  if (response->status != 200) {
    error_slot() = "http status " + std::to_string(response->status);
    return std::nullopt;
  }
  boost::system::error_code ec;
  auto value = boost::json::parse(response->body, ec);
  if (ec) {
    error_slot() = "json parse: " + ec.message();
    return std::nullopt;
  }
  return value;
}

}  // namespace pmdata::net
