import CoreGraphics
import Foundation
import GhostMediaProtocolBridge

/// A button or key that is down, in the form in which the app tells its guard.
struct HeldInput: Equatable {
    static let messageBytes = 4

    private enum Kind: UInt8 { case button = 1, ordinary, modifier, media }

    private let kind: Kind
    private let code: UInt16

    init(_ button: InputButton) { (kind, code) = (.button, UInt16(button.rawValue)) }

    /// Nil for Caps Lock, which does not stay down.
    init?(_ key: MacKey) {
        switch key {
        case .ordinary(let code): (kind, self.code) = (.ordinary, code)
        case .modifier(let modifier): (kind, code) = (.modifier, modifier.rawValue)
        case .media(let type): (kind, code) = (.media, UInt16(type))
        case .capsLock: return nil
        }
    }

    init?(message: ArraySlice<UInt8>) {
        let bytes = Array(message)
        guard bytes.count == Self.messageBytes, let kind = Kind(rawValue: bytes[1]) else { return nil }
        (self.kind, code) = (kind, UInt16(bytes[2]) << 8 | UInt16(bytes[3]))
    }

    func message(isDown: Bool) -> [UInt8] {
        [isDown ? 1 : 0, kind.rawValue, UInt8(code >> 8), UInt8(code & 0xFF)]
    }

    func release(with injector: any InputInjector, at position: CGPoint) {
        switch kind {
        case .button:
            guard let button = InputButton(rawValue: UInt32(code)) else { return }
            injector.button(button, isDown: false, at: position, clickCount: 1)
        case .ordinary: injector.key(.ordinary(code), isDown: false, isRepeat: false)
        case .modifier:
            guard let modifier = MacKey.Modifier(rawValue: code) else { return }
            injector.key(.modifier(modifier), isDown: false, isRepeat: false)
        case .media: injector.key(.media(Int(code)), isDown: false, isRepeat: false)
        }
    }
}

/// The guard's side: follows what the app holds, and releases it when the app is gone.
public struct HeldInputs {
    private var held: [HeldInput] = []
    private var pending: [UInt8] = []

    public init() {}

    public var count: Int { held.count }

    public mutating func receive(_ bytes: some Sequence<UInt8>) {
        pending += bytes
        while pending.count >= HeldInput.messageBytes {
            let message = pending.prefix(HeldInput.messageBytes)
            if let input = HeldInput(message: message) {
                held.removeAll { $0 == input }
                if message.first == 1 { held.append(input) }
            }
            pending.removeFirst(HeldInput.messageBytes)
        }
    }

    public mutating func releaseAll(with injector: any InputInjector, at position: CGPoint) {
        for input in held.reversed() { input.release(with: injector, at: position) }
        held = []
    }
}
