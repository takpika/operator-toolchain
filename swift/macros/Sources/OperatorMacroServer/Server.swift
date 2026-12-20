// A macro plugin server linked into the compiler, for a host that cannot load plugin libraries (the app on iOS).
// The compiler (lib/AST/PluginRegistry.cpp, patched) finds it through two weak C symbols:
//   swift_builtin_macro_plugin_modules()          the macro modules it implements, comma-separated
//   swift_builtin_macro_plugins_handle_message()  the same messages swift-plugin-server takes
// and treats those modules as library plugins already loaded.

@_spi(PluginMessage) import SwiftCompilerPluginMessageHandling
import SwiftSyntaxMacros
import ObservationMacros
import SwiftMacros
import FoundationMacros
import OperatorSwiftUIMacros

#if canImport(Darwin)
  import Darwin
#endif

/// Every macro this server implements, by the module and type names the SDK's `#externalMacro` declarations use.
let builtinMacros: [String: [String: Macro.Type]] = [
  "ObservationMacros": [
    "ObservableMacro": ObservableMacro.self,
    "ObservationTrackedMacro": ObservationTrackedMacro.self,
    "ObservationIgnoredMacro": ObservationIgnoredMacro.self,
  ],
  "SwiftMacros": [
    "OptionSetMacro": OptionSetMacro.self,
    "TaskLocalMacro": TaskLocalMacro.self,
    "DebugDescriptionMacro": DebugDescriptionMacro.self,
    "_DebugDescriptionPropertyMacro": _DebugDescriptionPropertyMacro.self,
    "DistributedResolvableMacro": DistributedResolvableMacro.self,
    "SwiftifyImportMacro": SwiftifyImportMacro.self,
    "SwiftifyImportProtocolMacro": SwiftifyImportProtocolMacro.self,
    "DeriveCaseIterableMacro": DeriveCaseIterableMacro.self,
    "DeriveComparableMacro": DeriveComparableMacro.self,
    "DeriveEquatableMacro": DeriveEquatableMacro.self,
    "DeriveHashableMacro": DeriveHashableMacro.self,
    "DeriveRawRepresentableMacro": DeriveRawRepresentableMacro.self,
  ],
  "FoundationMacros": [
    "PredicateMacro": PredicateMacro.self,
    "ExpressionMacro": FoundationMacros.ExpressionMacro.self,
    "BundleMacro": BundleMacro.self,
  ],
  "SwiftUIMacros": [
    "StateMacro": StateMacro.self,
    "ProjectedValueMacro": ProjectedValueMacro.self,
    "EntryMacro": EntryMacro.self,
    "EntryDefaultValueMacro": EntryDefaultValueMacro.self,
    "EntryTypeCheckMacro": EntryTypeCheckMacro.self,
    "EntryTypeCheckClassMacro": EntryTypeCheckMacro.self,
    "AnimatableValuesMacro": AnimatableValuesMacro.self,
    "AnimatablePairDataPropertyMacro": AnimatableDataPropertyMacro.self,
    "AnimatableValuesDataPropertyMacro": AnimatableDataPropertyMacro.self,
    "AnimatablePairDataMacro": AnimatablePairDataMacro.self,
    "AnimatableValuesDataMacro": AnimatablePairDataMacro.self,
    "AnimatablePropertyMacro": AnimatablePropertyMacro.self,
    "InvalidAnimatablePropertyMacro": InvalidAnimatablePropertyMacro.self,
    "AnimatableIgnoredMacro": AnimatableIgnoredMacro.self,
  ],
  "PreviewsMacros": [
    "SwiftUIView": PreviewMacro.self,
    "SwiftUIViewGroup_1": PreviewMacro.self,
    "KitViewMacro": PreviewMacro.self,
    "PreviewCommonGroup": PreviewMacro.self,
    "Common": PreviewMacro.self,
    "Previewable": PreviewableMacro.self,
  ],
]

struct BuiltinMacroProvider: PluginProvider {
  struct NotFound: Error, CustomStringConvertible {
    let description: String
  }

  func resolveMacro(moduleName: String, typeName: String) throws -> Macro.Type {
    if let macro = builtinMacros[moduleName]?[typeName] { return macro }
    throw NotFound(description: "macro '\(moduleName).\(typeName)' is not implemented on this device")
  }

  func loadPluginLibrary(libraryPath: String, moduleName: String) throws {
    // The compiler names the module's library "<builtin>/Module"; the module is part of this server.
    guard builtinMacros[moduleName] != nil else {
      throw NotFound(description: "no builtin macro module '\(moduleName)'")
    }
  }

  var features: [PluginFeature] { [.loadPluginLibrary] }
}

// The compiler may expand macros from several jobs at once (in-process jobs), so messages are handled one at a time.
nonisolated(unsafe) let builtinHandler = PluginProviderMessageHandler(provider: BuiltinMacroProvider())
nonisolated(unsafe) let builtinLock: UnsafeMutablePointer<pthread_mutex_t> = {
  let lock = UnsafeMutablePointer<pthread_mutex_t>.allocate(capacity: 1)
  pthread_mutex_init(lock, nil)
  return lock
}()

let builtinModuleList: UnsafeMutablePointer<CChar> = strdup(builtinMacros.keys.sorted().joined(separator: ","))!

@_cdecl("swift_builtin_macro_plugin_modules")
public func builtinMacroPluginModules() -> UnsafePointer<CChar> {
  UnsafePointer(builtinModuleList)
}

/// Same contract as swift_inproc_plugins_handle_message: the caller frees the `malloc`ed output; true means error.
@_cdecl("swift_builtin_macro_plugins_handle_message")
public func builtinMacroPluginsHandleMessage(
  _ inputData: UnsafePointer<UInt8>!, _ inputLength: Int,
  _ outputData: UnsafeMutablePointer<UnsafeMutablePointer<UInt8>?>!,
  _ outputLength: UnsafeMutablePointer<Int>!
) -> Bool {
  func fill(_ bytes: UnsafeBufferPointer<UInt8>) {
    let buffer = malloc(max(bytes.count, 1))!.assumingMemoryBound(to: UInt8.self)
    if let base = bytes.baseAddress { buffer.initialize(from: base, count: bytes.count) }
    outputData.pointee = buffer
    outputLength.pointee = bytes.count
  }
  pthread_mutex_lock(builtinLock)
  defer { pthread_mutex_unlock(builtinLock) }
  do {
      let request = try JSON.decode(
        HostToPluginMessage.self, from: UnsafeBufferPointer(start: inputData, count: inputLength))
      let response = try JSON.encode(builtinHandler.handleMessage(request))
      response.withUnsafeBufferPointer(fill)
      return false
    } catch {
      var message = "Internal Error: \(error)"
      message.withUTF8(fill)
      return true
  }
}
