import Foundation
import SystemConfiguration

/// What this Mac calls itself, as a label that the protocol accepts.
enum ComputerName {
    static func current() -> String { label(from: SCDynamicStoreCopyComputerName(nil, nil) as String? ?? "") }

    static func label(from name: String) -> String {
        let printable = String(String.UnicodeScalarView(name.unicodeScalars.filter {
            ![.control, .lineSeparator, .paragraphSeparator].contains($0.properties.generalCategory)
                && !$0.properties.isBidiControl
        })).trimmingCharacters(in: .whitespaces)
        var label = ""
        for character in printable {
            guard label.utf8.count + String(character).utf8.count <= 64 else { break }
            label.append(character)
        }
        label = label.trimmingCharacters(in: .whitespaces)
        return label.isEmpty ? "Mac" : label
    }
}
