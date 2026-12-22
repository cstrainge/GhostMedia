import CoreVideo
import Foundation

public struct CameraChoice: Equatable, Identifiable, Sendable {
    public let id: String
    public let name: String

    public init(id: String, name: String) {
        self.id = id
        self.name = name
    }
}

public enum CameraCaptureError: Error, Equatable, Sendable {
    case notPermitted
    case unavailable
}

/// A device that delivers pictures. `start` and `stop` are called from one queue and may
/// block it while the device opens or closes.
public protocol CameraCapture: AnyObject, Sendable {
    /// False if there is no camera or macOS refuses access. Never opens the device.
    var isAvailable: Bool { get }
    var cameras: [CameraChoice] { get }
    var selectedCameraID: String? { get }
    func select(cameraID: String)
    /// Calls `body` whenever a camera is plugged in or removed.
    func observeCameras(_ body: @escaping @Sendable () -> Void)

    /// Opens the selected camera. If it is already open, only replaces the callbacks; if
    /// another one was selected meanwhile, switches to it. `onPicture` gets the capture time
    /// in microseconds of `hostMicroseconds()`. `onEnd` reports that capture ended by itself.
    func start(
        profile: VideoProfile, onPicture: @escaping @Sendable (CVPixelBuffer, UInt64) -> Void,
        onEnd: @escaping @Sendable () -> Void
    ) throws
    func stop()
}
