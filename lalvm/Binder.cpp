// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2026 The LALVM Project

#include "lalvm/Binder.h"
#include "lalvm/Support.h"

#include "ada/Dialect.h"
#include "frontend/AST.h"
#include "frontend/DiagnosticPrinter.h"

#include "mlir/Dialect/LLVMIR/LLVMDialect.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/MLIRContext.h"
#include "mlir/IR/Verifier.h"

#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/SetVector.h"
#include "llvm/ADT/StringMap.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/Path.h"

#include <optional>
#include <string>
#include <utility>

/// @todo Handle elaboration order: the closure of the main unit (its `with`
/// clauses, transitively, through the project's unit provider) (@rm{10-2},
/// @rm{10-2-1})
///
/// @todo The runtime hooks: its initialization and finalization entry points,
/// and the globals receiving `argc`, `argv` and the exit status.

namespace libadalang = frontend::libadalang;
namespace LLVM = mlir::LLVM;

namespace {

/// Represent the program to bind. `describeProgram` fills it from the main
/// unit and `emitBindModule` consumes it (it never looks at Libadalang).
struct Program {
  /// Unit name of the program to bind.
  std::string unitName;
  /// Mangled symbol of the main subprogram.
  std::string mainSymbol;
  /// Whether the main subprogram is a function.
  bool mainIsFunction;
  /// Location of the main subprogram's specification (used by every op in the
  /// bind module).
  mlir::Location loc;
};

} // namespace

/// Whether `typeExpr` designates `Standard.Integer` or one of its subtypes.
static bool isStandardInteger(ada_node &typeExpr) {
  std::optional<ada_node> decl = libadalang::designatedTypeDecl(typeExpr);
  if (!decl)
    return false;
  std::optional<ada_node> canon = libadalang::canonicalType(*decl);
  if (!canon)
    return false;
  ada_node intType = {};
  return ada_ada_node_p_int_type(&*canon, &intType) &&
         !ada_node_is_null(&intType) &&
         ada_node_is_equivalent(&*canon, &intType);
}

/// Describe the program whose main unit is `root`. The main unit must be the
/// body of a parameterless library-level subprogram returning `Integer` or
/// nothing (@rm{10-2}). Return nullopt on error.
static std::optional<Program> describeProgram(mlir::MLIRContext &context,
                                              ada_node &root) {
  auto error = [&](ada_node &at, const llvm::Twine &message) {
    mlir::emitError(libadalang::sourceLocation(context, at), message);
    return std::nullopt;
  };

  if (ada_node_kind(&root) != ada_compilation_unit)
    return error(root, "the main unit must be a single compilation unit");
  auto item = libadalang::libraryItem(root);
  if (!item)
    return error(root, "the main unit must be a library-level subprogram body");
  ada_node &body = item.value();
  if (libadalang::libraryUnitPart(body) == libadalang::LibraryUnitPart::Spec) {
    auto description =
        libadalang::describeSpec(libadalang::libraryUnitKind(body));
    return error(root, "cannot bind a " + description +
                           ": the main unit must be a subprogram body");
  }
  if (ada_node_kind(&body) != ada_subp_body)
    return error(body, "the main unit must be a subprogram body");

  ada_node spec = {};
  ada_base_subp_body_f_subp_spec(&body, &spec);

  ada_node_array params = nullptr;
  if (!ada_base_subp_spec_p_params(&spec, &params) || !params)
    return error(spec, "failed to get subprogram parameters");
  auto paramsGuard = llvm::scope_exit([&] { ada_node_array_dec_ref(params); });
  if (params->n > 0)
    return error(params->items[0],
                 "the main subprogram cannot have parameters");

  auto resultType = libadalang::subpResultType(spec);
  if (resultType && !isStandardInteger(resultType.value()))
    return error(resultType.value(), "the main function must return Integer");

  auto defName = libadalang::libraryUnitName(body);
  if (!defName)
    return std::nullopt;
  std::string symbol =
      mlir::ada::libraryLevelSymbol(libadalang::getName(&defName.value()));

  std::string unitName =
      llvm::sys::path::stem(libadalang::unitFilename(root)).str();

  return Program{unitName, symbol, resultType.has_value(),
                 libadalang::sourceLocation(context, spec)};
}

