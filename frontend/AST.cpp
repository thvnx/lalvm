// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2024-2026 The LALVM Project

#include "frontend/AST.h"
#include "frontend/DiagnosticPrinter.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/ScopeExit.h"
#include "llvm/ADT/StringExtras.h"

#include "mlir/IR/BuiltinAttributes.h"
#include "mlir/IR/Diagnostics.h"
#include "mlir/IR/Location.h"

#include "llvm/Support/Debug.h"
#include "llvm/Support/ErrorOr.h"
#include "llvm/Support/Format.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/Path.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/WithColor.h"
#include "llvm/Support/raw_ostream.h"

#include <cstdlib>
#include <vector>

namespace libadalang = frontend::libadalang;

#define DEBUG_TYPE "ada-nameres"

static bool print_exception() {
  const ada_exception *exc = ada_get_last_exception();
  if (exc != nullptr) {
    char *exc_name = ada_exception_name(exc->kind);
    frontend::emitErrorDiag(llvm::Twine("Libadalang raised ") + exc_name +
                            ": " + exc->information);
    free(exc_name);
    return true;
  }
  return false;
}

static void abort_on_exception(void) {
  if (print_exception())
    exit(1);
}

static void fprint_text(llvm::raw_ostream &stream, ada_text text,
                        bool with_quotes) {
  if (with_quotes)
    stream << '"';

  for (unsigned i = 0; i < text.length; i++) {
    uint32_t c = text.chars[i];

    if ((with_quotes && c == '"') || c == '\\')
      stream << '\\' << (char)c;
    else if (0x20 <= c && c <= 0x7f)
      stream << (char)c;
    else if (c <= 0xff)
      stream << llvm::format("\\x%02x", c);
    else if (c <= 0xffff)
      stream << llvm::format("\\u%04x", c);
    else
      stream << llvm::format("\\U%08x", c);
  }

  if (with_quotes)
    stream << '"';
}

/// Canonical fully qualified name of `decl`'s defining name (e.g.
/// `standard.integer`), or "?" when Libadalang cannot give it.
static std::string declFqn(ada_node decl) {
  ada_node defName = {};
  if (!ada_basic_decl_p_defining_name(&decl, &defName) ||
      ada_node_is_null(&defName))
    return "?";
  return libadalang::canonicalFullyQualifiedName(defName).value_or("?");
}

/// `declFqn (decl)` followed by `@line:col` of the declaration's start, with
/// the file name before it when the declaration is in another unit than `from`
/// (e.g. `standard.integer@__standard:4:3`).
static std::string declRef(ada_node decl, ada_node *from) {
  std::string ref = declFqn(decl) + "@";
  if (ada_node_unit(&decl) != ada_node_unit(from))
    ref +=
        llvm::sys::path::filename(libadalang::unitFilename(decl)).str() + ":";
  ada_source_location_range r;
  ada_node_sloc_range(&decl, &r);
  return ref + std::to_string(r.start.line) + ":" +
         std::to_string(r.start.column);
}

/// Print `formal=<name>` on a named or positional actual (@rm{6-4-1}).
static void printFormal(llvm::raw_ostream &os, ada_node *node) {
  ada_node_array params = nullptr;
  if (ada_node_kind(node) != ada_param_assoc ||
      !ada_basic_assoc_p_get_params(node, /*imprecise_fallback=*/0, &params) ||
      !params)
    return;
  // Attribute formals have no text and print nothing.
  const char *separator = " formal=";
  for (int i = 0; i < params->n; ++i) {
    if (ada_node_is_null(&params->items[i]))
      continue;
    ada_text name;
    ada_node_text(&params->items[i], &name);
    if (name.length > 0) {
      os << separator;
      separator = ",";
      fprint_text(llvm::WithColor(os, llvm::raw_ostream::BLUE).get(), name,
                  /*with_quotes=*/false);
    }
    ada_destroy_text(&name);
  }
  ada_node_array_dec_ref(params);
}

/// Whether the AST dump skips `node`.
static bool is_hidden(ada_node *node) {
  // Absent optional children and empty lists carry no information in a dump
  // without field names: skip them.
  if (ada_node_is_null(node))
    return true;
#if LALVM_LIBADALANG_VERSION_MAJOR >= 27
  // The property only succeeds on list nodes.
  ada_bool isEmptyList = 0;
  return ada_ada_list_is_empty_list(node, &isEmptyList) && isEmptyList;
#else
  // List kinds range from `ada_ada_node_list` to `ada_variant_list`.
  ada_node_kind_enum nodeKind = ada_node_kind(node);
  return nodeKind >= ada_ada_node_list && nodeKind <= ada_variant_list &&
         ada_node_children_count(node) == 0;
#endif
}

