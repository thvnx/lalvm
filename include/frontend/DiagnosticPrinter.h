// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2026 The LALVM Project

#ifndef FRONTEND_DIAGNOSTIC_PRINTER_H
#define FRONTEND_DIAGNOSTIC_PRINTER_H

#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/Twine.h"

#include "mlir/IR/Diagnostics.h"

#include "libadalang.h"

namespace frontend {

/// Formats and prints diagnostics to stderr in the standard
/// "basename:line:col: severity: message" format.
///
/// @todo Add a warnings-as-errors state to print warnings as errors and record
/// that an error was reported, so that the driver can fail. Users would then
/// share one printer instead of creating a temporary per diagnostic.
class DiagnosticPrinter {
public:
  DiagnosticPrinter() = default;

  /// Print a Libadalang parse/lex diagnostic.
  /// @param filename Source file path; the basename is extracted internally.
  /// @param diag     Diagnostic to print. Consumes diag.message (frees its
  /// buffer).
  void emitDiag(llvm::StringRef filename, ada_diagnostic &diag) const;

  /// Print a Libadalang name-resolution solver diagnostic.
  /// Extracts location and message from the diagnostic itself.
  /// No-op if the diagnostic has no location.
  /// @param diag Solver diagnostic to print.
  void emitDiag(const ada_internal_solver_diagnostic &diag) const;

  /// Print an MLIR diagnostic, extracting location, severity, and message
  /// from the diagnostic object itself.
  /// @param diag Diagnostic to print.
  void emitDiag(mlir::Diagnostic &diag) const;

  /// Print a diagnostic at the source location of a Libadalang node.
  /// @param node     Node whose start location prefixes the message.
  /// @param severity Severity to print.
  /// @param msg      Message to print.
  void emitDiag(ada_node &node, mlir::DiagnosticSeverity severity,
                llvm::StringRef msg) const;

  /// Print a diagnostic at `line`:`col` of `filename` (printed as basename).
  void emitDiag(llvm::StringRef filename, unsigned line, unsigned col,
                mlir::DiagnosticSeverity severity, llvm::StringRef msg) const;

  /// Print a driver diagnostic, which has no source location, as
  /// "lalvm: severity: message".
  /// @param severity Severity to print.
  /// @param msg      Message to print.
  void emitDiag(mlir::DiagnosticSeverity severity,
                const llvm::Twine &msg) const;
};

/// Print every diagnostic of `context` with a DiagnosticPrinter while in
/// scope, warnings included (MLIR does not print them by default).
class ScopedDiagnosticPrinter : public mlir::ScopedDiagnosticHandler {
public:
  explicit ScopedDiagnosticPrinter(mlir::MLIRContext *context);
};

/// Shortcuts for `DiagnosticPrinter().emitDiag(...)`.
void emitErrorDiag(const llvm::Twine &msg);
void emitErrorDiag(ada_node &node, llvm::StringRef msg);
void emitWarningDiag(ada_node &node, llvm::StringRef msg);

} // namespace frontend

#endif // FRONTEND_DIAGNOSTIC_PRINTER_H
