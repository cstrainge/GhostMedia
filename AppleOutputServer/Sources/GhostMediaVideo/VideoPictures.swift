import CoreMedia
import CoreVideo
import Foundation

/// A time on the Mac's monotonic clock, in microseconds. Defaults to now.
public func hostMicroseconds(_ time: CMTime = CMClockGetTime(CMClockGetHostTimeClock())) -> UInt64 {
    UInt64(max(0, CMTimeConvertScale(time, timescale: 1_000_000, method: .roundTowardZero).value))
}

/// A black picture in the encoder's own format.
public func blackPicture(_ profile: VideoProfile) throws -> CVPixelBuffer {
    var buffer: CVPixelBuffer?
    let status = CVPixelBufferCreate(
        nil, profile.width, profile.height, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
        [kCVPixelBufferIOSurfacePropertiesKey: [:]] as CFDictionary, &buffer
    )
    guard let buffer else { throw VideoEncoderError(operation: "black picture", status: status) }
    CVPixelBufferLockBaseAddress(buffer, [])
    defer { CVPixelBufferUnlockBaseAddress(buffer, []) }
    for (plane, value) in [(0, Int32(16)), (1, 128)] {
        memset(
            CVPixelBufferGetBaseAddressOfPlane(buffer, plane)!, value,
            CVPixelBufferGetBytesPerRowOfPlane(buffer, plane)
                * CVPixelBufferGetHeightOfPlane(buffer, plane)
        )
    }
    CVBufferSetAttachment(
        buffer, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, .shouldPropagate
    )
    return buffer
}
