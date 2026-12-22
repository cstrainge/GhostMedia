import CoreMedia
import CoreVideo
import Foundation
import VideoToolbox

public struct VideoProfile: Equatable, Sendable {
    public let width: Int
    public let height: Int
    public let framesPerSecond: Int
    public let bitsPerSecond: Int

    public static let hd720 = VideoProfile(
        width: 1_280, height: 720, framesPerSecond: 30, bitsPerSecond: 4_000_000
    )
    public static let hd1080 = VideoProfile(
        width: 1_920, height: 1_080, framesPerSecond: 30, bitsPerSecond: 8_000_000
    )
}

/// One H.264 picture as Annex B. A keyframe starts with its SPS and PPS.
public struct EncodedVideoFrame: Sendable {
    public let isKeyframe: Bool
    public let captureMicroseconds: UInt64
    public let annexB: Data
}

public struct VideoEncoderError: Error, Equatable, Sendable {
    public let operation: String
    public let status: OSStatus
}

/// Encodes camera pictures at a fixed size: low latency, no B-frames, BT.709 video range.
/// Skip a picture before encoding to drop it safely. After losing an encoded one, call
/// `requestKeyframe`.
public final class VideoEncoder: @unchecked Sendable {
    /// The protocol's limit for one frame.
    public static let maximumFrameBytes = 1 << 20
    static let keyframeIntervalSeconds = 10

    private let profile: VideoProfile
    private let onFrame: @Sendable (EncodedVideoFrame?) -> Void
    private let session: VTCompressionSession
    private let scaler: VTPixelTransferSession
    private let lock = NSLock()
    private var needsKeyframe = true  // Guarded by lock.

    /// `onFrame` runs on a VideoToolbox thread, in capture order, once for each picture. It
    /// gets nil for a picture that produced no frame.
    public init(
        profile: VideoProfile, onFrame: @escaping @Sendable (EncodedVideoFrame?) -> Void
    ) throws {
        self.profile = profile
        self.onFrame = onFrame
        var session: VTCompressionSession?
        try check("create encoder", VTCompressionSessionCreate(
            allocator: nil, width: Int32(profile.width), height: Int32(profile.height),
            codecType: kCMVideoCodecType_H264,
            encoderSpecification: [
                kVTVideoEncoderSpecification_EnableLowLatencyRateControl: true,
            ] as CFDictionary,
            imageBufferAttributes: nil, compressedDataAllocator: nil, outputCallback: nil,
            refcon: nil, compressionSessionOut: &session
        ))
        self.session = session!
        var scaler: VTPixelTransferSession?
        try check("create scaler", VTPixelTransferSessionCreate(
            allocator: nil, pixelTransferSessionOut: &scaler
        ))
        self.scaler = scaler!

        let settings: [(CFString, Any)] = [
            (kVTCompressionPropertyKey_RealTime, true),
            (kVTCompressionPropertyKey_AllowFrameReordering, false),
            (kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_H264_High_AutoLevel),
            (kVTCompressionPropertyKey_AverageBitRate, profile.bitsPerSecond),
            (kVTCompressionPropertyKey_ExpectedFrameRate, profile.framesPerSecond),
            (kVTCompressionPropertyKey_MaxKeyFrameInterval,
             profile.framesPerSecond * Self.keyframeIntervalSeconds),
            (kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_709_2),
            (kVTCompressionPropertyKey_TransferFunction,
             kCVImageBufferTransferFunction_ITU_R_709_2),
            (kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_709_2),
        ]
        for (key, value) in settings {
            try check(key as String, VTSessionSetProperty(
                self.session, key: key, value: value as CFTypeRef
            ))
        }
        for (key, value) in [
            (kVTPixelTransferPropertyKey_ScalingMode, kVTScalingMode_Letterbox),
            (kVTPixelTransferPropertyKey_DestinationColorPrimaries,
             kCVImageBufferColorPrimaries_ITU_R_709_2),
            (kVTPixelTransferPropertyKey_DestinationTransferFunction,
             kCVImageBufferTransferFunction_ITU_R_709_2),
            (kVTPixelTransferPropertyKey_DestinationYCbCrMatrix,
             kCVImageBufferYCbCrMatrix_ITU_R_709_2),
        ] {
            try check(key as String, VTSessionSetProperty(self.scaler, key: key, value: value))
        }
        try check("prepare encoder", VTCompressionSessionPrepareToEncodeFrames(self.session))
    }

    deinit {
        VTCompressionSessionInvalidate(session)
        VTPixelTransferSessionInvalidate(scaler)
    }

    /// Makes the next encoded picture a keyframe.
    public func requestKeyframe() { lock.withLock { needsKeyframe = true } }

