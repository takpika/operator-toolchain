// Macros the iOS SDK's SwiftUI and DeveloperToolsSupport declare, for compiling on a device, where Apple's
// implementations (Mac plugins, not published) cannot run. Written from what the macros' declarations promise and
// what their expansions do, using only public SwiftUI API:
//   @State, @Entry, @Animatable (and the helper macros their expansions use), #Preview, @Previewable.
// Where Apple's expansion uses SwiftUI's private fast paths (@State on private properties keeps its initial value
// in static storage), these expand to the plain form instead, which behaves the same.

import SwiftDiagnostics
import SwiftSyntax
import SwiftSyntaxBuilder
import SwiftSyntaxMacros

struct MacroMessage: DiagnosticMessage {
  let message: String
  let diagnosticID: MessageID
  let severity: DiagnosticSeverity
  init(_ message: String, _ severity: DiagnosticSeverity = .error) {
    self.message = message
    self.severity = severity
    self.diagnosticID = MessageID(domain: "OperatorSwiftUIMacros", id: message)
  }
}

struct MacroError: Error, CustomStringConvertible {
  let description: String
  init(_ description: String) { self.description = description }
}

/// The single `name: Type = value` a property macro is attached to.
struct StoredProperty {
  let decl: VariableDeclSyntax
  let name: String
  let type: TypeSyntax?
  let initializer: ExprSyntax?

  init(_ declaration: some SyntaxProtocol, macro: String) throws {
    guard let decl = declaration.as(VariableDeclSyntax.self) else {
      throw MacroError("@\(macro) can only be applied to a property")
    }
    guard decl.bindings.count == 1, let binding = decl.bindings.first,
      let pattern = binding.pattern.as(IdentifierPatternSyntax.self)
    else {
      throw MacroError("@\(macro) can only be applied to a single property")
    }
    self.decl = decl
    self.name = pattern.identifier.trimmedDescription
    self.type = binding.typeAnnotation?.type.trimmed
    self.initializer = binding.initializer?.value.trimmed
  }

  /// The property's access modifier (`private`, `public`, ...), or "" for the default.
  var access: String {
    for modifier in decl.modifiers {
      switch modifier.name.tokenKind {
      case .keyword(.private), .keyword(.fileprivate), .keyword(.internal), .keyword(.public),
        .keyword(.package), .keyword(.open):
        if modifier.detail == nil { return modifier.name.text + " " }
      default: break
      }
    }
    return ""
  }

  var isOptional: Bool {
    guard let type else { return false }
    if type.is(OptionalTypeSyntax.self) || type.is(ImplicitlyUnwrappedOptionalTypeSyntax.self) { return true }
    if let named = type.as(IdentifierTypeSyntax.self), named.name.text == "Optional" { return true }
    if let member = type.as(MemberTypeSyntax.self), member.name.text == "Optional" { return true }
    return false
  }

  /// The type without its outer `?` / `Optional<>`.
  var unwrappedType: TypeSyntax? {
    guard let type else { return nil }
    if let optional = type.as(OptionalTypeSyntax.self) { return optional.wrappedType.trimmed }
    if let optional = type.as(ImplicitlyUnwrappedOptionalTypeSyntax.self) { return optional.wrappedType.trimmed }
    if let named = type.as(IdentifierTypeSyntax.self), named.name.text == "Optional",
      let argument = named.genericArgumentClause?.arguments.first
    {
      return TypeSyntax(stringLiteral: argument.argument.trimmedDescription)
    }
    return type
  }
}

/// The value given as `@Macro(label: value)`, if any.
func attributeArgument(_ node: AttributeSyntax, labels: Set<String>) -> ExprSyntax? {
  guard case .argumentList(let arguments)? = node.arguments else { return nil }
  for argument in arguments where labels.contains(argument.label?.text ?? "") {
    return argument.expression.trimmed
  }
  return nil
}

// MARK: - @State

