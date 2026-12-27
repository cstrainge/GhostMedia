import CryptoKit
import Foundation
import GhostMediaProtocolBridge
import Testing

private let keyA = Data(repeating: 0x11, count: 32), keyB = Data(repeating: 0x22, count: 32)
private let speakers: UInt64 = 7, apps: UInt64 = 9

private func group(revision: UInt32 = 1, withSound: Bool = true) throws -> GroupConfiguration {
    try GroupConfiguration(
        groupID: Data(repeating: 5, count: 16), term: 1, revision: revision,
        members: [  // Out of order on purpose: the routes have to follow.
            GroupMember(publicKey: keyB, role: .hub, label: "Büro 🖥"),
            GroupMember(publicKey: keyA, label: "Mac"),
        ],
        routes: [
            GroupRoute(kind: .clipboard, from: 0, to: GroupRoute.nobody),
            GroupRoute(kind: .clipboard, from: 1, to: GroupRoute.nobody),
            GroupRoute(kind: .input, from: 0, to: 1),
        ] + (withSound ? [GroupRoute(kind: .sound, from: 0, to: 1, fromDevice: apps, toDevice: speakers)] : []),
        places: [GroupPlace(member: 1, other: 0, edge: .right, monitor: 3, otherMonitor: 4, offset: -20)])
}

@Test func aConfigurationKeepsItsMeaningWhenItsListsAreSorted() throws {
    let config = try group()
    #expect(config.members.map(\.publicKey) == [keyA, keyB])
    #expect(config.hub?.label == "Büro 🖥")
    #expect(config.position(ofPublicKey: keyB) == 1)
    #expect(config.allows(GroupRoute(kind: .sound, from: 1, to: 0, fromDevice: apps, toDevice: speakers)))
    #expect(!config.allows(GroupRoute(kind: .sound, from: 0, to: 1, fromDevice: apps, toDevice: speakers)))
    #expect(config.places == [GroupPlace(member: 0, other: 1, edge: .right, monitor: 3, otherMonitor: 4, offset: -20)])

    let bytes = try config.encoded()
    #expect(bytes.count == 40 + 2 * 100 + 4 * 24 + 20)
    #expect(try GroupConfiguration(decoding: bytes) == config)
    #expect(throws: ProtocolCoreError.self) { try GroupConfiguration(decoding: bytes.dropLast()) }
    #expect(try config.member(withSPKIDigest: ProtocolCore.spkiDigest(forPublicKey: keyA))?.label == "Mac")
    try config.checkNext(group(revision: 2))
    #expect(throws: ProtocolCoreError.self) { try config.checkNext(config) }
}

/// Two ends that hand their messages straight to each other.
private struct Pair {
    var a: MemberSession, b: MemberSession
    var groupA: GroupConfiguration, groupB: GroupConfiguration
    var now: UInt64 = 1_000_000_000

    init(_ groupA: GroupConfiguration, _ groupB: GroupConfiguration) throws {
        (self.groupA, self.groupB) = (groupA, groupB)
        a = try MemberSession(isOpener: true, ownKey: keyA, peerKey: keyB, group: groupA.version())
        b = try MemberSession(isOpener: false, ownKey: keyB, peerKey: keyA, group: groupB.version())
    }

    mutating func toB(_ message: MemberMessage) throws -> MemberSession.Received {
        var message = message
        now += 100_000_000
        return try b.receive(a.send(&message, group: groupA, nowNanoseconds: now), group: groupB, nowNanoseconds: now)
    }
    mutating func toA(_ message: MemberMessage) throws -> MemberSession.Received {
        var message = message
        now += 100_000_000
        return try a.receive(b.send(&message, group: groupB, nowNanoseconds: now), group: groupA, nowNanoseconds: now)
    }

