//===- cas-unavailable.cpp - Swift's CAS entry points on upstream LLVM ----===//
//
// Swift's LLVM fork has a compilation cache (CAS file systems, include trees,
// cached compile job results). Upstream LLVM 23 has only the CAS object store.
// The Swift compiler built here never turns caching on: creating the CAS
// databases fails with this error, and the scanner and the frontend report it.
// The rest of these entry points are only reached with a CAS, so they return
// the same error.
//
//===----------------------------------------------------------------------===//

#include "clang/CAS/IncludeTree.h"
#include "clang/Frontend/CompileJobCacheResult.h"
#include "llvm/CAS/CASConfiguration.h"
#include "llvm/CAS/CASExportingOutputBackend.h"
#include "llvm/CAS/CASFileSystem.h"
#include "llvm/CAS/CASProvidingFileSystem.h"
#include "llvm/CASUtil/Utils.h"
#include "llvm/Support/Errc.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/VirtualFileSystem.h"

using namespace llvm;

static Error unavailable() {
  return createStringError(
      errc::not_supported,
      "the compilation cache (CAS) needs Swift's LLVM; this Swift compiler is "
      "built on upstream LLVM 23 without it");
}

// llvm::cas

const char cas::CASBackedFile::ID = 0;
const char cas::CASBackedFileSystem::ID = 0;

Expected<cas::ObjectRef>
cas::CASBackedFileSystem::getObjectRefForFileContent(const Twine &) {
  return unavailable();
}

Expected<std::unique_ptr<vfs::FileSystem>>
cas::createCASFileSystem(std::shared_ptr<ObjectStore>, const CASID &,
                         sys::path::Style) {
  return unavailable();
}

Expected<std::unique_ptr<vfs::FileSystem>>
cas::createCASFileSystem(ObjectStore &, const CASID &, sys::path::Style) {
  return unavailable();
}

std::unique_ptr<vfs::FileSystem> cas::createCASProvidingFileSystem(
    std::shared_ptr<ObjectStore>, IntrusiveRefCntPtr<vfs::FileSystem> FS) {
  // Nothing ingests files without a CAS: the files as they are.
  return std::make_unique<vfs::ProxyFileSystem>(std::move(FS));
}

Expected<std::pair<std::shared_ptr<cas::ObjectStore>,
                   std::shared_ptr<cas::ActionCache>>>
cas::CASConfiguration::createDatabases() const {
  return unavailable();
}

void cas::CASExportingOutputBackend::anchor() {}

Error cas::CASExportingOutputBackend::writeObject(
    const Twine &, ObjectProxy, std::optional<vfs::OutputConfig>) {
  return unavailable();
}

Expected<std::unique_ptr<vfs::OutputFileImpl>>
cas::CASExportingOutputBackend::createFileImpl(
    StringRef, std::optional<vfs::OutputConfig>) {
  return unavailable();
}

Error cas::writeCASHashXAttr(const CASID &, const Twine &) {
  return unavailable();
}

// clang::cas

using namespace clang::cas;

struct CompileJobCacheResult::Builder::PrivateImpl {};

CompileJobCacheResult::Builder::Builder() : Impl(*new PrivateImpl) {}
CompileJobCacheResult::Builder::~Builder() { delete &Impl; }
void CompileJobCacheResult::Builder::addOutput(OutputKind, ObjectRef) {}
Expected<cas::ObjectRef>
CompileJobCacheResult::Builder::build(cas::ObjectStore &) {
  return unavailable();
}

Error CompileJobCacheResult::forEachOutput(
    function_ref<Error(Output)>) const {
  return unavailable();
}

char CompileJobResultSchema::ID = 0;

Expected<CompileJobResultSchema>
CompileJobResultSchema::create(cas::ObjectStore &) {
  return unavailable();
}

Expected<CompileJobCacheResult>
CompileJobResultSchema::load(cas::ObjectRef) const {
  return unavailable();
}

bool CompileJobResultSchema::isRootNode(const cas::ObjectProxy &) const {
  return false;
}

bool CompileJobResultSchema::isNode(const cas::ObjectProxy &) const {
  return false;
}

Expected<IncludeTree::File> IncludeTree::File::create(cas::ObjectStore &,
                                                      StringRef,
                                                      cas::ObjectRef) {
  return unavailable();
}

Expected<IncludeTree::FileList>
IncludeTree::FileList::create(cas::ObjectStore &, ArrayRef<FileEntry>,
                              ArrayRef<cas::ObjectRef>) {
  return unavailable();
}

Expected<IncludeTree::FileList> IncludeTree::FileList::get(cas::ObjectStore &,
                                                           cas::ObjectRef) {
  return unavailable();
}

Expected<IncludeTreeRoot> IncludeTreeRoot::get(cas::ObjectStore &,
                                               cas::ObjectRef) {
  return unavailable();
}

Expected<IntrusiveRefCntPtr<vfs::FileSystem>>
clang::cas::createIncludeTreeFileSystem(IncludeTree::FileList &) {
  return unavailable();
}
