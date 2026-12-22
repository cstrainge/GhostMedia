#if os(macOS)
import AVFoundation
import CoreMedia

/// The Mac's camera. macOS remembers the owner's choice of camera for this app.
public final class AppleCameraCapture: NSObject, CameraCapture,
    AVCaptureVideoDataOutputSampleBufferDelegate, @unchecked Sendable {
    private let pictures = DispatchQueue(label: "GhostMedia.CameraPictures", qos: .userInitiated)
    private let lock = NSLock()

    // Confined to the caller's queue.
    private var session: AVCaptureSession?
    private var profile: VideoProfile?
    private var deviceID: String?
    private var observers: [NSObjectProtocol] = []

    // Guarded by lock.
    private var onPicture: (@Sendable (CVPixelBuffer, UInt64) -> Void)?
    private var onEnd: (@Sendable () -> Void)?

    public override init() { super.init() }

    public var isAvailable: Bool {
        AVCaptureDevice.authorizationStatus(for: .video) == .authorized && Self.device != nil
    }

    public var cameras: [CameraChoice] {
        AVCaptureDevice.DiscoverySession(
            deviceTypes: [.builtInWideAngleCamera, .continuityCamera, .external],
            mediaType: .video, position: .unspecified
        ).devices.map { CameraChoice(id: $0.uniqueID, name: $0.localizedName) }
    }

    public var selectedCameraID: String? { Self.device?.uniqueID }

    public func select(cameraID: String) {
        AVCaptureDevice.userPreferredCamera = AVCaptureDevice(uniqueID: cameraID)
    }

    public func observeCameras(_ body: @escaping @Sendable () -> Void) {
        for name in [
            AVCaptureDevice.wasConnectedNotification, AVCaptureDevice.wasDisconnectedNotification,
        ] {
            NotificationCenter.default.addObserver(forName: name, object: nil, queue: nil) { _ in
                body()
            }
        }
    }

    private static var device: AVCaptureDevice? {
        AVCaptureDevice.systemPreferredCamera ?? AVCaptureDevice.default(for: .video)
    }

    public func start(
        profile: VideoProfile, onPicture: @escaping @Sendable (CVPixelBuffer, UInt64) -> Void,
        onEnd: @escaping @Sendable () -> Void
    ) throws {
        guard isAvailable, let device = Self.device else { throw CameraCaptureError.unavailable }
        if let session, session.isRunning, self.profile == profile, deviceID == device.uniqueID {
            return setCallbacks(onPicture, onEnd)
        }
        stop()

        let session = AVCaptureSession()
        let input = try AVCaptureDeviceInput(device: device)
        let output = AVCaptureVideoDataOutput()
        guard session.canAddInput(input), session.canAddOutput(output) else {
            throw CameraCaptureError.unavailable
        }
        session.beginConfiguration()
        session.addInput(input)
        session.addOutput(output)
        let preset: AVCaptureSession.Preset = profile.height > 720 ? .hd1920x1080 : .hd1280x720
        session.sessionPreset = session.canSetSessionPreset(preset) ? preset : .high
        output.videoSettings = [
            kCVPixelBufferPixelFormatTypeKey as String:
                kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
        ]
        output.alwaysDiscardsLateVideoFrames = true
        output.setSampleBufferDelegate(self, queue: pictures)
        session.commitConfiguration()
        limitFrameRate(of: device, to: Double(profile.framesPerSecond))

        setCallbacks(onPicture, onEnd)
        observers = [
            observe(AVCaptureSession.runtimeErrorNotification, session),
            observe(AVCaptureDevice.wasDisconnectedNotification, device),
        ]
        self.session = session
        self.profile = profile
        deviceID = device.uniqueID
        session.startRunning()
        guard session.isRunning else {
            stop()
            throw CameraCaptureError.unavailable
        }
    }

    public func stop() {
        setCallbacks(nil, nil)
        observers.forEach(NotificationCenter.default.removeObserver)
        observers = []
        session?.stopRunning()
        session = nil
        deviceID = nil
    }

    private func setCallbacks(
        _ onPicture: (@Sendable (CVPixelBuffer, UInt64) -> Void)?, _ onEnd: (@Sendable () -> Void)?
    ) {
        lock.withLock { (self.onPicture, self.onEnd) = (onPicture, onEnd) }
    }

    private func observe(_ name: Notification.Name, _ object: AnyObject) -> NSObjectProtocol {
        NotificationCenter.default.addObserver(forName: name, object: object, queue: nil) {
            [weak self] _ in
            guard let self else { return }
            lock.withLock { onEnd }?()
        }
    }

    /// Some cameras otherwise run at 60 pictures a second.
    private func limitFrameRate(of device: AVCaptureDevice, to rate: Double) {
        let isSupported = device.activeFormat.videoSupportedFrameRateRanges
            .contains { $0.minFrameRate <= rate && rate <= $0.maxFrameRate }
        guard isSupported, (try? device.lockForConfiguration()) != nil else { return }
        device.activeVideoMinFrameDuration = CMTime(value: 1, timescale: CMTimeScale(rate))
        device.unlockForConfiguration()
    }

    public func captureOutput(
        _ output: AVCaptureOutput, didOutput sample: CMSampleBuffer,
        from connection: AVCaptureConnection
    ) {
        guard let picture = CMSampleBufferGetImageBuffer(sample),
              let deliver = lock.withLock({ onPicture }) else { return }
        deliver(picture, hostMicroseconds(CMSampleBufferGetPresentationTimeStamp(sample)))
    }
}
#endif
