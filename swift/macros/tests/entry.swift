import SwiftUI

extension EnvironmentValues {
    @Entry var accent: Color = .red
    @Entry var count: Int = 0
    @Entry var maybe: String?
    @Entry var closure: () -> Void = {}
}
extension FocusedValues { @Entry var selection: String? }
extension Transaction { @Entry var fast: Bool = false }
extension ContainerValues { @Entry var tag2: Int = 1 }

final class Box { var v = 0 }
extension EnvironmentValues { @Entry var box: Box = Box() }

@Animatable
struct Wave: Shape {
    var amplitude: Double
    var phase: CGFloat
    @AnimatableIgnored var count: Int
    func path(in rect: CGRect) -> Path { Path() }
}

@Animatable
struct One: Shape {
    var a: Double
    func path(in rect: CGRect) -> Path { Path() }
}

struct P: View {
    var body: some View {
        Text("hi")
    }
}
#Preview { P() }
#Preview("Named") {
    @Previewable @State var on = false
    Toggle("x", isOn: $on)
}