/// Dump `node` (its tree prefix is already printed), then its children, each
/// prefixed by `indent` and a tree glyph. `unresolved` is set inside a complete
/// context whose name resolution failed.
static void dump_image(llvm::raw_ostream &os, ada_node *node,
                       llvm::StringRef indent, bool unresolved = false) {
  // Colors follow clang's -ast-dump. WithColor only emits escape codes when
  // `os` is a terminal (or under --color).
  using llvm::raw_ostream;
  using llvm::WithColor;
  // Kind, then the source text for a token node, then the range.
  ada_text kind;
  ada_kind_name(ada_node_kind(node), &kind);
  fprint_text(WithColor(os, raw_ostream::GREEN, /*Bold=*/true).get(), kind,
              /*with_quotes=*/false);
  ada_destroy_text(&kind);
  if (ada_node_is_token_node(node)) {
    ada_text text;
    ada_node_text(node, &text);
    os << ' ';
    fprint_text(WithColor(os, raw_ostream::CYAN).get(), text,
                /*with_quotes=*/true);
    ada_destroy_text(&text);
  }
  ada_source_location_range r;
  ada_node_sloc_range(node, &r);
  os << ' ';
  WithColor(os, raw_ostream::YELLOW).get()
      << '[' << r.start.line << ':' << r.start.column << '-' << r.end.line
      << ':' << r.end.column << ']';

  // Name resolution information, or `<resolution failed>` when a property
  // raises or when the enclosing entry point does not resolve.
  ada_bool isEntryPoint = 0, resolved = 0;
  if (ada_ada_node_p_xref_entry_point(node, &isEntryPoint) && isEntryPoint)
    unresolved = !ada_ada_node_p_resolve_names(node, &resolved) || !resolved;
  bool failed = false, printed = false;
  ada_bool isDefining = 1;
  bool isReference = ada_name_p_is_defining(node, &isDefining) && !isDefining;
  if (isReference) {
    ada_node decl = {};
    if (ada_name_p_referenced_decl(node, /*imprecise_fallback=*/0, &decl) &&
        !ada_node_is_null(&decl)) {
      WithColor(os, raw_ostream::BLUE).get() << " ref=" << declRef(decl, node);
      printed = true;
    }
    failed |= ada_get_last_exception() != nullptr;
  }
  auto type = libadalang::expressionType(*node);
  if (type) {
    WithColor(os, raw_ostream::BLUE).get()
        << " type=" << declRef(type.value(), node);
    printed = true;
  }
  failed |= ada_get_last_exception() != nullptr;
  // Print the expected type if it differs from the type.
  ada_node expected = {};
  if (type && ada_expr_p_expected_expression_type(node, &expected) &&
      !ada_node_is_null(&expected) &&
      !ada_node_is_equivalent(&expected, &type.value()))
    WithColor(os, raw_ostream::BLUE).get()
        << " expected=" << declRef(expected, node);
  if (failed || (unresolved && isReference && !printed))
    WithColor(os, raw_ostream::RED).get() << " <resolution failed>";
  printFormal(os, node);
  // Value of a static expression (@rm{4-9}), the position for an enumeration.
  // @todo Print static real values too, once Libadalang can evaluate them.
  if (libadalang::isStaticExpr(*node)) {
    WithColor(os, raw_ostream::MAGENTA).get() << " static";
    ada_big_integer value = {};
    if (ada_expr_p_eval_as_int(node, &value))
      WithColor(os, raw_ostream::MAGENTA).get()
          << " value=" << libadalang::bigIntToString(value);
  }
  os << '\n';

  // Collect the shown children first, to know which one is last.
  std::vector<ada_node> children;
  unsigned count = ada_node_children_count(node);
  for (unsigned i = 0; i < count; ++i) {
    ada_node child = {};
    if (ada_node_child(node, i, &child) == 0) {
      frontend::emitWarningDiag(*node, "can't get child " + std::to_string(i));
      continue;
    }
    if (!is_hidden(&child))
      children.push_back(child);
  }
  for (size_t i = 0; i < children.size(); ++i) {
    bool isLast = i + 1 == children.size();
    WithColor(os, raw_ostream::BLUE).get() << indent << (isLast ? "`-" : "|-");
    dump_image(os, &children[i], (indent + (isLast ? "  " : "| ")).str(),
               unresolved);
  }
}

static std::string fingerprint(llvm::StringRef source) {
  return llvm::toHex(llvm::SHA256::hash(llvm::arrayRefFromStringRef(source)),
                     /*LowerCase=*/true);
}

