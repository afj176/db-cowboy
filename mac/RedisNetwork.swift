import Foundation
import Network

extension RedisWorkspace {
    init(address: String) throws {
        try self.init(address: address) { endpoint in
            RedisNetwork(endpoint)
        }
    }
}

final class RedisNetwork: RedisTransport {
    private let connection: NWConnection
    private static let queue = DispatchQueue(label: "com.dbcowboy.redis", qos: .userInitiated)

    init(_ endpoint: RedisWorkspace.Endpoint) {
        let target = NWEndpoint.hostPort(host: NWEndpoint.Host(endpoint.host), port: NWEndpoint.Port(integerLiteral: endpoint.port))
        connection = NWConnection(to: target, using: endpoint.tls ? .tls : .tcp)
    }

    func open() async throws {
        let states = AsyncThrowingStream<Void, Error>(bufferingPolicy: .bufferingNewest(1)) { continuation in
            connection.stateUpdateHandler = { state in
                switch state {
                case .ready:
                    continuation.yield()
                    continuation.finish()
                case .failed, .waiting:
                    continuation.finish(throwing: RedisFailure("Could not connect to Redis. Check the endpoint, TLS and network."))
                case .cancelled:
                    continuation.finish(throwing: CancellationError())
                default: break
                }
            }
            connection.start(queue: Self.queue)
        }
        defer { connection.stateUpdateHandler = nil }
        var iterator = states.makeAsyncIterator()
        guard try await iterator.next() != nil else { throw CancellationError() }
    }

    func send(_ data: Data) async throws {
        try await withCheckedThrowingContinuation { (resume: CheckedContinuation<Void, Error>) in
            connection.send(content: data, contentContext: .defaultMessage, isComplete: true, completion: .contentProcessed { error in
                if error == nil { resume.resume() }
                else { resume.resume(throwing: RedisFailure("Could not send the Redis request.")) }
            })
        }
    }

    func receive() async throws -> Data {
        try await withCheckedThrowingContinuation { resume in
            connection.receive(minimumIncompleteLength: 1, maximumLength: 8192) { data, _, _, error in
                if let data, !data.isEmpty { resume.resume(returning: data) }
                else if error != nil { resume.resume(throwing: RedisFailure("Redis stopped responding.")) }
                else { resume.resume(returning: Data()) }
            }
        }
    }

    func cancel() { connection.cancel() }
}