/// Emit the bind module of `program`. It contains the external declaration of
/// the main subprogram, and the `main (argc, argv)` entry point calling the
/// main subprogram and returning the exit status.
static mlir::OwningOpRef<mlir::ModuleOp>
emitBindModule(mlir::MLIRContext &context, const Program &program) {
  context.getOrLoadDialect<LLVM::LLVMDialect>();
  mlir::OpBuilder builder(&context);
  mlir::Location loc = program.loc;

  std::string moduleName = "b_" + program.unitName;
  mlir::OwningOpRef<mlir::ModuleOp> module =
      mlir::ModuleOp::create(loc, llvm::StringRef(moduleName));
  builder.setInsertionPointToEnd(module->getBody());

  mlir::Type i32Ty = builder.getI32Type();
  mlir::Type ptrTy = LLVM::LLVMPointerType::get(&context);
  mlir::Type voidTy = LLVM::LLVMVoidType::get(&context);

  auto mainSubp = LLVM::LLVMFuncOp::create(
      builder, loc, program.mainSymbol,
      LLVM::LLVMFunctionType::get(program.mainIsFunction ? i32Ty : voidTy,
                                  llvm::ArrayRef<mlir::Type>{}));

  // The two arguments are unused until the runtime stores them.
  auto mainFn = LLVM::LLVMFuncOp::create(
      builder, loc, "main", LLVM::LLVMFunctionType::get(i32Ty, {i32Ty, ptrTy}));
  mlir::Block *entry = mainFn.addEntryBlock(builder);
  builder.setInsertionPointToStart(entry);
  auto call = LLVM::CallOp::create(builder, loc, mainSubp, mlir::ValueRange{});
  mlir::Value status;
  if (program.mainIsFunction)
    status = call.getResult();
  else
    status = LLVM::ConstantOp::create(builder, loc, i32Ty,
                                      builder.getI32IntegerAttr(0));
  LLVM::ReturnOp::create(builder, loc, mlir::ValueRange{status});

  if (mlir::failed(mlir::verify(*module))) {
    module->emitError("module verification error");
    return nullptr;
  }
  return module;
}

mlir::OwningOpRef<mlir::ModuleOp> lalvm::bind(mlir::MLIRContext &context,
                                              ada_node &compilationUnit) {
  frontend::ScopedDiagnosticPrinter diagPrinter(&context);

  std::optional<Program> program = describeProgram(context, compilationUnit);
  if (!program)
    return nullptr;
  return emitBindModule(context, *program);
}

namespace {
struct CompiledUnit {
  mlir::OwningOpRef<mlir::ModuleOp> module;
  llvm::sys::TimePoint<> modified;
  mlir::DictionaryAttr fingerprints;
  mlir::ada::LibraryUnitAttr unitRecord;
  std::string path;