/// `@State var name: T = value` becomes a computed property over a stored `SwiftUI.State<T>` named `_name`, with
/// `$name` projecting its binding — what the `State` property wrapper did before it became a macro.
public struct StateMacro: AccessorMacro, PeerMacro {
  public static func expansion(
    of node: AttributeSyntax, providingAccessorsOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [AccessorDeclSyntax] {
    let property = try StoredProperty(declaration, macro: "State")
    let storage = "_" + property.name
    return [
      """
      @storageRestrictions(initializes: \(raw: storage))
      init(initialValue) {
          \(raw: storage) = SwiftUICore.State(initialValue: initialValue)
      }
      """,
      "get { \(raw: storage).wrappedValue }",
      "nonmutating set { \(raw: storage).wrappedValue = newValue }",
    ]
  }

  public static func expansion(
    of node: AttributeSyntax, providingPeersOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [DeclSyntax] {
    let property = try StoredProperty(declaration, macro: "State")
    let storage = "_" + property.name
    var value = attributeArgument(node, labels: ["initialValue", "wrappedValue"]) ?? property.initializer
    if value == nil, property.isOptional { value = "nil" }
    let stateType = property.type.map { "SwiftUICore.State<\($0)>" } ?? "SwiftUICore.State"

    var peers: [DeclSyntax] = []
    if let value {
      peers.append("private var \(raw: storage) = \(raw: stateType)(initialValue: \(value))")
    } else if property.type != nil {
      peers.append("private var \(raw: storage): \(raw: stateType)")
    } else {
      throw MacroError("@State needs a type or an initial value")
    }
    if let type = property.type {
      peers.append(
        "\(raw: property.access)var $\(raw: property.name): SwiftUICore.Binding<\(type)> { \(raw: storage).projectedValue }"
      )
    } else if let value {
      // No written type: take it from the initial value (the attribute turns this into `get`).
      peers.append(
        """
        @SwiftUICore._PropertyWrapperProjectedValue
        \(raw: property.access)var $\(raw: property.name) = SwiftUICore.State(initialValue: \(value)).projectedValue
        """
      )
    }
    return peers
  }
}

/// `@_PropertyWrapperProjectedValue var $name = ...` reads `_name.projectedValue`.
public struct ProjectedValueMacro: AccessorMacro {
  public static func expansion(
    of node: AttributeSyntax, providingAccessorsOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [AccessorDeclSyntax] {
    let property = try StoredProperty(declaration, macro: "_PropertyWrapperProjectedValue")
    let name = property.name.hasPrefix("$") ? String(property.name.dropFirst()) : property.name
    return ["get { _\(raw: name).projectedValue }"]
  }
}

// MARK: - @Entry

/// `@Entry var name: T = value` in an extension of EnvironmentValues, Transaction, ContainerValues or
/// FocusedValues: a private key type whose default is the value, and the property reads and writes through it.
public struct EntryMacro: AccessorMacro, PeerMacro {
  public static func expansion(
    of node: AttributeSyntax, providingAccessorsOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [AccessorDeclSyntax] {
    let property = try StoredProperty(declaration, macro: "Entry")
    let key = "__Key_" + property.name
    return [
      "get { self[\(raw: key).self] }",
      "set { self[\(raw: key).self] = newValue }",
    ]
  }

  public static func expansion(
    of node: AttributeSyntax, providingPeersOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [DeclSyntax] {
    let property = try StoredProperty(declaration, macro: "Entry")
    let key = "__Key_" + property.name
    let container = context.lexicalContext.lazy.compactMap { syntax -> String? in
      if let ext = syntax.as(ExtensionDeclSyntax.self) { return ext.extendedType.trimmedDescription }
      if let type = syntax.as(StructDeclSyntax.self) { return type.name.text }
      return nil
    }.first.map { $0.split(separator: ".").last.map(String.init) ?? $0 }

    if container == "FocusedValues" {
      guard let value = property.unwrappedType, property.isOptional else {
        throw MacroError("@Entry in FocusedValues needs an optional type")
      }
      return ["private struct \(raw: key): SwiftUI.FocusedValueKey { typealias Value = \(value) }"]
    }
    let keyProtocol: String
    switch container {
    case "EnvironmentValues": keyProtocol = "SwiftUICore.EnvironmentKey"
    case "Transaction": keyProtocol = "SwiftUICore.TransactionKey"
    case "ContainerValues": keyProtocol = "SwiftUICore.ContainerValueKey"
    default:
      throw MacroError(
        "@Entry can only be used in an extension of EnvironmentValues, Transaction, ContainerValues or FocusedValues")
    }
    var value = property.initializer
    if value == nil, property.isOptional { value = "nil" }
    guard let value else { throw MacroError("@Entry needs an initial value") }
    if let type = property.type {
      // Computed, as in SwiftUI: the default is made afresh each time it is needed.
      return ["private struct \(raw: key): \(raw: keyProtocol) { static var defaultValue: \(type) { \(value) } }"]
    }
    return ["private struct \(raw: key): \(raw: keyProtocol) { static let defaultValue = \(value) }"]
  }
}

/// `@__EntryDefaultValue static var defaultValue: T = value` becomes `{ get { value } }`.
public struct EntryDefaultValueMacro: AccessorMacro {
  public static func expansion(
    of node: AttributeSyntax, providingAccessorsOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [AccessorDeclSyntax] {
    let property = try StoredProperty(declaration, macro: "__EntryDefaultValue")
    guard let value = property.initializer ?? (property.isOptional ? "nil" : nil) else {
      throw MacroError("defaultValue needs an initial value")
    }
    return ["get { \(value) }"]
  }
}

/// `#_SwiftUIEntryTypeCheck(...)`: SwiftUI's advice about costly defaults; nothing to check here.
public struct EntryTypeCheckMacro: ExpressionMacro {
  public static func expansion(
    of node: some FreestandingMacroExpansionSyntax, in context: some MacroExpansionContext
  ) throws -> ExprSyntax { "()" }
}

// MARK: - @Animatable

/// The stored, settable properties of a type that `@Animatable` animates (all but `@AnimatableIgnored` ones).
func animatableProperties(_ declaration: some DeclGroupSyntax) -> [String] {
  var names: [String] = []
  for member in declaration.memberBlock.members {
    guard let variable = member.decl.as(VariableDeclSyntax.self),
      variable.bindingSpecifier.tokenKind == .keyword(.var)
    else { continue }
    if variable.modifiers.contains(where: {
      $0.name.tokenKind == .keyword(.static) || $0.name.tokenKind == .keyword(.class)
        || $0.name.tokenKind == .keyword(.lazy)
    }) { continue }
    if variable.attributes.contains(where: {
      $0.as(AttributeSyntax.self)?.attributeName.trimmedDescription.hasSuffix("AnimatableIgnored") == true
    }) { continue }
    for binding in variable.bindings {
      guard let pattern = binding.pattern.as(IdentifierPatternSyntax.self) else { continue }
      if let accessors = binding.accessorBlock?.accessors {
        // Computed properties are skipped; observers (willSet/didSet) keep a property stored.
        if case .accessors(let list) = accessors {
          let stored = list.allSatisfy {
            $0.accessorSpecifier.tokenKind == .keyword(.willSet) || $0.accessorSpecifier.tokenKind == .keyword(.didSet)
          }
          if !stored { continue }
        } else {
          continue
        }
      }
      names.append(pattern.identifier.trimmedDescription)
    }
  }
  return names
}

/// `AnimatablePair(a, AnimatablePair(b, c))` over `parts`, and the matching paths into it (`.first`, `.second.first`, ...).
func animatablePair(_ parts: [String]) -> String {
  if parts.count == 1 { return parts[0] }
  return "SwiftUICore.AnimatablePair(\(parts[0]), \(animatablePair(Array(parts.dropFirst()))))"
}
func animatablePairPaths(_ count: Int) -> [String] {
  if count == 1 { return [""] }
  return [".first"] + animatablePairPaths(count - 1).map { ".second" + $0 }
}

/// `@Animatable struct S { var a: Double; var b: CGFloat }` conforms S to Animatable with `animatableData` made of
/// its stored properties. The data's type is inferred from a private property that `#_SwiftUIAnimatableDataProperty`
/// declares (a member macro cannot name new members other than `animatableData`).
public struct AnimatableValuesMacro: MemberMacro, ExtensionMacro {
  public static func expansion(
    of node: AttributeSyntax, providingMembersOf declaration: some DeclGroupSyntax,
    conformingTo protocols: [TypeSyntax], in context: some MacroExpansionContext
  ) throws -> [DeclSyntax] {
    let names = animatableProperties(declaration)
    let storage = context.makeUniqueName("_animatableData").text
    let description = ([storage] + names).joined(separator: ",")
    return [
      "#_SwiftUIAnimatableDataProperty(animatableMacroContext: \(literal: description), kind: SwiftUICore._animatableMacroKind())",
      """
      nonisolated var animatableData: some VectorArithmetic {
          get { \(raw: storage) }
          set {
              nonisolated func inferType<T, U>(_ t: T) -> U { t as! U }
              \(raw: storage) = inferType(newValue)
          }
      }
      """,
    ]
  }

  public static func expansion(
    of node: AttributeSyntax, attachedTo declaration: some DeclGroupSyntax,
    providingExtensionsOf type: some TypeSyntaxProtocol, conformingTo protocols: [TypeSyntax],
    in context: some MacroExpansionContext
  ) throws -> [ExtensionDeclSyntax] {
    if protocols.isEmpty { return [] }
    return [try ExtensionDeclSyntax("extension \(type.trimmed): nonisolated SwiftUICore.Animatable {}")]
  }
}

/// `#_SwiftUIAnimatableDataProperty(animatableMacroContext: "storage,a,b", kind: ...)` declares the storage whose
/// type is the animatable data of properties a and b (both SwiftUI's `kind`s expand alike: AnimatablePair exists
/// on every version).
public struct AnimatableDataPropertyMacro: DeclarationMacro {
  public static func expansion(
    of node: some FreestandingMacroExpansionSyntax, in context: some MacroExpansionContext
  ) throws -> [DeclSyntax] {
    guard let argument = node.arguments.first(where: { $0.label?.text == "animatableMacroContext" }),
      let literal = argument.expression.as(StringLiteralExprSyntax.self),
      let text = literal.representedLiteralValue
    else { throw MacroError("missing animatableMacroContext") }
    let parts = text.split(separator: ",").map(String.init)
    guard let storage = parts.first else { throw MacroError("missing animatableMacroContext") }
    let names = Array(parts.dropFirst())
    if names.isEmpty {
      return ["private nonisolated var \(raw: storage) = SwiftUICore.EmptyAnimatableData()"]
    }
    let lets = names.map { "let \($0) = #_SwiftUIAnimatableProperty(Self[_animatableType: \\.\($0)])" }
    return [
      """
      @SwiftUICore._AnimatablePairData
      private nonisolated var \(raw: storage) = {
          \(raw: lets.joined(separator: "\n"))
          return \(raw: animatablePair(names.map { "\($0).zero" }))
      }()
      """
    ]
  }
}

/// `@_AnimatablePairData` on that storage: reads and writes the animated properties themselves.
public struct AnimatablePairDataMacro: AccessorMacro {
  public static func expansion(
    of node: AttributeSyntax, providingAccessorsOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [AccessorDeclSyntax] {
    let property = try StoredProperty(declaration, macro: "_AnimatablePairData")
    // The names are the `let name = ...` lines of the initializer's closure.
    var names: [String] = []
    if let call = property.initializer?.as(FunctionCallExprSyntax.self),
      let closure = call.calledExpression.as(ClosureExprSyntax.self)
    {
      for statement in closure.statements {
        if let variable = statement.item.as(VariableDeclSyntax.self),
          let pattern = variable.bindings.first?.pattern.as(IdentifierPatternSyntax.self)
        {
          names.append(pattern.identifier.text)
        }
      }
    }
    if names.isEmpty { return [] }
    let values = names.map { "self[_animatableValue: \\.\($0)]" }
    let sets = zip(names, animatablePairPaths(names.count)).map {
      "self[_animatableValue: \\.\($0.0)] = newValue\($0.1)"
    }
    return [
      "get { \(raw: animatablePair(values)) }",
      """
      set {
          \(raw: sets.joined(separator: "\n"))
      }
      """,
    ]
  }
}

/// `#_SwiftUIAnimatableProperty(Self[_animatableType: \.a])`: the type of a's animatable data, as given.
public struct AnimatablePropertyMacro: ExpressionMacro {
  public static func expansion(
    of node: some FreestandingMacroExpansionSyntax, in context: some MacroExpansionContext
  ) throws -> ExprSyntax {
    guard let argument = node.arguments.first?.expression else { throw MacroError("missing argument") }
    return argument.trimmed
  }
}

/// The same for a property that is not animatable (the declaration chosen when its type is neither
/// VectorArithmetic nor Animatable).
public struct InvalidAnimatablePropertyMacro: ExpressionMacro {
  public static func expansion(
    of node: some FreestandingMacroExpansionSyntax, in context: some MacroExpansionContext
  ) throws -> ExprSyntax {
    var name = "this property"
    if let argument = node.arguments.first?.expression,
      let keyPath = argument.as(SubscriptCallExprSyntax.self)?.arguments.first?.expression.as(KeyPathExprSyntax.self)
    {
      name = "'" + keyPath.components.trimmedDescription.trimmingPrefix(".") + "'"
    }
    context.diagnose(
      Diagnostic(
        node: node,
        message: MacroMessage("@Animatable cannot animate \(name): its type is not animatable; mark it @AnimatableIgnored")))
    return "SwiftUICore.EmptyAnimatableData.self"
  }
}

/// `@AnimatableIgnored` only marks a property for `@Animatable`.
public struct AnimatableIgnoredMacro: AccessorMacro {
  public static func expansion(
    of node: AttributeSyntax, providingAccessorsOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [AccessorDeclSyntax] { [] }
}

extension String {
  fileprivate func trimmingPrefix(_ prefix: String) -> String {
    hasPrefix(prefix) ? String(dropFirst(prefix.count)) : self
  }
}

// MARK: - #Preview

/// `#Preview { ... }` registers a preview for Xcode's canvas, which an app built on the device never shows: it
/// expands to nothing. (`@Previewable` inside it is the same.)
public struct PreviewMacro: DeclarationMacro {
  public static func expansion(
    of node: some FreestandingMacroExpansionSyntax, in context: some MacroExpansionContext
  ) throws -> [DeclSyntax] { [] }
}

public struct PreviewableMacro: PeerMacro {
  public static func expansion(
    of node: AttributeSyntax, providingPeersOf declaration: some DeclSyntaxProtocol,
    in context: some MacroExpansionContext
  ) throws -> [DeclSyntax] { [] }
}