    mutating func greet() throws {
        var hello = MemberMessage.request(.sessionHello)
        (hello.bootID, hello.udpPort) = (UUID(), 49_152)
        try hello.setGroup(groupA.version())
        let asked = try acted(toB(hello))
        #expect(asked.bootID == hello.bootID)
        #expect(try asked.group == groupA.version())
        var welcome = MemberMessage.result(.sessionHello)
        (welcome.bootID, welcome.udpPort) = (UUID(), 51_838)
        try welcome.setSessionID(Data(repeating: 6, count: 16))
        try welcome.setGroup(groupB.version())
        let answer = try acted(toA(welcome))
        #expect(answer.sessionID == Data(repeating: 6, count: 16))
        #expect(try answer.group == groupB.version())
        var bind = MemberMessage.request(.transportBind)
        try bind.setSessionID(answer.sessionID)
        bind.udpPort = 49_152
        _ = try acted(toB(bind))
        var bound = MemberMessage.result(.transportBind)
        bound.udpPort = 51_838
        _ = try acted(toA(bound))
        #expect(a.phase == .ready && b.phase == .ready)
    }
}

private func acted(_ received: MemberSession.Received) throws -> MemberMessage {
    guard case .act(let message) = received else {
        Issue.record("\(received)")
        throw MemberSession.SendError.notNow
    }
    return message
}

private let sound = AudioProfile(
    codec: .pcmS16LE, sampleRateHz: 48_000, channels: 2, framesPerPacket: 240, channelLayout: .stereo,
    packetIntervalMicroseconds: 5_000, payloadBytes: 960)

private func openSound() -> MemberMessage {
    var open = MemberMessage.request(.streamOpen)
    (open.streamKind, open.fromDevice, open.toDevice) = (.sound, apps, speakers)
    open.setAudioProfile(sound)
    open.playoutTargetMilliseconds = 40
    return open
}

@Test func twoMembersOpenAStreamAndLoseItWithItsRoute() throws {
    var pair = try Pair(group(), group())
    try pair.greet()
    #expect(pair.a.isInStep)

    // The provider of the sound opens it, although it did not open the connection.
    let open = try acted(pair.toA(openSound()))
    #expect(open.streamKind == .sound && open.fromDevice == apps && open.audioProfile == sound)
    let opened = try acted(pair.toB(.result(.streamOpen)))
    #expect(opened.streamID == 2)
    var start = MemberMessage.request(.streamStart)
    (start.streamID, start.firstMediaTimestamp) = (2, 12_345_678_901_234)
    #expect(try acted(pair.toA(start)).firstMediaTimestamp == 12_345_678_901_234)
    _ = try acted(pair.toB(.result(.streamStart)))
    #expect(pair.a.stream(2)?.isStarted == true && pair.a.stream(2)?.isOurs == false)
    #expect(pair.b.streams.map(\.isOurs) == [true])

    // This end cannot play to a computer that the group gives no route to.
    var wrong = openSound()
    #expect(throws: MemberSession.SendError.noRoute) {
        try pair.a.send(&wrong, group: pair.groupA, nowNanoseconds: pair.now)
    }

    pair.groupA = try group(revision: 2, withSound: false)
    let ended = try pair.a.apply(pair.groupA)
    #expect(ended.map(\.id) == [2] && pair.a.streams.isEmpty && !pair.a.isInStep)
    var changed = MemberMessage.event(.groupChanged)
    try changed.setGroup(pair.groupA.version())
    #expect(try acted(pair.toB(changed)).group?.revision == 2)
    var stopped = MemberMessage.event(.streamStopped)
    stopped.streamID = 2
    try stopped.setReason("no_route")
    #expect(try acted(pair.toB(stopped)).reason == "no_route")
    #expect(pair.b.stream(2)?.isStarted == false)
}

