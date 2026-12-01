import Foundation
import Glibc
struct QueryResult: Sendable { let presentationID = UUID(); var columns: [String] = []; var rows: [[String]] = []; var truncated = false; var nullColumns: [Set<Int>] = []
  func isNull(row: Int, column: Int) -> Bool { false } }
/// A blocking POSIX socket transport, standing in for Network.framework in this Linux harness.
final class SocketTransport: RedisTransport, @unchecked Sendable {
  let host: String, port: UInt16; var fd: Int32 = -1
  init(_ host: String, _ port: UInt16) { self.host = host; self.port = port }
  func open() async throws {
    fd = socket(AF_INET, Int32(SOCK_STREAM.rawValue), 0)
    var address = sockaddr_in(); address.sin_family = sa_family_t(AF_INET); address.sin_port = port.bigEndian; inet_pton(AF_INET, host, &address.sin_addr)
    let ok = withUnsafePointer(to: &address) { $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { connect(fd, $0, socklen_t(MemoryLayout<sockaddr_in>.size)) } }
    if ok != 0 { throw RedisFailure("connect failed") }
  }
  func send(_ data: Data) async throws { _ = data.withUnsafeBytes { Glibc.send(fd, $0.baseAddress, data.count, 0) } }
  func receive() async throws -> Data { var buffer = [UInt8](repeating: 0, count: 65536); let n = recv(fd, &buffer, buffer.count, 0); if n <= 0 { throw RedisFailure("closed") }; return Data(buffer[0..<n]) }
  func cancel() { if fd >= 0 { shutdown(fd, Int32(SHUT_RDWR)); close(fd); fd = -1 } }
}
@main struct Harness { static func main() async {
  do { try await RedisWorkspace.check(makeTransport: { settings in SocketTransport("127.0.0.1", settings.port) }); print("mac Redis checks passed") }
  catch { print("FAILED: \(error.localizedDescription)"); exit(1) } } }