libadalang::AdaAST::AdaAST(llvm::StringRef inputFilename,
                           llvm::StringRef projectFile)
    : filename(inputFilename) {
  llvm::ErrorOr<std::unique_ptr<llvm::MemoryBuffer>> fileOrErr =
      llvm::MemoryBuffer::getFileOrSTDIN(filename);
  if (std::error_code ec = fileOrErr.getError()) {
    valid = false;
    frontend::emitErrorDiag("cannot open input file '" + filename.str() +
                            "': " + ec.message());
    return;
  }
  auto buffer = fileOrErr.get()->getBuffer();
  inputFingerprint = fingerprint(buffer);

  if (!projectFile.empty()) {
    // Resolve units through the GPR project's provider (`with`ed units,
    // separate specs).
    // @todo Scenario variables (-X) are not wired yet.
    std::string projPath(projectFile);
    ada_string_array_ptr errors = nullptr;
#if LALVM_LIBADALANG_VERSION_MAJOR >= 27
    // Libadalang 27 loads a project from a GPR options object.
    ada_gpr_options opts = ada_gpr_options_create();
    ada_gpr_options_add_switch(opts, ADA_GPR_OPTION_P, projPath.c_str(),
                               nullptr,
                               /*override=*/0);
    ada_gpr_project_load(opts, /*ada_only=*/1, &project, &errors);
    // Read the exception now: the next libadalang call (options_free) clears
    // it.
    bool loadFailed = print_exception();
    ada_gpr_options_free(opts);
#else
    ada_gpr_project_load(projPath.c_str(), /*scenario_vars=*/nullptr,
                         /*target=*/nullptr, /*runtime=*/nullptr,
                         /*config_file=*/nullptr, /*ada_only=*/1, &project,
                         &errors);
    bool loadFailed = print_exception();
#endif
    if (errors) {
      for (int i = 0; i < errors->length; ++i)
        frontend::emitErrorDiag(llvm::Twine("project: ") + errors->c_ptr[i]);
      ada_free_string_array(errors);
    }
    if (loadFailed || !project) {
      valid = false;
      return;
    }

    context = ada_allocate_analysis_context();
    abort_on_exception();
#if LALVM_LIBADALANG_VERSION_MAJOR >= 27
    // Libadalang 27 added the `charset` argument.
    ada_gpr_project_initialize_context(project, context, /*project=*/nullptr,
                                       /*charset=*/nullptr,
                                       /*event_handler=*/nullptr,
                                       /*with_trivia=*/1, /*tab_stop=*/8);
#else
    ada_gpr_project_initialize_context(project, context, /*project=*/nullptr,
                                       /*event_handler=*/nullptr,
                                       /*with_trivia=*/1, /*tab_stop=*/8);
#endif
    abort_on_exception();

    std::string file(filename);
    unit = ada_get_analysis_unit_from_file(context, file.c_str(),
                                           /*charset=*/nullptr, /*reparse=*/0,
                                           ada_default_grammar_rule);
    abort_on_exception();
    ada_unit_root(unit, &root);
    return;
  }

  context = ada_allocate_analysis_context();
  abort_on_exception();

  ada_initialize_analysis_context(context, nullptr, nullptr, nullptr, nullptr,
                                  1, 8);
  abort_on_exception();

  // `-` is standard input: give Libadalang a readable buffer name instead.
  std::string bufferName =
      filename == "-" ? std::string(kStdinName) : filename.str();
  unit = ada_get_analysis_unit_from_buffer(context, bufferName.c_str(), nullptr,
                                           buffer.data(), buffer.size(),
                                           ada_default_grammar_rule);
  abort_on_exception();

  ada_unit_root(unit, &root);
}

libadalang::AdaAST::~AdaAST() {
  // Decref the context first: its unit provider references the project.
  if (context)
    ada_context_decref(context);
  if (project)
    ada_gpr_project_free(project);
  // abort_on_exception() intentionally omitted: destructors must not throw or
  // call exit(), and a failure here is unrecoverable anyway.
}

void libadalang::dump(ada_node *node, llvm::raw_ostream &os) {
  if (!ada_node_is_null(node)) {
    llvm::WithColor(os, llvm::raw_ostream::SAVEDCOLOR, /*Bold=*/true).get()
        << "file " << llvm::sys::path::filename(unitFilename(*node));
    os << '\n';
  }
  if (!is_hidden(node))
    dump_image(os, node, "");
}

