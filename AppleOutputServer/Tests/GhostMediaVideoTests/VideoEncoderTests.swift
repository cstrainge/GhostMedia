import CoreMedia
import CoreVideo
import Foundation
import Testing
import VideoToolbox

@testable import GhostMediaVideo

private final class Frames: @unchecked Sendable {
    private let lock = NSLock()
    private var values: [EncodedVideoFrame] = []
    func add(_ frame: EncodedVideoFrame?) { lock.withLock { frame.map { values.append($0) } } }
    var all: [EncodedVideoFrame] { lock.withLock { values } }
}

/// An even picture whose brightness says which one it is.
private func picture(_ width: Int, _ height: Int, luma: UInt8) -> CVPixelBuffer {
    var buffer: CVPixelBuffer?
    CVPixelBufferCreate(nil, width, height, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
        [kCVPixelBufferIOSurfacePropertiesKey: [:]] as CFDictionary, &buffer)
    CVPixelBufferLockBaseAddress(buffer!, [])
    for (plane, value) in [(0, luma), (1, 128)] {
        memset(CVPixelBufferGetBaseAddressOfPlane(buffer!, plane)!, Int32(value),
            CVPixelBufferGetBytesPerRowOfPlane(buffer!, plane)
                * CVPixelBufferGetHeightOfPlane(buffer!, plane))
    }
    CVPixelBufferUnlockBaseAddress(buffer!, [])
    CVBufferSetAttachment(buffer!, kCVImageBufferYCbCrMatrixKey,
        kCVImageBufferYCbCrMatrix_ITU_R_709_2, .shouldPropagate)
    return buffer!
}

private func units(_ annexB: Data) -> [Data] {
    var starts: [Int] = []
    let bytes = [UInt8](annexB)
    var i = 0
    while i + 4 <= bytes.count {
        if bytes[i] == 0, bytes[i + 1] == 0, bytes[i + 2] == 0, bytes[i + 3] == 1 {
            starts.append(i)
            i += 4
        } else { i += 1 }
    }
    return starts.enumerated().map { n, start in
        Data(bytes[(start + 4)..<(n + 1 < starts.count ? starts[n + 1] : bytes.count)])
    }
}

/// Decodes frames with nothing but their Annex B bytes, as Windows will.
private final class Decoder {
    private var format: CMVideoFormatDescription?
    private var session: VTDecompressionSession?

    /// Brightness at each point, or nil if the frame can't be decoded.
    func luma(_ frame: EncodedVideoFrame, at points: [(x: Int, y: Int)]) throws -> [Int]? {
        let all = units(frame.annexB)
        if frame.isKeyframe {
            let sets = all.filter { [7, 8].contains($0[0] & 0x1f) }.map { [UInt8]($0) }
            try #require(sets.count == 2)
            sets[0].withUnsafeBufferPointer { sps in
                sets[1].withUnsafeBufferPointer { pps in
                    _ = CMVideoFormatDescriptionCreateFromH264ParameterSets(
                        allocator: nil, parameterSetCount: 2,
                        parameterSetPointers: [sps.baseAddress!, pps.baseAddress!],
                        parameterSetSizes: [sps.count, pps.count], nalUnitHeaderLength: 4,
                        formatDescriptionOut: &format)
                }
            }
            VTDecompressionSessionCreate(allocator: nil, formatDescription: try #require(format),
                decoderSpecification: nil, imageBufferAttributes: [
                    kCVPixelBufferPixelFormatTypeKey:
                        kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                ] as CFDictionary, outputCallback: nil, decompressionSessionOut: &session)
        }
        var data = Data()
        for unit in all where ![7, 8].contains(unit[0] & 0x1f) {
            withUnsafeBytes(of: UInt32(unit.count).bigEndian) { data.append(contentsOf: $0) }
            data += unit
        }
        var block: CMBlockBuffer?
        CMBlockBufferCreateWithMemoryBlock(allocator: nil, memoryBlock: nil,
            blockLength: data.count, blockAllocator: nil, customBlockSource: nil, offsetToData: 0,
            dataLength: data.count, flags: 0, blockBufferOut: &block)
        _ = data.withUnsafeBytes {
            CMBlockBufferReplaceDataBytes(with: $0.baseAddress!, blockBuffer: block!,
                offsetIntoDestination: 0, dataLength: data.count)
        }
        var sample: CMSampleBuffer?
        var size = data.count
        CMSampleBufferCreateReady(allocator: nil, dataBuffer: block, formatDescription: format,
            sampleCount: 1, sampleTimingEntryCount: 0, sampleTimingArray: nil,
            sampleSizeEntryCount: 1, sampleSizeArray: &size, sampleBufferOut: &sample)
        let result = Result()
        VTDecompressionSessionDecodeFrame(try #require(session), sampleBuffer: try #require(sample),
            flags: [], infoFlagsOut: nil) { status, _, image, _, _ in
            guard status == noErr, let image else { return }
            CVPixelBufferLockBaseAddress(image, .readOnly)
            defer { CVPixelBufferUnlockBaseAddress(image, .readOnly) }
            let base = CVPixelBufferGetBaseAddressOfPlane(image, 0)!
                .assumingMemoryBound(to: UInt8.self)
            let row = CVPixelBufferGetBytesPerRowOfPlane(image, 0)
            result.size = (CVPixelBufferGetWidth(image), CVPixelBufferGetHeight(image))
            result.values = points.map { Int(base[$0.y * row + $0.x]) }
        }
        VTDecompressionSessionWaitForAsynchronousFrames(session!)
        size = 0
        lastSize = result.size
        return result.values
    }
    private(set) var lastSize = (0, 0)

