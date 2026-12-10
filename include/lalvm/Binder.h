// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2026 The LALVM Project

#ifndef LALVM_BINDER_H
#define LALVM_BINDER_H

#include "frontend/AST.h"

namespace mlir {
class MLIRContext;
template <typename OpTy> class OwningOpRef;
class ModuleOp;
} // namespace mlir

namespace lalvm {

/// Build the LLVM dialect startup module for a parameterless library subprogram
/// in the Ada AST (@rm{10-2}). Its C `main` calls the subprogram and returns
/// zero for a procedure or the function result (Integer or a subtype).
///
/// @todo Handle elaboration, runtime initialization and finalization, command
/// line arguments, and timestamp and version checks.
mlir::OwningOpRef<mlir::ModuleOp> bind(mlir::MLIRContext &context,
                                       ada_node &compilationUnit);

/// Build the same startup module from the compiled Ada MLIR at `mainPath`.
/// Resolve its imports from the supplied candidate modules.
mlir::OwningOpRef<mlir::ModuleOp> bind(mlir::MLIRContext &context,
                                       llvm::StringRef mainPath,
                                       llvm::ArrayRef<std::string> candidates);

} // namespace lalvm

#endif // LALVM_BINDER_H