std::string libadalang::getName(ada_node *node, bool canonical) {
  switch (ada_node_kind(node)) {
  case ada_identifier:
  case ada_defining_name: {
    ada_text text;
    ada_symbol_type symbol;
    if (canonical && ada_name_p_canonical_text(node, &symbol)) {
      ada_symbol_text(&symbol, &text);
    } else {
      if (canonical)
        frontend::DiagnosticPrinter().emitDiag(
            *node, mlir::DiagnosticSeverity::Warning,
            "can't get the canonical name, fallback to its source text");
      ada_node_text(node, &text);
    }
    std::string name = textToString(text);
    // Operator names use Ada double-quote syntax (e.g. `"*"`, `"and"`). Strip
    // the surrounding quotes so MLIR displays them as @"*" / @and instead of
    // @"\22*\22" / @"\22and\22".
    ada_bool isOp = false;
    if (ada_name_p_is_operator_name(node, &isOp) && isOp)
      name = name.substr(1, name.size() - 2);
    return name;
  }
  default:
    std::string img;
    llvm::raw_string_ostream(img) << libadalang::image(node);
    frontend::emitErrorDiag(*node, "can't get the name of " + img);
    return {};
  }
}

std::optional<ada_node> libadalang::declDefiningName(ada_node &decl) {
  ada_node defName = {};
  if (!ada_basic_decl_p_defining_name(&decl, &defName) ||
      ada_node_is_null(&defName)) {
    frontend::emitErrorDiag(decl,
                            "failed to get the declaration's defining name");
    return std::nullopt;
  }
  return defName;
}

std::string libadalang::textToString(ada_text &text) {
  char *buf;
  size_t length;
  ada_text_to_utf8(&text, &buf, &length);
  ada_destroy_text(&text);
  std::string result(buf, length);
  free(buf);
  return result;
}

static std::string getUnitFilename(ada_analysis_unit unit) {
  char *filename = ada_unit_filename(unit);
  std::string result = filename ? filename : "";
  free(filename);
  return result;
}

std::string libadalang::unitFilename(const ada_node &node) {
  // const_cast: the Libadalang C API has no const-qualified overloads.
  return getUnitFilename(ada_node_unit(const_cast<ada_node *>(&node)));
}

std::optional<std::string>
libadalang::canonicalFullyQualifiedName(ada_node &defName) {
  ada_string_type fqn;
  if (!ada_defining_name_p_canonical_fully_qualified_name(&defName, &fqn))
    return std::nullopt;
  std::string name = stringTypeToString(fqn);
  ada_string_dec_ref(fqn);
  return name;
}

std::string libadalang::bigIntToString(ada_big_integer bigint) {
  ada_text text;
  ada_big_integer_text(bigint, &text);
  std::string s = textToString(text);
  ada_big_integer_decref(bigint);
  return s;
}

std::optional<llvm::APSInt> libadalang::bigIntToAPSInt(ada_big_integer bigint) {
  std::string s = bigIntToString(bigint);
  // Validate before handing to APInt, whose string constructor asserts on
  // malformed input instead of failing.
  llvm::StringRef str(s);
  llvm::StringRef digits = str;
  digits.consume_front("-");
  if (digits.empty() ||
      digits.find_first_not_of("0123456789") != llvm::StringRef::npos)
    return std::nullopt;
  // getBitsNeeded is the unsigned magnitude width for non-negative values;
  // one more bit keeps the sign clear under signed interpretation.
  unsigned bits = llvm::APInt::getBitsNeeded(str, /*radix=*/10) + 1;
  return llvm::APSInt(llvm::APInt(bits, str, /*radix=*/10),
                      /*isUnsigned=*/false);
}

bool libadalang::isStaticExpr(ada_node &expr) {
  ada_bool isStatic = false;
  return ada_expr_p_is_static_expr(&expr, /*imprecise_fallback=*/false,
                                   &isStatic) &&
         isStatic;
}

bool libadalang::containsAttribute(ada_node &expr,
                                   llvm::ArrayRef<llvm::StringRef> names) {
  if (ada_node_kind(&expr) == ada_attribute_ref) {
    ada_node attribute{};
    if (ada_attribute_ref_f_attribute(&expr, &attribute) &&
        llvm::is_contained(names, getName(&attribute)))
      return true;
  }
  for (unsigned i = 0, count = ada_node_children_count(&expr); i < count; ++i) {
    ada_node child{};
    if (ada_node_child(&expr, i, &child) && !ada_node_is_null(&child) &&
        containsAttribute(child, names))
      return true;
  }
  return false;
}

std::optional<llvm::APSInt> libadalang::evalExprAsInt(ada_node &expr) {
  ada_big_integer bigint;
  if (!ada_expr_p_eval_as_int(&expr, &bigint))
    return std::nullopt;
  return bigIntToAPSInt(bigint);
}

