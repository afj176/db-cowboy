import Foundation

enum CellJSONPreview {
    static func format(_ raw: String) -> String? {
        guard raw.utf8.count <= 1024 * 1024 else { return nil }
        var formatter = Formatter(input: Array(raw.utf8))
        guard formatter.value(depth: 0) else { return nil }
        formatter.skipWhitespace()
        guard formatter.index == formatter.input.count else { return nil }
        return String(decoding: formatter.output, as: UTF8.self)
    }

    static func check() -> Bool {
        let raw = #"{"n":9007199254740993,"n":1.00e+999,"text":"\u96ea\/🙂","values":[null,{}]}"#
        let expected = #"""
        {
          "n": 9007199254740993,
          "n": 1.00e+999,
          "text": "\u96ea\/🙂",
          "values": [
            null,
            {}
          ]
        }
        """#
        return format(raw) == expected && format("  -0.00E+2 ") == "-0.00E+2" &&
            [#"{"n":01}"#, #"{"n":1,}"#, #"{"n":"\q"}"#, "[] false", "[1e+]", "['text']"]
            .allSatisfy { format($0) == nil } &&
            format(String(repeating: "[", count: 65) + String(repeating: "]", count: 65)) == nil
    }

    // Work from UTF-8 tokens so duplicate members, numeric spelling and escapes survive.
    private struct Formatter {
        let input: [UInt8]
        var index = 0
        var output: [UInt8] = []
        private var next: UInt8 { index < input.count ? input[index] : 0 }

        mutating func skipWhitespace() {
            while next == 32 || next == 9 || next == 10 || next == 13 { index += 1 }
        }

        private mutating func take(_ byte: UInt8) -> Bool {
            guard index < input.count, next == byte else { return false }
            index += 1
            return true
        }

        private mutating func digits() -> Bool {
            let start = index
            while (48...57).contains(next) { index += 1 }
            return index > start
        }

        private mutating func number() -> Bool {
            _ = take(45)
            guard take(48) || digits() else { return false }
            if take(46), !digits() { return false }
            if take(69) || take(101) {
                _ = take(43) || take(45)
                guard digits() else { return false }
            }
            return true
        }

        private mutating func literal(_ spelling: String) -> Bool {
            guard input[index...].starts(with: spelling.utf8) else { return false }
            index += spelling.utf8.count
            return true
        }

        private mutating func string() -> Bool {
            guard take(34) else { return false }
            while index < input.count {
                if take(34) { return true }
                guard next >= 32 else { return false }
                if take(92) {
                    if take(117) {
                        for _ in 0..<4 {
                            guard (48...57).contains(next) || (65...70).contains(next) ||
                                    (97...102).contains(next) else { return false }
                            index += 1
                        }
                        continue
                    }
                    guard [34, 47, 92, 98, 102, 110, 114, 116].contains(next) else { return false }
                }
                index += 1
            }
            return false
        }

        private mutating func newline(_ depth: Int) {
            output.append(10)
            output.append(contentsOf: repeatElement(32, count: depth * 2))
        }

        private mutating func container(open: UInt8, close: UInt8, depth: Int) -> Bool {
            guard depth < 64 else { return false }
            index += 1
            output.append(open)
            skipWhitespace()
            if !take(close) {
                while true {
                    newline(depth + 1)
                    if open == 123 {
                        skipWhitespace()
                        let key = index
                        guard string() else { return false }
                        output.append(contentsOf: input[key..<index])
                        skipWhitespace()
                        guard take(58) else { return false }
                        output.append(contentsOf: [58, 32])
                    }
                    guard value(depth: depth + 1) else { return false }
                    skipWhitespace()
                    if take(close) { break }
                    guard take(44) else { return false }
                    output.append(44)
                }
                newline(depth)
            }
            output.append(close)
            return output.count <= 4 * 1024 * 1024
        }

        mutating func value(depth: Int) -> Bool {
            skipWhitespace()
            let start = index
            switch next {
            case 123: return container(open: 123, close: 125, depth: depth)
            case 91: return container(open: 91, close: 93, depth: depth)
            case 34: guard string() else { return false }
            case 110: guard literal("null") else { return false }
            case 116: guard literal("true") else { return false }
            case 102: guard literal("false") else { return false }
            default: guard number() else { return false }
            }
            output.append(contentsOf: input[start..<index])
            return output.count <= 4 * 1024 * 1024
        }
    }
}
