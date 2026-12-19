//===- ObjCMethodReferenceInfo.cpp ----------------------------------------===//
//
// clang::serializeObjCMethodReferencesAsJson, from Swift's LLVM fork
// (clang/lib/AST/ASTContext.cpp, see FORK-COMMIT); upstream LLVM 23 does not
// have it.
//
//===----------------------------------------------------------------------===//

#include "clang/AST/ObjCMethodReferenceInfo.h"
#include "clang/AST/ASTContext.h"
#include "clang/AST/DeclObjC.h"
#include "clang/AST/Mangle.h"
#include "llvm/Support/JSON.h"
#include <array>

using namespace clang;
using llvm::StringRef;

static StringRef selectMethodKey(const clang::ObjCMethodDecl *clangD) {
  assert(clangD);
  if (clangD->isInstanceMethod())
    return "instance_method";
  assert(clangD->isClassMethod() && "must be a class method");
  return "class_method";
}

static std::array<std::pair<StringRef, StringRef>, 2>
selectMethodOwnerKey(const clang::NamedDecl *clangD) {
  assert(clangD);
  if (isa<clang::ObjCInterfaceDecl>(clangD))
    return {{{"interface_type", clangD->getName()}, {}}};
  if (isa<clang::ObjCImplementationDecl>(clangD))
    return {{{"implementation_type", clangD->getName()}, {}}};
  if (auto *Cat = dyn_cast<clang::ObjCCategoryDecl>(clangD))
    return {{{"interface_type", Cat->getClassInterface()->getName()},
             {"category_type", Cat->getName()}}};
  if (auto *Cat = dyn_cast<clang::ObjCCategoryImplDecl>(clangD))
    return {{{"interface_type",
              Cat->getCategoryDecl()->getClassInterface()->getName()},
             {"category_implementation_type", Cat->getName()}}};
  if (isa<clang::ObjCProtocolDecl>(clangD))
    return {{{"protocol_type", clangD->getName()}, {}}};
  llvm_unreachable("unknown method owner");
}

void clang::serializeObjCMethodReferencesAsJson(
    const clang::ObjCMethodReferenceInfo &Info, llvm::raw_ostream &OS) {
  llvm::json::OStream Out(OS, /*IndentSize=*/4);
  Out.object([&] {
    Out.attribute(Info.ToolName, Info.ToolVersion);
    Out.attribute("format-version", Info.FormatVersion);
    Out.attribute("target", Info.Target);
    if (!Info.TargetVariant.empty())
      Out.attribute("target-variant", Info.TargetVariant);
    Out.attributeArray("references", [&] {
      for (auto &Ref : Info.References) {
        unsigned FileID = Ref.first;
        for (const clang::ObjCMethodDecl *clangD : Ref.second) {
          auto &SM = clangD->getASTContext().getSourceManager();
          clang::SourceLocation Loc = clangD->getLocation();
          if (!Loc.isValid())
            continue;
          Out.object([&] {
            if (auto *parent =
                    dyn_cast_or_null<clang::NamedDecl>(clangD->getParent())) {
              std::array<std::pair<StringRef, StringRef>, 2> OwnerInfo =
                  selectMethodOwnerKey(parent);
              for (auto I : OwnerInfo)
                if (I.first.data())
                  Out.attribute(I.first, I.second);
            }

            std::string MangledMethodName;
            llvm::raw_string_ostream Out2(MangledMethodName);
            std::unique_ptr<MangleContext> Mangler(
                clangD->getASTContext().createMangleContext());
            Mangler->mangleObjCMethodName(clangD, Out2,
                                          /*includePrefixByte=*/false, true);
            Out.attribute(selectMethodKey(clangD), MangledMethodName);
            Out.attribute("declared_at", Loc.printToString(SM));
            Out.attribute("referenced_at_file_id", FileID);
          });
        }
      }
    });

    Out.attributeArray("fileMap", [&] {
      for (unsigned I = 0, N = Info.FilePaths.size(); I != N; I++) {
        Out.object([&] {
          Out.attribute("file_id", I + 1);
          Out.attribute("file_path", Info.FilePaths[I]);
        });
      }
    });
  });
}
