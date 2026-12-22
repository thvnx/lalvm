// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2024-2026 The LALVM Project

#ifndef FRONTEND_AST_H
#define FRONTEND_AST_H

#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "llvm/ADT/APSInt.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/Support/raw_ostream.h"

#include "libadalang.h"

namespace mlir {
class Diagnostic;
class Location;
class MLIRContext;
} // namespace mlir

namespace frontend {
namespace libadalang {

/// Buffer name given to Libadalang for an input read from standard input.
inline constexpr llvm::StringLiteral kStdinName = "__stdin";

/// Dump an ada_node tree to `os`.
void dump(ada_node *node, llvm::raw_ostream &os);

/// Get the name (in utf8 format) of the given ada_node (return an empty string
/// if no name). If canonical is true (the default), the name is returned in its
/// canonical lowercase form; otherwise it is returned as written in the source.
std::string getName(ada_node *node, bool canonical = true);

/// The defining name of the declaration `decl`, or
/// std::nullopt after a diagnostic.
std::optional<ada_node> declDefiningName(ada_node &decl);

/// Syntactic parent of `node`, or null for the root.
ada_node parent(ada_node *node);

/// Innermost subprogram body enclosing `node`, or null when there is none.
ada_node enclosingSubpBody(ada_node *node);

/// Convert an ada_text to a UTF-8 std::string, freeing the text afterwards.
std::string textToString(ada_text &text);

/// Convert an ada_string_type to a UTF-8 std::string. The string is not
/// released. Defined inline: a function taking that unnamed type has no
/// linkage.
inline std::string stringTypeToString(ada_string_type str) {
  char *buf;
  size_t length;
  ada_string_to_utf8(str, &buf, &length);
  std::string result(buf, length);
  free(buf);
  return result;
}

/// Name of the source file of the unit `node` belongs to.
std::string unitFilename(const ada_node &node);

/// Canonical fully qualified name of the defining name `defName` (e.g.
/// `standard.integer`), or `std::nullopt` when Libadalang cannot give it.
std::optional<std::string> canonicalFullyQualifiedName(ada_node &defName);

/// Convert `bigint` to its decimal string representation, consuming it.
std::string bigIntToString(ada_big_integer bigint);

/// Convert `bigint` to a signed arbitrary-precision APSInt, consuming it.
/// The result is wide enough to hold the value (`getSignificantBits()` gives
/// the exact need). Returns nullopt if its decimal text does not parse.
std::optional<llvm::APSInt> bigIntToAPSInt(ada_big_integer bigint);

/// Whether `expr` is a static expression (@rm{4-9}).
bool isStaticExpr(ada_node &expr);

/// Whether `expr` contains any of the named attribute references.
/// @todo Remove this Libadalang 26 workaround and its call sites once the
/// evaluator handles 'Pos, 'Val, 'Succ and 'Pred correctly for enumerations
/// with explicit representation codes.
bool containsAttribute(ada_node &expr, llvm::ArrayRef<llvm::StringRef> names);

/// Evaluate `expr` as an integer, or nullopt when it cannot be evaluated
/// (`eval_as_int` fails, or the result does not parse as an APSInt).
std::optional<llvm::APSInt> evalExprAsInt(ada_node &expr);

/// Wrapper that enables printing an ada_node via operator<<.
/// Usage: llvm::errs() << libadalang::image(&node);
struct NodePrinter {
  ada_node *node;
};
inline NodePrinter image(ada_node *node) { return NodePrinter{node}; }
llvm::raw_ostream &operator<<(llvm::raw_ostream &os, NodePrinter np);
mlir::Diagnostic &operator<<(mlir::Diagnostic &diag, NodePrinter np);

/// The AdaAST class handles an AST produced by Libadalang.
class AdaAST {
  llvm::StringRef filename;
  ada_analysis_context context = nullptr;
  ada_analysis_unit unit = nullptr;
  ada_node root = {};
  std::string inputFingerprint;
  // Freed after the context, whose unit provider references it.
  ada_gpr_project project = nullptr;
  bool valid = true;

public:
  /// With a `projectFile`, resolve units via its GPR provider; otherwise parse
  /// the single file from its buffer.
  AdaAST(llvm::StringRef inputFilename, llvm::StringRef projectFile = {});
  AdaAST(const AdaAST &) = delete; // raw handles; a copy would double-free
  ~AdaAST();

  std::optional<std::string> sourceFingerprint(ada_node &item) const;

  ada_node &getUnitRootNode() { return root; }

  /// Return whether everything went well during object construction.
  bool isValid() const { return valid; }
  void dump(llvm::raw_ostream &os) const {
    ada_node node = root; // the C API takes a mutable node
    libadalang::dump(&node, os);
  }

