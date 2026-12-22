import CoreGraphics
import Testing

@testable import GhostMediaInput

struct PointerPictureTests {
    private func picture(dot alpha: CGFloat) throws -> CGImage {
        let context = try #require(
            CGContext(
                data: nil, width: 16, height: 16, bitsPerComponent: 8, bytesPerRow: 0,
                space: CGColorSpaceCreateDeviceRGB(),
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue))
        context.setFillColor(red: 0, green: 0, blue: 0, alpha: alpha)
        context.fill(CGRect(x: 15, y: 15, width: 1, height: 1))
        return try #require(context.makeImage())
    }

    @Test func onlyAFullyTransparentPictureIsEmpty() throws {
        #expect(PointerPicture.isEmpty(try picture(dot: 0)))
        #expect(!PointerPicture.isEmpty(try picture(dot: 1)))
        #expect(!PointerPicture.isEmpty(try picture(dot: 0.1)))
    }
}