ada_node libadalang::parent(ada_node *node) {
  ada_node par = {};
  ada_ada_node_parent(node, &par);
  return par;
}

ada_node libadalang::enclosingSubpBody(ada_node *node) {
  ada_node cur = parent(node);
  while (!ada_node_is_null(&cur) && ada_node_kind(&cur) != ada_subp_body)
    cur = parent(&cur);
  return cur;
}

llvm::raw_ostream &libadalang::operator<<(llvm::raw_ostream &os,
                                          libadalang::NodePrinter np) {
  ada_text img;
  ada_node_image(np.node, &img);
  fprint_text(os, img, false);
  ada_destroy_text(&img);
  return os;
}

mlir::Diagnostic &libadalang::operator<<(mlir::Diagnostic &diag,
                                         libadalang::NodePrinter np) {
  std::string buf;
  llvm::raw_string_ostream os(buf);
  os << np;
  return diag << buf;
}

static bool emitUnitParserDiagnostics(ada_analysis_unit unit) {
  if (!unit)
    return false;

  frontend::DiagnosticPrinter printer;
  if (ada_unit_diagnostic_count(unit)) {
    // Report only the first error to avoid cascading diagnostics.
    ada_diagnostic diag;
    if (ada_unit_diagnostic(unit, 0, &diag))
      printer.emitDiag(getUnitFilename(unit), diag);
    return true;
  }

  // An empty compilation is legal (@rm{10-1-1}), but the driver needs a unit.
  ada_node root = {};
  ada_unit_root(unit, &root);
  if (ada_node_is_null(&root) ||
      ada_node_kind(&root) != ada_compilation_unit_list ||
      ada_node_children_count(&root) != 0)
    return false;

  printer.emitDiag(getUnitFilename(unit), 1, 1, mlir::DiagnosticSeverity::Error,
                   "compilation unit expected");
  return true;
}

bool libadalang::AdaAST::emitParserDiagnostics() const {
  // A syntax error can leave the unit without a root node.
  return emitUnitParserDiagnostics(unit);
}

bool libadalang::emitParserDiagnostics(const ada_node &node) {
  return emitUnitParserDiagnostics(
      ada_node_unit(const_cast<ada_node *>(&node)));
}

bool libadalang::isBaseTypeDecl(ada_node &node) {
  ada_node_kind_enum kind = ada_node_kind(&node);
  return kind >= ada_discrete_base_subtype_decl && kind <= ada_formal_type_decl;
}

bool libadalang::isEnumTypeDecl(ada_node &typeDecl) {
  ada_bool result = false;
  return ada_base_type_decl_p_is_enum_type(&typeDecl, &kNullOrigin, &result) &&
         result;
}

bool libadalang::isCharacterType(ada_node &typeDecl) {
  ada_bool result = false;
  return ada_base_type_decl_p_is_char_type(&typeDecl, &kNullOrigin, &result) &&
         result;
}

bool libadalang::isUniversalTypeDecl(ada_node &typeDecl) {
  // Identify the universal integer/real types by entity identity rather than by
  // name: p_universal_int_type / p_universal_real_type return the Standard
  // universal types (using typeDecl's context), compared via is_equivalent.
  for (auto getUniversal : {ada_ada_node_p_universal_int_type,
                            ada_ada_node_p_universal_real_type}) {
    ada_node universal;
    if (getUniversal(&typeDecl, &universal) && !ada_node_is_null(&universal) &&
        ada_node_is_equivalent(&typeDecl, &universal))
      return true;
  }
  return false;
}

bool libadalang::isRootIntegerTypeDecl(ada_node &typeDecl) {
  ada_node name{};
  return ada_basic_decl_p_defining_name(&typeDecl, &name) &&
         !ada_node_is_null(&name) &&
         canonicalFullyQualifiedName(name) ==
             "standard.root_types_.root_integer";
}

bool libadalang::isRealTypeDecl(ada_node &typeDecl) {
  ada_bool result = false;
  return ada_base_type_decl_p_is_real_type(&typeDecl, &kNullOrigin, &result) &&
         result;
}

bool libadalang::isNumericTypeDecl(ada_node &typeDecl) {
  ada_bool result = false;
#if LALVM_LIBADALANG_VERSION_MAJOR >= 27
  return ada_base_type_decl_p_is_numeric_type(&typeDecl, &kNullOrigin,
                                              &result) &&
         result;
#else
  // `p_is_numeric_type` appeared in Libadalang 27 as "integer or real type".
  if (ada_base_type_decl_p_is_int_type(&typeDecl, &kNullOrigin, &result) &&
      result)
    return true;
  return isRealTypeDecl(typeDecl);
#endif
}