    private final class Result: @unchecked Sendable {
        var values: [Int]?
        var size = (0, 0)
    }
}

@Test(arguments: [VideoProfile.hd720, .hd1080])
func framesDecodeFromTheirBytesAlone(_ profile: VideoProfile) throws {
    let frames = Frames()
    let encoder = try VideoEncoder(profile: profile) { frames.add($0) }
    // Every third picture is dropped before encoding, which needs no keyframe.
    let sent = (0..<30).filter { $0 % 3 != 2 }
    for i in sent {
        try encoder.encode(picture(profile.width, profile.height, luma: UInt8(40 + i * 6)),
            captureMicroseconds: UInt64(i) * 33_333)
    }
    encoder.flush()
    #expect(frames.all.map(\.captureMicroseconds) == sent.map { UInt64($0) * 33_333 })
    #expect(frames.all.map(\.isKeyframe) == sent.map { $0 == 0 })
    // Setup data on every keyframe, one slice, and nothing else.
    for frame in frames.all {
        #expect(units(frame.annexB).map { $0[0] & 0x1f } == (frame.isKeyframe ? [7, 8, 5] : [1]))
    }
    let decoder = Decoder()
    for (i, frame) in zip(sent, frames.all) {
        let center = try #require(try decoder.luma(frame, at: [(profile.width / 2, 300)]))[0]
        #expect(abs(center - (40 + i * 6)) <= 6, "picture \(i) decoded as \(center)")
        #expect(decoder.lastSize == (profile.width, profile.height))
    }
}

@Test
func aRequestedKeyframeStartsAFreshDecoder() throws {
    let frames = Frames()
    let encoder = try VideoEncoder(profile: .hd720) { frames.add($0) }
    for i in 0..<10 {
        if i == 6 { encoder.requestKeyframe() }
        try encoder.encode(picture(1_280, 720, luma: UInt8(50 + i * 10)),
            captureMicroseconds: UInt64(i) * 33_333)
    }
    encoder.flush()
    let all = frames.all
    #expect(all.map(\.isKeyframe) == (0..<10).map { $0 == 0 || $0 == 6 })
    let decoder = Decoder()
    for i in 6..<10 {
        let value = try #require(try decoder.luma(all[i], at: [(640, 360)]))[0]
        #expect(abs(value - (50 + i * 10)) <= 6)
    }
}

@Test
func anotherShapeIsLetterboxedToTheFixedSize() throws {
    let frames = Frames()
    let encoder = try VideoEncoder(profile: .hd720) { frames.add($0) }
    try encoder.encode(picture(1_280, 720, luma: 180), captureMicroseconds: 0)
    try encoder.encode(picture(640, 480, luma: 180), captureMicroseconds: 33_333)  // 4:3
    encoder.flush()
    let decoder = Decoder()
    #expect(frames.all.count == 2)
    _ = try decoder.luma(frames.all[0], at: [])
    let values = try #require(
        try decoder.luma(frames.all[1], at: [(20, 360), (640, 360), (1_260, 360)])
    )
    #expect(decoder.lastSize == (1_280, 720))
    #expect(values[0] < 30 && values[2] < 30)
    #expect(abs(values[1] - 180) <= 8)
}
