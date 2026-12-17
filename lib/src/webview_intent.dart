/// A page navigated to an Android `intent:` URL, as sites do to open their
/// app (see https://developer.chrome.com/docs/android/intents). The
/// navigation itself was cancelled: the host either opens the app or loads
/// [fallbackUrl].
class WebviewIntentRequest {
  /// The full `intent:` URL.
  final String url;

  /// The Android package the site asks for, e.g.
  /// `com.google.android.apps.maps`; empty when the URL names none.
  final String package;

  /// The web page to show instead: the URL's `S.browser_fallback_url`, else
  /// its own address when that is http(s). Empty when there is none. Always
  /// an http or https URL.
  final String fallbackUrl;

  /// Whether a tap or click started the navigation. Like Chrome, only offer
  /// to open an app when it did; pages also redirect to intents on load.
  final bool userGesture;

  const WebviewIntentRequest({
    required this.url,
    required this.package,
    required this.fallbackUrl,
    required this.userGesture,
  });

  @override
  String toString() =>
      'WebviewIntentRequest(package: $package, fallbackUrl: $fallbackUrl, '
      'userGesture: $userGesture)';
}
