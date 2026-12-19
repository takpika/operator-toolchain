// Read first by every C++ file of the Swift compiler built on upstream LLVM 23 (-include). Swift's LLVM fork declares
// these in headers that upstream LLVM has without them (clang/Basic/LLVM.h, llvm/MC/MCTargetOptions.h).
#pragma once
#ifdef __cplusplus
#include "llvm/CAS/ActionCache.h"
#include "llvm/CAS/CASReference.h"
#include "llvm/CAS/ObjectStore.h"
namespace clang::cas {
using llvm::cas::ActionCache;
using llvm::cas::CASID;
using llvm::cas::ObjectProxy;
using llvm::cas::ObjectRef;
using llvm::cas::ObjectStore;
} // namespace clang::cas
namespace llvm {
enum class CASBackendMode { Native, CASID, Verify };
} // namespace llvm
// Clang's availability domains (availability_domain attributes) are in Swift's clang only; Apple's SDK headers do
// not use them. Here no declaration is ever a domain.
#include "llvm/ADT/StringRef.h"
#include <utility>
namespace clang {
class ASTContext;
class Decl;
class ImplicitCastExpr;
enum class FeatureAvailKind { None, Available, Unavailable, Dynamic, AlwaysAvailable };
} // namespace clang
namespace swift_llvm23 {
struct AvailabilityDomainInfo {
  clang::FeatureAvailKind Kind = clang::FeatureAvailKind::None;
  clang::Decl *Decl = nullptr;
  clang::ImplicitCastExpr *Call = nullptr;
  bool IsDeprecated = false;
  bool isInvalid() const { return Kind == clang::FeatureAvailKind::None; }
};
inline AvailabilityDomainInfo getFeatureAvailInfo(const clang::ASTContext &, llvm::StringRef) { return {}; }
inline std::pair<llvm::StringRef, AvailabilityDomainInfo> getFeatureAvailInfo(const clang::ASTContext &,
                                                                               clang::Decl *) {
  return {};
}
} // namespace swift_llvm23
// Swift's LLVM numbers its swiftcorocc calling convention 129. Upstream LLVM 23 lacks it, and the compiler here never
// selects it (getIsCoroCCSupported); the name is only compared against.
namespace llvm::CallingConv {
enum : unsigned { SwiftCoro = 129 };
} // namespace llvm::CallingConv
// Swift's LLVM has Triple::supportsDebugEntryValues (the targets clang emits
// call-site info for).
#include "llvm/TargetParser/Triple.h"
namespace swift_llvm23 {
inline bool supportsDebugEntryValues(const llvm::Triple &T) {
  switch (T.getArch()) {
  case llvm::Triple::x86:
  case llvm::Triple::x86_64:
  case llvm::Triple::aarch64:
  case llvm::Triple::arm:
  case llvm::Triple::armeb:
  case llvm::Triple::mips:
  case llvm::Triple::mipsel:
  case llvm::Triple::mips64:
  case llvm::Triple::mips64el:
  case llvm::Triple::riscv32:
  case llvm::Triple::riscv64:
    return true;
  default:
    return false;
  }
}
} // namespace swift_llvm23
#endif
