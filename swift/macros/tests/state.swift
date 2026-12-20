import SwiftUI

struct A: View {
    @State private var count = 0
    @State var name: String = "x"
    @State var maybe: Int?
    @State var later: Double
    @State(initialValue: 3) var explicit: Int
    @State private var items: [String] = []
    init() { later = 1.0 }
    var body: some View { Text("\(count) \(name)") }
}