bool libadalang::isPredefinedCharacterType(ada_node &typeDecl) {
  ada_node root{};
  if (!ada_base_type_decl_p_root_type(&typeDecl, &kNullOrigin, &root) ||
      ada_node_is_null(&root))
    return false;
  for (auto getCharacter :
       {ada_ada_node_p_std_char_type, ada_ada_node_p_std_wide_char_type,
        ada_ada_node_p_std_wide_wide_char_type}) {
    ada_node standard{};
    if (getCharacter(&typeDecl, &standard) && !ada_node_is_null(&standard) &&
        ada_node_is_equivalent(&root, &standard))
      return true;
  }
  return false;
}

bool libadalang::isArrayTypeDecl(ada_node &typeDecl) {
  ada_bool result = false;
  return ada_base_type_decl_p_is_array_type(&typeDecl, &kNullOrigin, &result) &&
         result;
}

unsigned libadalang::arrayNdims(ada_node &arrayType) {
  unsigned dim = 0;

  for (;; ++dim) {
    ada_node indexType = {};
    ada_base_type_decl_p_index_type(&arrayType, static_cast<int>(dim),
                                    &kNullOrigin, &indexType);

    if (ada_node_is_null(&indexType))
      break;
  }

  return dim;
}

std::optional<ada_node> libadalang::typeDefOfKind(ada_node &typeDecl,
                                                  ada_node_kind_enum kind) {
  ada_node typeDef = {};
  if (ada_type_decl_f_type_def(&typeDecl, &typeDef) &&
      !ada_node_is_null(&typeDef) && ada_node_kind(&typeDef) == kind)
    return typeDef;
  return std::nullopt;
}

std::optional<ada_node> libadalang::baseType(ada_node &typeDecl) {
  ada_node base = {};
  if (ada_base_type_decl_p_base_type(&typeDecl, &kNullOrigin, &base) &&
      !ada_node_is_null(&base))
    return base;
  return std::nullopt;
}

std::optional<ada_node> libadalang::canonicalType(ada_node &typeDecl) {
  ada_node canon = {};
  if (ada_base_type_decl_p_canonical_type(&typeDecl, &kNullOrigin, &canon) &&
      !ada_node_is_null(&canon))
    return canon;
  return std::nullopt;
}

std::optional<ada_node> libadalang::standardBooleanType(ada_node &node) {
  ada_node type = {};
  if (ada_ada_node_p_bool_type(&node, &type) && !ada_node_is_null(&type))
    return type;
  return std::nullopt;
}

std::optional<ada_node> libadalang::expressionType(ada_node &expr) {
  ada_node type = {};
  if (ada_expr_p_expression_type(&expr, &type) && !ada_node_is_null(&type))
    return type;
  return std::nullopt;
}

std::optional<ada_node> libadalang::referencedDecl(ada_node &name) {
  ada_node refDecl = {};
  if (ada_name_p_referenced_decl(&name, /*imprecise_fallback=*/0, &refDecl) &&
      !ada_node_is_null(&refDecl))
    return refDecl;
  return std::nullopt;
}

std::optional<std::pair<ada_node, ada_node>>
libadalang::explicitRangeBounds(ada_node &range) {
  ada_node op = {}, lo = {}, hi = {};
  if (ada_node_is_null(&range) || ada_node_kind(&range) != ada_bin_op ||
      !ada_bin_op_f_op(&range, &op) ||
      ada_node_kind(&op) != ada_op_double_dot ||
      !ada_bin_op_f_left(&range, &lo) || !ada_bin_op_f_right(&range, &hi))
    return std::nullopt;
  return std::make_pair(lo, hi);
}

std::optional<std::pair<ada_node, ada_node>>
libadalang::rangeConstraintBounds(ada_node &constraint) {
  ada_node spec = {}, range = {};
  if (ada_node_kind(&constraint) != ada_range_constraint ||
      !ada_range_constraint_f_range(&constraint, &spec) ||
      !ada_range_spec_f_range(&spec, &range))
    return std::nullopt;
  return explicitRangeBounds(range);
}

std::optional<ada_node> libadalang::subtypeConstraint(ada_node &typeExpr) {
  ada_node constraint = {};
  if (ada_node_kind(&typeExpr) != ada_subtype_indication ||
      !ada_subtype_indication_f_constraint(&typeExpr, &constraint) ||
      ada_node_is_null(&constraint))
    return std::nullopt;
  return constraint;
}

