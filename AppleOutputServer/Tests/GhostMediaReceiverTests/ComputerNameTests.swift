import Testing

@testable import GhostMediaReceiver

@Test func aComputersNameBecomesAnAcceptableLabel() {
    #expect(ComputerName.label(from: "Studio Mac") == "Studio Mac")
    #expect(ComputerName.label(from: " a\u{0}b\n ") == "ab")
    #expect(ComputerName.label(from: "a\u{202E}b\u{200F}\u{061C}c") == "abc", "no marks that turn the text")
    #expect(ComputerName.label(from: " \t") == "Mac")
    // Never cut inside a character.
    let long = ComputerName.label(from: String(repeating: "é", count: 40))
    #expect(long == String(repeating: "é", count: 32) && long.utf8.count == 64)
    #expect(!ComputerName.current().isEmpty)
}
