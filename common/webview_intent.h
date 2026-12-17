#ifndef WEBVIEW_CEF_WEBVIEW_INTENT_H_
#define WEBVIEW_CEF_WEBVIEW_INTENT_H_

#include <optional>
#include <string>
#include <string_view>

#include "include/cef_parser.h"

namespace webview_cef {

// An Android intent: URL, as sites send them to open their app:
//   intent://HOST/PATH#Intent;scheme=https;package=PKG;
//       S.browser_fallback_url=ENCODED_URL;end
// See https://developer.chrome.com/docs/android/intents.
struct IntentUrl {
  // The app the site asks for, e.g. com.google.android.apps.maps; may be
  // empty.
  std::string package;
  // The web page to show when no app opens the intent: the
  // S.browser_fallback_url, else the intent's own address when its scheme is
  // http or https. Empty when there is none.
  std::string fallback_url;
};

inline bool StartsWithIgnoreCase(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size()) {
    return false;
  }
  for (size_t i = 0; i < prefix.size(); ++i) {
    char c = text[i];
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
    if (c != prefix[i]) {
      return false;
    }
  }
  return true;
}

inline bool IsIntentUrl(std::string_view url) {
  return StartsWithIgnoreCase(url, "intent:");
}

// Only web pages are followed: never javascript:, data:, file: or another
// intent:.
inline bool IsWebUrl(const std::string& url) {
  CefURLParts parts;
  if (!CefParseURL(url, parts)) {
    return false;
  }
  const std::string scheme = CefString(&parts.scheme).ToString();
  return (scheme == "http" || scheme == "https") &&
         !CefString(&parts.host).empty();
}

// Parses an intent: URL. Returns nullopt when |url| is not one or has no
// #Intent;...;end part.
inline std::optional<IntentUrl> ParseIntentUrl(const std::string& url) {
  if (!IsIntentUrl(url)) {
    return std::nullopt;
  }
  constexpr std::string_view kBegin = "#Intent;";
  constexpr std::string_view kEnd = ";end";
  const size_t begin = url.find(kBegin);
  if (begin == std::string::npos) {
    return std::nullopt;
  }
  const size_t params_begin = begin + kBegin.size();
  const size_t end = url.find(kEnd, params_begin);
  if (end == std::string::npos) {
    return std::nullopt;
  }

  std::string scheme;
  std::string fallback;
  IntentUrl intent;
  // key=value pairs separated by ';'. Values are percent-encoded.
  size_t pos = params_begin;
  while (pos < end) {
    size_t next = url.find(';', pos);
    if (next == std::string::npos || next > end) {
      next = end;
    }
    const std::string param = url.substr(pos, next - pos);
    const size_t eq = param.find('=');
    if (eq != std::string::npos) {
      const std::string key = param.substr(0, eq);
      const std::string value =
          CefURIDecode(param.substr(eq + 1), /*convert_to_utf8=*/true,
                       static_cast<cef_uri_unescape_rule_t>(
                           UU_SPACES | UU_PATH_SEPARATORS |
                           UU_URL_SPECIAL_CHARS_EXCEPT_PATH_SEPARATORS))
              .ToString();
      if (key == "package") {
        intent.package = value;
      } else if (key == "scheme") {
        scheme = value;
      } else if (key == "S.browser_fallback_url") {
        fallback = value;
      }
    }
    pos = next + 1;
  }

  if (IsWebUrl(fallback)) {
    intent.fallback_url = fallback;
  } else if (scheme == "http" || scheme == "https") {
    // intent://HOST/PATH with scheme=https is https://HOST/PATH.
    const std::string address =
        scheme + ":" + url.substr(std::string_view("intent:").size(),
                                  begin - std::string_view("intent:").size());
    if (IsWebUrl(address)) {
      intent.fallback_url = address;
    }
  }
  return intent;
}

}  // namespace webview_cef

#endif  // WEBVIEW_CEF_WEBVIEW_INTENT_H_