static std::optional<ada_symbol_type> adaSymbol(ada_node &node,
                                                llvm::StringRef name) {
  ada_text text;
  ada_text_from_utf8(name.data(), name.size(), &text);
  ada_symbol_type symbol;
  bool ok = ada_context_symbol(ada_unit_context(ada_node_unit(&node)), &text,
                               &symbol);
  ada_destroy_text(&text);
  if (!ok)
    return std::nullopt;
  return symbol;
}

std::optional<ada_node> libadalang::predicateAspect(ada_node &typeDecl) {
  for (auto name : {"static_predicate", "dynamic_predicate", "predicate"}) {
    auto sym = adaSymbol(typeDecl, name);
    ada_node aspect = {};
    if (sym &&
        ada_basic_decl_p_get_aspect_assoc(&typeDecl, &sym.value(), &aspect) &&
        !ada_node_is_null(&aspect))
      return aspect;
  }
  return std::nullopt;
}

std::optional<ada_node> libadalang::defaultValueExpr(ada_node &typeDecl) {
  if (ada_node_is_null(&typeDecl))
    return std::nullopt;
  auto sym = adaSymbol(typeDecl, "default_value");
  if (!sym)
    return std::nullopt;
  ada_internal_aspect aspect;
  if (!ada_basic_decl_p_get_aspect(&typeDecl, &sym.value(),
                                   /*previous_parts_only=*/0,
                                   /*imprecise_fallback=*/0, &aspect) ||
      !aspect.exists || ada_node_is_null(&aspect.value))
    return std::nullopt;
  return aspect.value;
}

std::optional<ada_node> libadalang::designatedTypeDecl(ada_node &typeExpr) {
  ada_node typeDecl = {};
  if (ada_type_expr_p_designated_type_decl(&typeExpr, &typeDecl) &&
      !ada_node_is_null(&typeDecl))
    return typeDecl;
  return std::nullopt;
}

std::optional<ada_node> libadalang::libraryItem(ada_node &root) {
  ada_node body = {}, item = {};
  if (ada_compilation_unit_f_body(&root, &body) && !ada_node_is_null(&body) &&
      ada_node_kind(&body) == ada_library_item &&
      ada_library_item_f_item(&body, &item) && !ada_node_is_null(&item))
    return item;
  return std::nullopt;
}

std::optional<ada_node> libadalang::libraryUnitName(ada_node &item) {
  return declDefiningName(item);
}

bool libadalang::isGenericDecl(ada_node &decl) {
  // Libadalang may return the internal declaration for a generic body.
  auto kind = ada_node_kind(&decl);
  return kind == ada_generic_package_decl ||
         kind == ada_generic_package_internal ||
         kind == ada_generic_subp_decl || kind == ada_generic_subp_internal;
}

std::optional<libadalang::LibraryUnitKind>
libadalang::libraryUnitKind(ada_node &item) {
  switch (ada_node_kind(&item)) {
  case ada_package_decl:
  case ada_package_body:
  case ada_package_renaming_decl:
  case ada_generic_package_decl:
  case ada_generic_package_instantiation:
  case ada_generic_package_renaming_decl:
    return LibraryUnitKind::Package;
  case ada_subp_decl:
  case ada_subp_body:
  case ada_abstract_subp_decl:
  case ada_null_subp_decl:
  case ada_expr_function:
  case ada_subp_renaming_decl:
  case ada_generic_subp_decl:
  case ada_generic_subp_instantiation:
  case ada_generic_subp_renaming_decl:
    return LibraryUnitKind::Subprogram;
  default:
    return std::nullopt;
  }
}

std::optional<libadalang::LibraryUnitPart>
libadalang::libraryUnitPart(ada_node &item) {
  ada_node unit = {};
  ada_analysis_unit_kind kind;
  if (!ada_ada_node_p_enclosing_compilation_unit(&item, &unit) ||
      ada_node_is_null(&unit) ||
      !ada_compilation_unit_p_unit_kind(&unit, &kind))
    return std::nullopt;
  return kind == ADA_ANALYSIS_UNIT_KIND_UNIT_BODY ? LibraryUnitPart::Body
                                                  : LibraryUnitPart::Spec;
}

