import Foundation
import GhostMediaAudio
import GhostMediaProtocolBridge

/// Owns the UDP socket, and one thread that receives for every session and tops up the
/// output. The thread runs only while there is a session.
final class MediaHub: @unchecked Sendable {
    /// Also the longest gap between playout top-ups.
    static let pollMilliseconds: UInt32 = 2

    /// Received from only on the hub's thread. Any session may send.
    let socket: UDPSocket
    /// Used only on the hub's thread.
    let mixer: PlayoutMixer
    private let condition = NSCondition()
    // Guarded by condition.
    private var workers: [any HubSession] = []
    private var isRunning = false

    init(socket: UDPSocket, sink: any PlayoutSink) {
        self.socket = socket
        mixer = PlayoutMixer(output: sink)
    }

    func add(_ worker: any HubSession) {
        condition.withLock {
            workers.append(worker)
            guard !isRunning else { return }
            isRunning = true
            let thread = Thread { [self] in
                Self.requestRealTimeScheduling()
                run()
            }
            thread.name = "GhostMedia media"
            thread.qualityOfService = .userInteractive
            thread.start()
        }
    }

    /// Returns once the thread no longer uses the worker, or the output for it.
    func remove(_ worker: any HubSession) {
        worker.requestExit()
        condition.withLock {
            while workers.contains(where: { $0 === worker }) { condition.wait() }
        }
    }

    /// The output runs dry if this thread is late, so ask for the scheduling class that
    /// audio threads use. If refused, it keeps its user-interactive priority.
    private static func requestRealTimeScheduling() {
        var timebase = mach_timebase_info_data_t()
        guard mach_timebase_info(&timebase) == KERN_SUCCESS else { return }
        func ticks(milliseconds: Double) -> UInt32 {
            UInt32(milliseconds * 1e6 * Double(timebase.denom) / Double(timebase.numer))
        }
        var policy = thread_time_constraint_policy_data_t(
            period: ticks(milliseconds: 5), computation: ticks(milliseconds: 1),
            constraint: ticks(milliseconds: 4), preemptible: 1
        )
        let count = MemoryLayout<thread_time_constraint_policy_data_t>.size
            / MemoryLayout<integer_t>.size
        withUnsafeMutablePointer(to: &policy) {
            $0.withMemoryRebound(to: integer_t.self, capacity: count) {
                _ = thread_policy_set(
                    pthread_mach_thread_np(pthread_self()),
                    thread_policy_flavor_t(THREAD_TIME_CONSTRAINT_POLICY),
                    $0, mach_msg_type_number_t(count)
                )
            }
        }
    }

    private func run() {
        while true {
            let current = condition.withLock { () -> [any HubSession] in
                if workers.isEmpty { isRunning = false }
                return workers
            }
            guard !current.isEmpty else { return }

            let began = DispatchTime.now().uptimeNanoseconds
            let received = socket.receive()
            if received == nil, DispatchTime.now().uptimeNanoseconds - began < 500_000 {
                // A socket error rather than the poll timeout; don't spin on it.
                Thread.sleep(forTimeInterval: 0.001)
            }
            let datagram = received.flatMap { received in
                ReceivedDatagram(received.datagram, host: received.host, port: received.port)
            }
            // The session ID only picks the worker. The worker checks that it is genuine.
            var ended: [any HubSession] = []
            for worker in current {
                let isAddressee = datagram.map { $0.header.sessionID == worker.sessionID } ?? false
                if !worker.step(isAddressee ? datagram : nil) { ended.append(worker) }
            }
            mixer.service()
            guard !ended.isEmpty else { continue }
            condition.withLock {
                workers.removeAll { worker in ended.contains { $0 === worker } }
                condition.broadcast()
            }
        }
    }
}

struct ReceivedDatagram {
    let bytes: Data
    let header: MediaHeader
    let host: String
    let port: UInt16

    /// Nil without a header that could belong to a stream.
    init?(_ bytes: Data, host: String, port: UInt16) {
        guard let header = try? ProtocolCore.decodeMediaHeader(from: bytes) else { return nil }
        (self.bytes, self.header, self.host, self.port) = (bytes, header, host, port)
    }
}