  /// Print the first Libadalang parse/lex diagnostic for this unit to stderr,
  /// matching the standard "file:line:col: error: msg" diagnostic format.
  /// Returns true if any diagnostics were emitted.
  bool emitParserDiagnostics() const;
};

/// Call p_resolve_names on node, emit any solver diagnostics to stderr, and
/// return true if name resolution failed.
bool emitSolverDiagnostics(ada_node *node);

/// See AdaAST::emitParserDiagnostics (for the unit `node` belongs to).
bool emitParserDiagnostics(const ada_node &node);

/// "No origin" value for Libadalang property calls that take an optional
/// `const ada_node *origin` parameter.
inline const ada_node kNullOrigin{};

constexpr llvm::StringLiteral kUniversalIntTypeName = "universal_int_type_";
constexpr llvm::StringLiteral kUniversalRealTypeName = "universal_real_type_";

/// Whether `node` is a type or subtype declaration.
bool isBaseTypeDecl(ada_node &node);
bool isEnumTypeDecl(ada_node &typeDecl);
/// Whether `typeDecl` is a character type (@rm{3-5-2}).
bool isCharacterType(ada_node &typeDecl);
bool isUniversalTypeDecl(ada_node &typeDecl);
bool isRootIntegerTypeDecl(ada_node &typeDecl);
bool isRealTypeDecl(ada_node &typeDecl);
/// Whether the root type is one of Standard's character types.
bool isPredefinedCharacterType(ada_node &typeDecl);
bool isNumericTypeDecl(ada_node &typeDecl);
bool isArrayTypeDecl(ada_node &typeDecl);
/// Number of dimensions of `arrayType`, or 0 if it is not an array.
unsigned arrayNdims(ada_node &arrayType);

/// Return the type definition of `typeDecl` if it exists and has kind `kind`,
/// nullopt otherwise.
std::optional<ada_node> typeDefOfKind(ada_node &typeDecl,
                                      ada_node_kind_enum kind);

/// Return the base type of `typeDecl` or `std::nullopt` when resolution fails.
std::optional<ada_node> baseType(ada_node &typeDecl);

/// Return the canonical type of `typeDecl` (for subtypes, it will return the
/// base type), or `std::nullopt` when resolution fails.
std::optional<ada_node> canonicalType(ada_node &typeDecl);

/// Return Standard.Boolean in the analysis context of `node`, or
/// std::nullopt if unavailable.
std::optional<ada_node> standardBooleanType(ada_node &node);

/// Return the type declaration of `expr`, or std::nullopt when resolution fails
/// or finds nothing.
std::optional<ada_node> expressionType(ada_node &expr);

/// Return the declaration `name` references, or `std::nullopt` when name
/// resolution fails or finds nothing.
std::optional<ada_node> referencedDecl(ada_node &name);

/// Return the subtype predicate aspect, if present (@rm{3-2-4}).
std::optional<ada_node> predicateAspect(ada_node &typeDecl);

/// Return the effective Default_Value aspect expression, if present (@rm{3-5}).
std::optional<ada_node> defaultValueExpr(ada_node &typeDecl);

/// Return the type declaration `typeExpr` designates, or `std::nullopt` when
/// name resolution fails or finds nothing.
std::optional<ada_node> designatedTypeDecl(ada_node &typeExpr);

/// Return the bounds of an explicit `L .. H` range, or std::nullopt otherwise.
std::optional<std::pair<ada_node, ada_node>>
explicitRangeBounds(ada_node &range);

/// Return the bounds of `constraint`, when it is an `ada_range_constraint`, or
/// `std::nullopt` for any other form (a Range attribute, a subtype name, etc).
std::optional<std::pair<ada_node, ada_node>>
rangeConstraintBounds(ada_node &constraint);

/// Return the constraint of `typeExpr` when it is a subtype indication with one
/// (`Integer range 1..10`), or `std::nullopt` otherwise.
std::optional<ada_node> subtypeConstraint(ada_node &typeExpr);

/// Return the declaration or body wrapped by a compilation unit's library item.
std::optional<ada_node> libraryItem(ada_node &root);

enum class LibraryUnitKind { Package, Subprogram };
enum class LibraryUnitPart { Spec, Body };

/// Defining name of a declaration returned by libraryItem.
std::optional<ada_node> libraryUnitName(ada_node &item);

/// Whether `decl` declares a generic package or subprogram (@rm{12-1}).
bool isGenericDecl(ada_node &decl);

/// Whether the library item declares a package or a subprogram.
std::optional<LibraryUnitKind> libraryUnitKind(ada_node &item);

/// Whether the library item belongs to a specification or a body.
std::optional<LibraryUnitPart> libraryUnitPart(ada_node &item);

using UnitImport = std::pair<std::string, ada_node>;

/// Return the direct imports of this spec or body, excluding the unit itself.
std::optional<std::vector<UnitImport>>
elaborationDependencies(ada_node &item, llvm::StringRef unitName);

/// Diagnostic spelling for a library specification.
llvm::StringRef describeSpec(std::optional<LibraryUnitKind> kind);

/// Return the result type expression of a function, or std::nullopt for a
/// procedure.
std::optional<ada_node> subpResultType(ada_node &subpSpec);

/// Convert the source location range of `node` to an MLIR location.
mlir::Location sourceLocation(mlir::MLIRContext &context, const ada_node &node);

/// Return the declaration part of `body` (the specification), or std::nullopt
/// when the unit provider finds none.
std::optional<ada_node> declPart(ada_node &body);

/// Return the version of the Libadalang library.
std::string version();

} // namespace libadalang
} // namespace frontend

#endif // FRONTEND_AST_H
