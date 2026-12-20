import SwiftUI
import Observation
import Foundation

@Observable final class Model { var n = 0; @ObservationIgnored var cache = "" }

@Animatable struct Three: Shape {
    var a: Double; var b: CGFloat; var c: Double
    @AnimatableIgnored var label = ""
    func path(in rect: CGRect) -> Path { Path() }
}

struct Person { var age: Int; var name: String }
let adults = #Predicate<Person> { $0.age >= 18 && $0.name.contains("a") }

struct OS: OptionSet { let rawValue: Int }