    /// Call from one thread at a time, with increasing times. A picture of another shape is
    /// scaled to fit, with black bars.
    public func encode(_ picture: CVPixelBuffer, captureMicroseconds: UInt64) throws {
        let fitted = try fit(picture)
        let isKeyframe = lock.withLock {
            defer { needsKeyframe = false }
            return needsKeyframe
        }
        let status = VTCompressionSessionEncodeFrame(
            session, imageBuffer: fitted,
            presentationTimeStamp: CMTime(value: Int64(captureMicroseconds), timescale: 1_000_000),
            duration: .invalid,
            frameProperties: isKeyframe
                ? [kVTEncodeFrameOptionKey_ForceKeyFrame: true] as CFDictionary : nil,
            infoFlagsOut: nil
        ) { [weak self] status, info, sample in
            self?.finish(status, info, sample, captureMicroseconds)
        }
        if status != noErr { requestKeyframe() }
        try check("encode", status)
    }

    /// Waits until every picture given so far has reached `onFrame`.
    public func flush() {
        VTCompressionSessionCompleteFrames(session, untilPresentationTimeStamp: .invalid)
    }

    private func fit(_ picture: CVPixelBuffer) throws -> CVPixelBuffer {
        if CVPixelBufferGetWidth(picture) == profile.width,
           CVPixelBufferGetHeight(picture) == profile.height,
           CVPixelBufferGetPixelFormatType(picture)
            == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
           CVBufferCopyAttachment(picture, kCVImageBufferYCbCrMatrixKey, nil) as? String
            == kCVImageBufferYCbCrMatrix_ITU_R_709_2 as String {
            return picture
        }
        guard let pool = VTCompressionSessionGetPixelBufferPool(session) else {
            throw VideoEncoderError(operation: "picture pool", status: kVTInvalidSessionErr)
        }
        var fitted: CVPixelBuffer?
        try check("picture pool", CVPixelBufferPoolCreatePixelBuffer(nil, pool, &fitted))
        try check("scale", VTPixelTransferSessionTransferImage(scaler, from: picture, to: fitted!))
        return fitted!
    }

    private func finish(
        _ status: OSStatus, _ info: VTEncodeInfoFlags, _ sample: CMSampleBuffer?, _ time: UInt64
    ) {
        // Skipped to keep the bit rate, so no later picture refers to it.
        if status == noErr, info.contains(.frameDropped) { return onFrame(nil) }
        guard status == noErr, let sample, let frame = Self.annexB(sample, time),
              frame.annexB.count <= Self.maximumFrameBytes else {
            requestKeyframe()  // Later pictures may refer to this one.
            return onFrame(nil)
        }
        onFrame(frame)
    }

    /// Replaces each NAL unit's length with a start code.
    private static func annexB(_ sample: CMSampleBuffer, _ time: UInt64) -> EncodedVideoFrame? {
        guard let format = CMSampleBufferGetFormatDescription(sample),
              let block = CMSampleBufferGetDataBuffer(sample) else { return nil }
        var bytes = Data(count: CMBlockBufferGetDataLength(block))
        let size = bytes.count
        guard size > 0, bytes.withUnsafeMutableBytes({
            CMBlockBufferCopyDataBytes(
                block, atOffset: 0, dataLength: size, destination: $0.baseAddress!
            )
        }) == noErr else { return nil }

        let attachments = CMSampleBufferGetSampleAttachmentsArray(
            sample, createIfNecessary: false
        ) as? [[CFString: Any]]
        let isKeyframe = !(attachments?.first?[kCMSampleAttachmentKey_NotSync] as? Bool ?? false)
        let startCode = Data([0, 0, 0, 1])
        var output = Data(capacity: size + 128)
        var count = 0
        var lengthBytes: Int32 = 0
        func parameterSet(_ index: Int) -> Data? {
            var pointer: UnsafePointer<UInt8>?
            var length = 0
            guard CMVideoFormatDescriptionGetH264ParameterSetAtIndex(
                format, parameterSetIndex: index, parameterSetPointerOut: &pointer,
                parameterSetSizeOut: &length, parameterSetCountOut: &count,
                nalUnitHeaderLengthOut: &lengthBytes
            ) == noErr, let pointer else { return nil }
            return Data(bytes: pointer, count: length)
        }
        guard parameterSet(0) != nil, lengthBytes == 4 else { return nil }
        if isKeyframe {
            for index in 0..<count {
                guard let set = parameterSet(index) else { return nil }
                output += startCode + set
            }
        }
        var offset = 0
        while offset < size {
            guard size - offset > 4 else { return nil }
            let length = bytes[offset..<offset + 4].reduce(0) { $0 << 8 | Int($1) }
            offset += 4
            guard length > 0, length <= size - offset else { return nil }
            output += startCode
            output += bytes[offset..<offset + length]
            offset += length
        }
        return EncodedVideoFrame(isKeyframe: isKeyframe, captureMicroseconds: time, annexB: output)
    }
}

private func check(_ operation: String, _ status: OSStatus) throws {
    guard status == noErr else { throw VideoEncoderError(operation: operation, status: status) }
}
