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
            let chroma = CVPixelBufferGetBaseAddressOfPlane(image, 1)!
                .assumingMemoryBound(to: UInt8.self)
            let chromaRow = CVPixelBufferGetBytesPerRowOfPlane(image, 1)
            result.colors = points.map {
                let at = $0.y / 2 * chromaRow + $0.x / 2 * 2
                return [Int(base[$0.y * row + $0.x]), Int(chroma[at]), Int(chroma[at + 1])]
            }
        }
        VTDecompressionSessionWaitForAsynchronousFrames(session!)
        size = 0
        lastSize = result.size
        lastColors = result.colors
        return result.values
    }
    private(set) var lastSize = (0, 0)
    /// Y, Cb and Cr at each point of the last frame.
    private(set) var lastColors: [[Int]] = []

    private final class Result: @unchecked Sendable {
        var values: [Int]?
        var size = (0, 0)
        var colors: [[Int]] = []
    }
}

@Test(.needsEncoder, arguments: [VideoProfile.hd720, .hd1080])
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

@Test(.needsEncoder)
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

@Test(.needsEncoder)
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

/// 75% bars: white, yellow, cyan, green, magenta, red, blue, black. `kr` and `kb` are the
/// matrix's weights.
private func barValues(kr: Double, kb: Double) -> [[Int]] {
    [(1, 1, 1), (1, 1, 0), (0, 1, 1), (0, 1, 0), (1, 0, 1), (1, 0, 0), (0, 0, 1), (0, 0, 0)].map {
        let (r, g, b) = (0.75 * $0.0, 0.75 * $0.1, 0.75 * $0.2)
        let y = kr * r + (1 - kr - kb) * g + kb * b
        return [
            16 + 219 * y, 128 + 112 * (b - y) / (1 - kb), 128 + 112 * (r - y) / (1 - kr),
        ].map { Int($0.rounded()) }
    }
}

private func bars(_ values: [[Int]], matrix: CFString) -> CVPixelBuffer {
    let buffer = picture(1_280, 720, luma: 16)
    CVPixelBufferLockBaseAddress(buffer, [])
    for plane in 0..<2 {
        let base = CVPixelBufferGetBaseAddressOfPlane(buffer, plane)!
            .assumingMemoryBound(to: UInt8.self)
        let row = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane)
        for y in 0..<CVPixelBufferGetHeightOfPlane(buffer, plane) {
            for x in 0..<1_280 {
                base[y * row + x] = UInt8(values[x / 160][plane == 0 ? 0 : 1 + x % 2])
            }
        }
    }
    CVPixelBufferUnlockBaseAddress(buffer, [])
    for (key, value) in [
        (kCVImageBufferYCbCrMatrixKey, matrix),
        (kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2),
        (kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2),
    ] { CVBufferSetAttachment(buffer, key, value, .shouldPropagate) }
    return buffer
}

@Test(.needsEncoder)
func colorsArriveAsBT709() throws {
    let expected = barValues(kr: 0.2126, kb: 0.0722)
    #expect(expected[5] == [51, 109, 212] && expected[6] == [28, 212, 120])  // Red and blue.
    let frames = Frames()
    let encoder = try VideoEncoder(profile: .hd720) { frames.add($0) }
    for i in 0..<20 {
        // The second half stands for a camera that uses BT.601.
        let source = i < 10
            ? bars(expected, matrix: kCVImageBufferYCbCrMatrix_ITU_R_709_2)
            : bars(barValues(kr: 0.299, kb: 0.114), matrix: kCVImageBufferYCbCrMatrix_ITU_R_601_4)
        if i == 10 { encoder.requestKeyframe() }
        try encoder.encode(source, captureMicroseconds: UInt64(i + 1) * 33_333)
    }
    encoder.flush()
    #expect(frames.all.count == 20)
    let decoder = Decoder()
    let centers = (0..<8).map { (x: $0 * 160 + 80, y: 360) }
    for (i, frame) in frames.all.enumerated() {
        _ = try #require(try decoder.luma(frame, at: centers))
        try #require(decoder.lastColors.count == 8)
        for (bar, (found, wanted)) in zip(decoder.lastColors, expected).enumerated() {
            #expect(zip(found, wanted).allSatisfy { abs($0 - $1) <= 3 },
                "frame \(i), bar \(bar): \(found), expected \(wanted)")
        }
    }
    if let folder = ProcessInfo.processInfo.environment["GM_SAMPLE_FOLDER"] {
        var wire = Data()
        func append(_ value: UInt32) { withUnsafeBytes(of: value.bigEndian) { wire.append(contentsOf: $0) } }
        for frame in frames.all {
            wire += Data("GMVF".utf8)
            append(frame.isKeyframe ? 1 : 0)
            append(UInt32(frame.annexB.count))
            append(0)
            append(UInt32(frame.captureMicroseconds >> 32))
            append(UInt32(truncatingIfNeeded: frame.captureMicroseconds))
            wire += frame.annexB
        }
        try wire.write(to: URL(fileURLWithPath: folder + "/sample-bars-720.gmv"))
    }
}