  mlir::LogicalResult error(const llvm::Twine &message) const {
    frontend::emitErrorDiag(path + ": " + message);
    return mlir::failure();
  }
};

mlir::FailureOr<CompiledUnit> loadCompiledUnit(mlir::MLIRContext &context,
                                               llvm::StringRef path) {
  mlir::OwningOpRef<mlir::ModuleOp> module;
  llvm::sys::fs::file_status status;
  if (auto ec = llvm::sys::fs::status(path, status)) {
    frontend::emitErrorDiag(path + ": " + ec.message());
    return mlir::failure();
  }
  if (lalvm::loadMLIRFile(path, context, module))
    return mlir::failure();
  if (!module.get().getName()) {
    frontend::emitErrorDiag(path +
                            ": compiled module must have a library unit name");
    return mlir::failure();
  }
  auto loc = mlir::dyn_cast<mlir::FusedLoc>(module.get().getLoc());
  auto metadata =
      loc ? mlir::dyn_cast_if_present<mlir::DictionaryAttr>(loc.getMetadata())
          : mlir::DictionaryAttr{};
  auto fingerprints =
      metadata ? metadata.getAs<mlir::DictionaryAttr>("ada.fingerprint")
               : mlir::DictionaryAttr{};
  auto unitRecord = metadata
                        ? metadata.getAs<mlir::ada::LibraryUnitAttr>("ada.unit")
                        : mlir::ada::LibraryUnitAttr{};
  return CompiledUnit{std::move(module), status.getLastModificationTime(),
                      fingerprints, unitRecord, path.str()};
}

std::optional<Program> describeProgram(const CompiledUnit &main) {
  auto error = [&](const llvm::Twine &message) {
    frontend::emitErrorDiag(main.path + ": " + message);
    return std::nullopt;
  };

  auto module = *main.module;
  auto name = module.getName().value();
  auto subp = module.lookupSymbol<mlir::ada::SubpOp>(name);
  if (!main.fingerprints.get("body") || !subp || !subp.isPublic() ||
      subp.isExternal())
    return error("the main unit must be a library subprogram body");

  auto profile = subp.getFunctionType();
  if (profile.getNumInputs())
    return error("the main subprogram cannot have parameters");
  if (profile.getNumResults()) {
    auto result = mlir::dyn_cast<mlir::ada::QualType>(profile.getResult(0));
    auto root = result ? mlir::ada::rootOfAdaType(subp, result.getAdaType())
                       : mlir::ada::TypeOp{};
    if (profile.getNumResults() != 1 || !root ||
        root.getSymName() != "standard.integer" ||
        !result.getMlirType().isInteger(32))
      return error("the main function must return Integer");
  }
  return Program{name.str(), subp.getMangledName(), subp.isFunction(),
                 subp.getLoc()};
}

mlir::FailureOr<const CompiledUnit *>
checkImport(const CompiledUnit &unit, mlir::ada::UnitDependencyAttr dep,
            bool body, const llvm::StringMap<CompiledUnit> &units) {
  auto name = dep.getUnit().getValue();
  if (dep.getKind() != mlir::ada::UnitDependencyKind::Import)
    return unit.error("invalid or unsupported import of @" + name);
  auto it = units.find(name);
  if (it == units.end())
    return unit.error("missing compiled module @" + name + " imported by " +
                      (body ? "body" : "spec") + " of @" +
                      unit.module.get().getName().value());

  const auto &provider = it->second;
  if (!provider.fingerprints)
    return provider.error("missing Ada fingerprints (emit the MLIR with -g)");
  auto declaration = provider.fingerprints.get("spec");
  if (!declaration)
    declaration = provider.fingerprints.get("body");
  auto error = [&](llvm::StringRef message) {
    return unit.error(message + "@" + name + " (" + provider.path + ")");
  };
  if (declaration != dep.getFingerprint())
    return error("fingerprint mismatch for ");
  if (provider.modified > unit.modified)
    return error("imported module is newer: ");
  return &provider;
}

mlir::LogicalResult checkImports(const CompiledUnit &main,
                                 const llvm::StringMap<CompiledUnit> &units) {
  llvm::SmallSetVector<const CompiledUnit *, 8> worklist;
  if (!main.fingerprints)
    return main.error("missing Ada fingerprints (emit the MLIR with -g)");
  worklist.insert(&main);
  // Read each record once, but check every edge, including shared dependencies.
  for (size_t i = 0; i < worklist.size(); ++i) {
    auto *unit = worklist[i];
    auto record = unit->unitRecord;
    if (!record)
      continue;
    if (record.getFlags() != mlir::ada::LibraryUnitFlags::None)
      return unit->error("binding elaboration controls is not supported");
    for (bool body : {false, true}) {
      auto deps = body ? record.getBody() : record.getSpec();
      if (!deps)
        continue;
      for (auto dep : deps.getAsRange<mlir::ada::UnitDependencyAttr>()) {
        auto provider = checkImport(*unit, dep, body, units);
        if (mlir::failed(provider))
          return mlir::failure();
        worklist.insert(provider.value());
      }
    }
  }
  return mlir::success();
}
} // namespace

mlir::OwningOpRef<mlir::ModuleOp>
lalvm::bind(mlir::MLIRContext &context, llvm::StringRef mainPath,
            llvm::ArrayRef<std::string> candidates) {
  llvm::StringMap<CompiledUnit> units;
  auto load = [&](llvm::StringRef path) -> CompiledUnit * {
    auto unit = loadCompiledUnit(context, path);
    if (mlir::failed(unit))
      return nullptr;
    auto name = unit->module.get().getName().value();
    auto [it, inserted] = units.try_emplace(name, std::move(*unit));
    if (!inserted) {
      frontend::emitErrorDiag(path + ": duplicate provider for @" + name +
                              " (also in " + it->second.path + ")");
      return nullptr;
    }
    return &it->second;
  };

  auto *main = load(mainPath);
  if (!main)
    return nullptr;
  for (const auto &path : candidates)
    if (!load(path))
      return nullptr;

  if (mlir::failed(checkImports(*main, units)))
    return nullptr;

  auto program = describeProgram(*main);
  if (!program)
    return nullptr;
  return emitBindModule(context, *program);
}
