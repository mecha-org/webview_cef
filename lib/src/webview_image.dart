import 'dart:typed_data';

/// An image downloaded by [WebViewController.downloadImage], as PNG.
class WebviewImage {
  /// The PNG data.
  final Uint8List png;

  /// Size in pixels.
  final int width;
  final int height;

  const WebviewImage({
    required this.png,
    required this.width,
    required this.height,
  });

  @override
  String toString() => 'WebviewImage(${width}x$height, ${png.length} bytes)';
}