std::optional<std::vector<libadalang::UnitImport>>
libadalang::elaborationDependencies(ada_node &item, llvm::StringRef unitName) {
  ada_node unit = {};
  if (!ada_ada_node_p_enclosing_compilation_unit(&item, &unit) ||
      ada_node_is_null(&unit))
    return std::nullopt;

  ada_node_array imports = nullptr;
  if (!ada_compilation_unit_p_imported_units(&unit, /*include_privates=*/1,
                                             &imports))
    return std::nullopt;
  auto releaseImports = llvm::scope_exit([&] {
    if (imports)
      ada_node_array_dec_ref(imports);
  });

  std::vector<UnitImport> dependencies;
  for (int i = 0; imports && i < imports->n; ++i) {
    auto imported = libraryItem(imports->items[i]);
    if (!imported)
      return std::nullopt;
    auto name = libraryUnitName(imported.value());
    if (!name)
      return std::nullopt;
    auto canonical = getName(&name.value());
    // A body's own spec belongs to the same module. The compiler supplies
    // Standard without a module.
    if (canonical != unitName && canonical != "standard" &&
        llvm::none_of(dependencies, [&](const UnitImport &entry) {
          return entry.first == canonical;
        }))
      dependencies.emplace_back(std::move(canonical), imported.value());
  }
  return dependencies;
}

std::optional<std::string>
libadalang::AdaAST::sourceFingerprint(ada_node &item) const {
  if (ada_node_unit(&item) == unit)
    return inputFingerprint;
  auto source = llvm::MemoryBuffer::getFile(unitFilename(item));
  if (!source)
    return std::nullopt;
  return fingerprint(source.get()->getBuffer());
}

llvm::StringRef libadalang::describeSpec(std::optional<LibraryUnitKind> kind) {
  if (!kind)
    return "spec";
  return kind == LibraryUnitKind::Package ? "package spec" : "subprogram spec";
}

std::optional<ada_node> libadalang::subpResultType(ada_node &subpSpec) {
  ada_node returns = {};
  if (ada_subp_spec_f_subp_returns(&subpSpec, &returns) &&
      !ada_node_is_null(&returns))
    return returns;
  return std::nullopt;
}

mlir::Location libadalang::sourceLocation(mlir::MLIRContext &context,
                                          const ada_node &node) {
  // const_cast: the Libadalang C API has no const-qualified overloads: the
  // underlying objects are never actually const.
  ada_source_location_range range;
  ada_node_sloc_range(const_cast<ada_node *>(&node), &range);
  return mlir::FileLineColRange::get(
      mlir::StringAttr::get(&context, unitFilename(node)), range.start.line,
      range.start.column, range.end.line, range.end.column);
}

std::optional<ada_node> libadalang::declPart(ada_node &body) {
  ada_node decl = {};
  if (ada_body_node_p_decl_part(&body, /*imprecise_fallback=*/0, &decl) &&
      !ada_node_is_null(&decl))
    return decl;
  return std::nullopt;
}

std::string libadalang::version() {
  char *version = nullptr;
  char *buildDate = nullptr;
  ada_get_versions(&version, &buildDate);

  std::string result;
  if (version)
    result = version;

  free(version);
  free(buildDate);
  return result;
}

bool libadalang::emitSolverDiagnostics(ada_node *node) {
  ada_bool resolved;
  if (!ada_ada_node_p_resolve_names(node, &resolved) || resolved)
    return false;

  // Resolution failed; emit diagnostics if available.
  ada_internal_solver_diagnostic_array diags = nullptr;
  if (ada_ada_node_p_nameres_diagnostics(node, &diags) && diags &&
      diags->n > 0) {
    // The solver tags each diagnostic with the round that produced it. Earlier
    // rounds are intermediate exploration the solver later refines, so report
    // only the last round's diagnostics to cut the noise.
    int lastRound = 0;
    for (int i = 0; i < diags->n; ++i)
      if (diags->items[i].round > lastRound)
        lastRound = diags->items[i].round;

    LLVM_DEBUG({
      for (int i = 0; i < diags->n; ++i) {
        ada_internal_logic_context_array ctxs = diags->items[i].contexts;
        llvm::dbgs() << "diag " << i << " round=" << diags->items[i].round
                     << " nctx=" << (ctxs ? ctxs->n : 0) << "\n";
        for (int j = 0; ctxs && j < ctxs->n; ++j)
          llvm::dbgs() << "  ref_node="
                       << libadalang::image(&ctxs->items[j].ref_node)
                       << " decl_node="
                       << libadalang::image(&ctxs->items[j].decl_node) << "\n";
      }
    });

    frontend::DiagnosticPrinter printer;
    for (int i = 0; i < diags->n; ++i)
      if (diags->items[i].round == lastRound)
        printer.emitDiag(diags->items[i]);
  } else {
    frontend::emitErrorDiag(
        *node, "name resolution failed with no diagnostic to report");
  }
  if (diags)
    ada_internal_solver_diagnostic_array_dec_ref(diags);
  return true;
}
