# What the Swift compiler links from Swift's LLVM fork that upstream LLVM 23
# lacks. Added by Swift's CMake when SWIFT_LLVM23_SHIM_DIR is set.
#
# - Ported as they are from the fork (FORK-COMMIT): prefix mapping, the
#   sandboxing file system, pointer-authentication globals, the index store
#   writers and the Objective-C method reference JSON.
# - cas-unavailable.cpp: the compilation cache's entry points, which report
#   that the cache needs Swift's LLVM.

add_library(swiftLLVM23Shim STATIC
  llvm/PrefixMapper.cpp
  llvm/SandboxingFileSystem.cpp
  llvm/GlobalPtrAuthInfo.cpp
  clang/Index/IndexDataStoreUtils.cpp
  clang/Index/IndexRecordWriter.cpp
  clang/Index/IndexUnitWriter.cpp
  clang/ObjCMethodReferenceInfo.cpp
  cas-unavailable.cpp)

# Like LLVM and Swift's host libraries: no RTTI, no exceptions.
target_compile_options(swiftLLVM23Shim PRIVATE -fno-rtti -fno-exceptions)

target_include_directories(swiftLLVM23Shim PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/clang/Index)

# The C++ flags of the Swift build already give the shim headers and the
# prefix header (CMAKE_CXX_FLAGS).
target_link_libraries(swiftLLVM23Shim PUBLIC
  LLVMCAS
  LLVMCore
  LLVMSupport
  clangAST
  clangBasic
  clangSerialization)

# swiftBasic links it, so it goes into Swift's exported targets like
# swiftBasic does (add_swift_host_library).
swift_is_installing_component(dev is_installing)
if(NOT is_installing)
  set_property(GLOBAL APPEND PROPERTY SWIFT_BUILDTREE_EXPORTS swiftLLVM23Shim)
else()
  swift_install_in_component(TARGETS swiftLLVM23Shim
    ARCHIVE DESTINATION lib${LLVM_LIBDIR_SUFFIX} COMPONENT dev)
  set_property(GLOBAL APPEND PROPERTY SWIFT_EXPORTS swiftLLVM23Shim)
endif()
