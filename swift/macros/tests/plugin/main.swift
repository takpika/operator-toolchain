// Test harness: the builtin macro server as an executable plugin (-load-plugin-executable), so the Mac's compiler
// can expand with exactly the code the app links. Messages are a little-endian UInt64 length, then the JSON.
import Darwin

@_silgen_name("swift_builtin_macro_plugins_handle_message")
func handle(_ input: UnsafePointer<UInt8>?, _ length: Int,
            _ output: UnsafeMutablePointer<UnsafeMutablePointer<UInt8>?>?,
            _ outputLength: UnsafeMutablePointer<Int>?) -> Bool

func readFully(_ buffer: UnsafeMutableRawPointer, _ count: Int) -> Bool {
  var done = 0
  while done < count {
    let n = read(0, buffer + done, count - done)
    if n <= 0 { return false }
    done += n
  }
  return true
}
func writeFully(_ buffer: UnsafeRawPointer, _ count: Int) {
  var done = 0
  while done < count {
    let n = write(1, buffer + done, count - done)
    if n <= 0 { exit(1) }
    done += n
  }
}

while true {
  var header: UInt64 = 0
  guard readFully(&header, 8) else { exit(0) }
  let size = Int(UInt64(littleEndian: header))
  let input = UnsafeMutablePointer<UInt8>.allocate(capacity: max(size, 1))
  guard readFully(input, size) else { exit(1) }
  var output: UnsafeMutablePointer<UInt8>? = nil
  var outputLength = 0
  if handle(input, size, &output, &outputLength) {
    do {
      fputs(String(decoding: UnsafeBufferPointer(start: output, count: outputLength), as: UTF8.self) + "\n", stderr)
      exit(1)
    }
  }
  var outHeader = UInt64(outputLength).littleEndian
  writeFully(&outHeader, 8)
  writeFully(output!, outputLength)
  free(output); input.deallocate()
}