@Test func aConfigurationArrivesInBlocksAndABrokenOneIsRefused() throws {
    let members = (0..<120).map {
        GroupMember(publicKey: Data(repeating: UInt8($0 + 1), count: 32), role: $0 == 0 ? .hub : .member, label: "Computer \($0)")
    }
    let newer = try GroupConfiguration(groupID: Data(repeating: 5, count: 16), term: 1, revision: 4, members: members)
    let bytes = try newer.encoded(), signature = Data(repeating: 0xfe, count: 64)
    var pair = try Pair(group(), group())
    try pair.greet()

    var reader = GroupReader(term: 1, revision: 0), whole: (configuration: Data, signature: Data)?, blocks = 0
    while whole == nil {
        let asked = try acted(pair.toB(reader.nextRequest))
        #expect(asked.readTerm == 1)
        let block = try #require(try MemberMessage.groupBlock(
            of: bytes, signature: signature, revision: 4, offset: asked.readOffset))
        whole = try reader.take(acted(pair.toA(block)))
        blocks += 1
    }
    #expect(blocks == 4 && whole?.configuration == bytes && whole?.signature == signature)
    #expect(try MemberMessage.groupBlock(of: bytes, signature: signature, revision: 4, offset: bytes.count) == nil)

    var mixed = GroupReader(term: 1, revision: 4)
    let first = try #require(try MemberMessage.groupBlock(of: bytes, signature: signature, revision: 4, offset: 0))
    #expect(try mixed.take(first) == nil)
    #expect(throws: ProtocolCoreError.self) {
        try mixed.take(#require(try MemberMessage.groupBlock(
            of: bytes, signature: Data(repeating: 1, count: 64), revision: 4, offset: 3_072)))
    }
}

@Test func devicesAreListedInParts() throws {
    let devices = (1...11).reversed().map {
        MemberDevice(id: UInt64($0) << 40, kind: .sound, part: .uses, state: .notPermitted, label: "Gerät \($0)")
    }
    var pair = try Pair(group(), group())
    try pair.greet()
    var found = [MemberDevice](), more = true
    while more {
        var ask = MemberMessage.request(.deviceList)
        ask.after = found.last?.id ?? 0
        let asked = try acted(pair.toB(ask))
        var answer = MemberMessage.result(.deviceList)
        try answer.setDevices(from: .init(name: "Studio Mac", devices: devices, input: .stopped, clipboard: .notPermitted), after: asked.after)
        let listed = try acted(pair.toA(answer))
        found += listed.devices
        #expect(listed.computerName == "Studio Mac" && listed.inputState == .stopped && listed.clipboardState == .notPermitted)
        more = listed.hasMoreDevices
    }
    #expect(found == devices.reversed())
}

@Test func unreadableMessagesCloseTheSession() throws {
    var pair = try Pair(group(), group())
    guard case .close(.brokeRules) = try pair.b.receive(Data("{}".utf8), group: pair.groupB, nowNanoseconds: 1) else {
        Issue.record("accepted")
        return
    }
    #expect(pair.b.phase == .closed && pair.b.problem == .brokeRules)
    #expect(throws: ProtocolCoreError.self) { try MemberMessage.error("a\0b") }
}

@Test func theLowerKeyDecidesBetweenCrossingConnections() {
    func replaces(_ old: Bool, _ new: Bool, _ sameBoot: Bool, own: Data, peer: Data) -> Bool {
        MemberSession.newReplacesOld(
            oldIsOpener: old, newIsOpener: new, isSameBoot: sameBoot, ownKey: own, peerKey: peer)
    }
    // Both ends have to keep the same connection, whichever of the two finished first.
    #expect(replaces(false, true, true, own: keyA, peer: keyB) && !replaces(true, false, true, own: keyA, peer: keyB))
    #expect(replaces(true, false, true, own: keyB, peer: keyA) && !replaces(false, true, true, own: keyB, peer: keyA))
    #expect(replaces(true, false, false, own: keyA, peer: keyB))
}

@Test func memberKeysDifferFromThoseOfTheOldProtocol() throws {
    let input = ExporterContextInput(
        sessionID: Data(repeating: 1, count: 16), streamID: 2, direction: .windowsToApple, keyEpoch: 1,
        senderSPKIDigest: Data(repeating: 2, count: 32), receiverSPKIDigest: Data(repeating: 3, count: 32))
    let context = Data("ghostmedia/2".utf8) + input.sessionID + [0, 0, 0, 2, 1, 0, 0, 0, 1]
        + input.senderSPKIDigest + input.receiverSPKIDigest
    #expect(try ProtocolCore.memberExporterContext(input) == Data(SHA256.hash(data: context)))
    #expect(try ProtocolCore.memberExporterContext(input) != ProtocolCore.exporterContext(input))
}
