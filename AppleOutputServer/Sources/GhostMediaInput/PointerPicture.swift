import AppKit

/// Games hide the pointer in two ways: they switch it off, or give it a picture with nothing
/// in it. Both mean that the game holds the pointer.
enum PointerPicture {
    static var isShown: Bool {
        autoreleasepool {
            // Whichever app set it. Without an answer, assume that it can be seen.
            guard let image = NSCursor.currentSystem?.image,
                let picture = image.cgImage(forProposedRect: nil, context: nil, hints: nil)
            else { return true }
            return !isEmpty(picture)
        }
    }

    /// Whether every pixel is fully transparent.
    static func isEmpty(_ picture: CGImage) -> Bool {
        let (width, height) = (picture.width, picture.height)
        var alpha = [UInt8](repeating: 0, count: width * height)
        let isDrawn = alpha.withUnsafeMutableBytes { bytes -> Bool in
            guard
                let context = CGContext(
                    data: bytes.baseAddress, width: width, height: height, bitsPerComponent: 8,
                    bytesPerRow: width, space: CGColorSpaceCreateDeviceGray(),
                    bitmapInfo: CGImageAlphaInfo.alphaOnly.rawValue)
            else { return false }
            context.draw(picture, in: CGRect(x: 0, y: 0, width: width, height: height))
            return true
        }
        return isDrawn && alpha.allSatisfy { $0 == 0 }
    }
}
