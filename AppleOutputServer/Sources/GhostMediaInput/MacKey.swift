import CoreGraphics

/// What a HID usage from the peer means on this Mac. Usages name physical keys, so this Mac's
/// keyboard layout decides the character.
public enum MacKey: Equatable, Sendable {
    public enum Modifier: UInt16, CaseIterable, Sendable {
        case leftControl = 0x3B, leftShift = 0x38, leftOption = 0x3A, leftCommand = 0x37
        case rightControl = 0x3E, rightShift = 0x3C, rightOption = 0x3D, rightCommand = 0x36

        /// The general flag, and the one that says which side.
        var flags: CGEventFlags {
            switch self {
            case .leftControl: [.maskControl, CGEventFlags(rawValue: 0x1)]
            case .leftShift: [.maskShift, CGEventFlags(rawValue: 0x2)]
            case .rightShift: [.maskShift, CGEventFlags(rawValue: 0x4)]
            case .leftCommand: [.maskCommand, CGEventFlags(rawValue: 0x8)]
            case .rightCommand: [.maskCommand, CGEventFlags(rawValue: 0x10)]
            case .leftOption: [.maskAlternate, CGEventFlags(rawValue: 0x20)]
            case .rightOption: [.maskAlternate, CGEventFlags(rawValue: 0x40)]
            case .rightControl: [.maskControl, CGEventFlags(rawValue: 0x2000)]
            }
        }
    }

    case ordinary(CGKeyCode)
    case modifier(Modifier)
    case capsLock
    /// An `NX_KEYTYPE` value.
    case media(Int)

    /// Nil for a key that this Mac has no use for.
    init?(usagePage: UInt32, usage: UInt32) {
        switch usagePage {
        case 0x07:
            if usage == 0x39 {
                self = .capsLock
            } else if let modifier = Self.modifiers[usage] {
                self = .modifier(modifier)
            } else if let media = Self.keyboardMedia[usage] {
                self = .media(media)
            } else if let code = Self.codes[usage] {
                self = .ordinary(code)
            } else {
                return nil
            }
        case 0x0C:
            guard let media = Self.consumerMedia[usage] else { return nil }
            self = .media(media)
        default: return nil
        }
    }

    /// The HID usage of a key on this Mac's own keyboard, for sending it to the other computer.
    /// Nil for a key that has none, such as Fn.
    static func usage(ofKeyCode code: CGKeyCode) -> UInt32? { usages[code] }

    private static let usages: [CGKeyCode: UInt32] = {
        // Two usages can mean one Mac key. The lower one is the ordinary key.
        var usages = Dictionary(codes.map { ($1, $0) }, uniquingKeysWith: min)
        for (usage, modifier) in modifiers { usages[modifier.rawValue] = usage }
        usages[0x39] = 0x39  // Caps Lock.
        return usages
    }()

    /// The same for an `NX_KEYTYPE` value, on the consumer page.
    static func usage(ofMedia type: Int) -> UInt32? {
        consumerMedia.first { $0.value == type }?.key
    }

    /// Whether holding it down repeats it.
    var isRepeating: Bool {
        switch self {
        case .ordinary: true
        case .media(let type): (0...3).contains(type)  // Volume and brightness.
        case .modifier, .capsLock: false
        }
    }

    private static let modifiers: [UInt32: Modifier] = [
        0xE0: .leftControl, 0xE1: .leftShift, 0xE2: .leftOption, 0xE3: .leftCommand,
        0xE4: .rightControl, 0xE5: .rightShift, 0xE6: .rightOption, 0xE7: .rightCommand,
    ]

    private static let keyboardMedia: [UInt32: Int] = [0x7F: 7, 0x80: 0, 0x81: 1]

    private static let consumerMedia: [UInt32: Int] = [
        0xE9: 0, 0xEA: 1, 0xE2: 7,  // Volume up and down, mute.
        0x6F: 2, 0x70: 3,  // Brightness up and down.
        0xCD: 16, 0xB5: 17, 0xB6: 18,  // Play or pause, next, previous.
    ]

    static let codes: [UInt32: CGKeyCode] = {
        var codes: [UInt32: CGKeyCode] = [
            0x28: 0x24, 0x29: 0x35, 0x2A: 0x33, 0x2B: 0x30, 0x2C: 0x31,  // Return ... space.
            0x2D: 0x1B, 0x2E: 0x18, 0x2F: 0x21, 0x30: 0x1E, 0x31: 0x2A, 0x32: 0x2A,
            0x33: 0x29, 0x34: 0x27, 0x35: 0x32, 0x36: 0x2B, 0x37: 0x2F, 0x38: 0x2C,
            // Print Screen, Scroll Lock and Pause are F13 to F15 on a Mac, and Insert is Help.
            0x46: 0x69, 0x47: 0x6B, 0x48: 0x71, 0x49: 0x72,
            0x4A: 0x73, 0x4B: 0x74, 0x4C: 0x75, 0x4D: 0x77, 0x4E: 0x79,
            0x4F: 0x7C, 0x50: 0x7B, 0x51: 0x7D, 0x52: 0x7E,  // Right, left, down, up.
            0x53: 0x47, 0x54: 0x4B, 0x55: 0x43, 0x56: 0x4E, 0x57: 0x45, 0x58: 0x4C,  // Keypad.
            0x59: 0x53, 0x5A: 0x54, 0x5B: 0x55, 0x5C: 0x56, 0x5D: 0x57, 0x5E: 0x58,
            0x5F: 0x59, 0x60: 0x5B, 0x61: 0x5C, 0x62: 0x52, 0x63: 0x41, 0x67: 0x51,
            0x64: 0x0A, 0x65: 0x6E,  // The extra ISO key, and the menu key.
            0x85: 0x5F, 0x87: 0x5E, 0x89: 0x5D, 0x90: 0x68, 0x91: 0x66,  // Japanese keys.
        ]
        func add(from first: UInt32, _ list: [CGKeyCode]) {
            for (offset, code) in list.enumerated() { codes[first + UInt32(offset)] = code }
        }
        add(from: 0x04, [  // A to Z.
            0x00, 0x0B, 0x08, 0x02, 0x0E, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25, 0x2E,
            0x2D, 0x1F, 0x23, 0x0C, 0x0F, 0x01, 0x11, 0x20, 0x09, 0x0D, 0x07, 0x10, 0x06,
        ])
        add(from: 0x1E, [0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1A, 0x1C, 0x19, 0x1D])  // 1 to 0.
        add(from: 0x3A, [  // F1 to F12.
            0x7A, 0x78, 0x63, 0x76, 0x60, 0x61, 0x62, 0x64, 0x65, 0x6D, 0x67, 0x6F,
        ])
        add(from: 0x68, [0x69, 0x6B, 0x71, 0x6A, 0x40, 0x4F, 0x50, 0x5A])  // F13 to F20.
        return codes
    }()
}
