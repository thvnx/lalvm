//===- Attrs.td - Ada dialect attribute definitions ---------*- tablegen -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//
//
// Defines the attributes of the Ada dialect.
//
//===----------------------------------------------------------------------===//

#ifndef ADA_ATTRS
#define ADA_ATTRS

include "mlir/IR/AttrTypeBase.td"
include "mlir/IR/EnumAttr.td"
include "Dialect.td"

//===----------------------------------------------------------------------===//
// Ada Type Info Attributes
//===----------------------------------------------------------------------===//

// Carries enumerator names and representation values for an enumeration
// type, or, on a constrained enum subtype, the constraint's representation
// range instead (bound encoding as in int_info). Literals and range are
// mutually exclusive: literals belong to the declaring type, constraints to
// subtypes.
def EnumTypeInfoAttr : AttrDef<Ada_Dialect, "EnumTypeInfo"> {
  let mnemonic = "enum_info";
  let summary = "Enumeration type metadata";
  let parameters = (ins
    AttrOrTypeParameter<"::mlir::ArrayAttr", "enumerator names, lowercased">:$names,
    ArrayRefParameter<"int64_t", "integer representation values">:$values,
    OptionalParameter<"mlir::Attribute">:$lower,
    OptionalParameter<"mlir::Attribute">:$upper
  );
  let extraClassDeclaration = [{
    /// Returns the integer representation value for the given enumerator name,
    /// or std::nullopt if not found.
    std::optional<int64_t> enumRep(::llvm::StringRef name) const;
    /// Whether each literal's representation equals its position.
    bool hasPositionalRepresentation() const;
    /// Returns a zip range of (StringRef name, int64_t value) pairs.
    auto literals() const {
      return llvm::zip_equal(getNames().getAsValueRange<::mlir::StringAttr>(),
                             getValues());
    }
    /// Whether a range constraint is recorded (its bounds may be dynamic).
    bool hasRange() const { return getLower() || getUpper(); }
    /// The static value of a bound, or null when it is dynamic or absent.
    mlir::IntegerAttr staticLower() const {
      return llvm::dyn_cast_or_null<mlir::IntegerAttr>(getLower());
    }
    mlir::IntegerAttr staticUpper() const {
      return llvm::dyn_cast_or_null<mlir::IntegerAttr>(getUpper());
    }
  }];
  let description = [{
    Carries the enumerator names and their integer representation values for
    an Ada enumeration type. Names are stored lowercased to match Ada's
    case-insensitivity rules. On a constrained enum subtype it carries the
    constraint's representation range instead.

    Syntax:

        <"name1" = val1, "name2" = val2, ...>
        <range 1 to 3>
        <range 1 to ?>
  }];
  let hasCustomAssemblyFormat = 1;
}

// Metadata for integer types. A non-null modulus marks a modular type
// (@rm{3-5-4}), whose arithmetic wraps; signed integer types leave it null.
// `modulus`, `lower`, and `upper` are each an IntegerAttr of minimal signed
// width (canonical and exact at any width, so `mod 2**64` is representable);
// `lower`/`upper` may instead be a UnitAttr for a dynamic bound (printed `?`),
// or both null together when the type has no range constraint
// (universal_integer). The syntax mirrors the Ada source, with `to` standing
// in for `..` (not an MLIR token):
//
//   #ada.int_info
//   #ada.int_info<mod 256>
//   #ada.int_info<range -2147483648 to 2147483647>
//   #ada.int_info<mod 256, range 0 to 255>
//   #ada.int_info<range 1 to ?>
//   #ada.int_info<range ? to ?>
def IntegerTypeInfoAttr : AttrDef<Ada_Dialect, "IntegerTypeInfo"> {
  let mnemonic = "int_info";
  let summary = "Integer type metadata";
  let parameters = (ins
    OptionalParameter<"mlir::IntegerAttr">:$modulus,
    OptionalParameter<"mlir::Attribute">:$lower,
    OptionalParameter<"mlir::Attribute">:$upper
  );
  let extraClassDeclaration = [{
    /// Whether an explicit range constraint is recorded (its bounds may be
    /// dynamic). A modular type's implied `0 .. modulus-1` range is not
    /// "recorded" in this sense, so this stays false and the printer keeps
    /// `<mod N>`; `staticLower`/`staticUpper` still report those bounds.
    bool hasRange() const { return getLower() || getUpper(); }
    /// The static value of the lower bound: the recorded bound, or 0 for a
    /// modular type (implied range `0 to modulus-1`), or null when the bound is
    /// dynamic or absent.
    mlir::IntegerAttr staticLower() const {
      if (auto attr = llvm::dyn_cast_or_null<mlir::IntegerAttr>(getLower()))
        return attr;
      if (mlir::IntegerAttr mod = getModulus())
        return mlir::IntegerAttr::get(mod.getType(), 0);
      return {};
    }
    /// The static value of the upper bound: the recorded bound, or `modulus-1`
    /// for a modular type, or null when the bound is dynamic or absent.
    mlir::IntegerAttr staticUpper() const {
      if (auto attr = llvm::dyn_cast_or_null<mlir::IntegerAttr>(getUpper()))
        return attr;
      if (mlir::IntegerAttr mod = getModulus())
        return mlir::IntegerAttr::get(mod.getType(), mod.getValue() - 1);
      return {};
    }
    /// The values of `staticLower` and `staticUpper`, or none when either is
    /// null.
    std::optional<std::pair<llvm::APSInt, llvm::APSInt>> staticBounds() const;
  }];
  let hasCustomAssemblyFormat = 1;
}

// Metadata for floating-point types. `digits` is the requested decimal
// precision (@rm{3-5-7}); 0 when the type has none (universal_real). The
// syntax mirrors the Ada source (`digits 6`). Reserved for future static
// bound metadata.
def FloatTypeInfoAttr : AttrDef<Ada_Dialect, "FloatTypeInfo"> {
  let mnemonic = "float_info";
  let summary = "Floating-point type metadata";
  let parameters = (ins
    OptionalParameter<"uint32_t">:$digits
  );
  let assemblyFormat = "(`<` `digits` $digits^ `>`)?";
}

// Metadata for an array type (@rm{3-6}). `component` is the reference symbol to
// the component's ada.type operation. `indexTypes`, `lowerBounds`, and
// `upperBounds` are parallel per-dimension arrays, all of length `rank`.
// `indexTypes` holds each dimension's own index subtype reference symbol;
// `lowerBounds`/`upperBounds` hold its bounds: an integer attribute for a
// static bound, a unit attribute (printed '?') for a dynamic one, or null when
// the dimension is unconstrained. Syntax examples:
//
//   #ada.array_info<component @c, dim @i range 1 to 10>
//   #ada.array_info<component @c, dim @i range 1 to 10, dim @j range 1 to 3>
//   #ada.array_info<component @c, dim @i range 1 to ?>
//   #ada.array_info<component @c, dim @i range ? to ?>
//   #ada.array_info<component @c, dim @i>
def ArrayTypeInfoAttr : AttrDef<Ada_Dialect, "ArrayTypeInfo"> {
  let mnemonic = "array_info";
  let summary = "Array type metadata";
  let parameters = (ins
    AttrParameter<"::mlir::FlatSymbolRefAttr", "component symbol">:$component,
    ArrayRefParameter<"::mlir::FlatSymbolRefAttr",
                      "per-dim index subtype symbol">:$indexTypes,
    ArrayRefParameter<"::mlir::Attribute", "per-dim lower bound">:$lowerBounds,
    ArrayRefParameter<"::mlir::Attribute", "per-dim upper bound">:$upperBounds
  );
  let extraClassDeclaration = [{
    /// Return the number of dimensions of the array.
    unsigned rank() const { return getIndexTypes().size(); }
    /// The static value of the lower bound of the given dimension, or null when
    /// the bound is dynamic or the dimension is unconstrained.
    mlir::IntegerAttr staticLower(unsigned dim) const {
      return llvm::dyn_cast_or_null<mlir::IntegerAttr>(getLowerBounds()[dim]);
    }
    /// The static value of the upper bound of the given dimension, or null when
    /// the bound is dynamic or the dimension is unconstrained.
    mlir::IntegerAttr staticUpper(unsigned dim) const {
      return llvm::dyn_cast_or_null<mlir::IntegerAttr>(getUpperBounds()[dim]);
    }
    /// Whether every bound of every dimension is static.
    bool hasStaticBounds() const {
      for (unsigned dim = 0; dim < rank(); ++dim)
        if (!staticLower(dim) || !staticUpper(dim))
          return false;
      return true;
    }
  }];
  let hasCustomAssemblyFormat = 1;
  let genVerifyDecl = 1;
}

// Reference to an ada.type op by sym_name, for use as FusedLoc metadata in
// value locations. Embedded by `ada::attachAdaTypeRef` so that
// AdaDebugInfoPass can resolve the correct DIType for each value.
def DITypeRefAttr : AttrDef<Ada_Dialect, "DITypeRef"> {
  let mnemonic = "typeref";
  let summary = "Ada type cross-reference for FusedLoc metadata";
  let parameters = (ins
    AttrParameter<"::mlir::FlatSymbolRefAttr", "ada.type sym_name">:$sym
  );
  let assemblyFormat = "`<` $sym `>`";
}

// Source formal position, counting from zero, carried as FusedLoc metadata
// so debug information preserves the original parameter number.
def DIFormalAttr : AttrDef<Ada_Dialect, "DIFormal"> {
  let mnemonic = "di_formal";
  let summary = "Original Ada formal index for location metadata";
  let parameters = (ins "uint32_t":$index);
  let assemblyFormat = "`<` $index `>`";
}

// Original Ada signature, carried as FusedLoc metadata after ABI lowering.
// The profile dictionary lists `formals` in source declaration order. Each
// entry contains the source `type` and `mode`, plus an optional `abi_input`
// index counting from zero. A missing index means there is no incoming ABI
// value for that formal. Optional `result_type` records the Ada function
// result. Procedures omit it regardless of additional ABI results for writable
// formals. Debug lowering uses this to reconstruct the source signature.
def DIProfileAttr : AttrDef<Ada_Dialect, "DIProfile"> {
  let mnemonic = "di_profile";
  let summary = "Ada source signature debug information metadata";
  let parameters = (ins
    AttrParameter<"::mlir::DictionaryAttr", "source signature">:$profile
  );
  let assemblyFormat = "`<` $profile `>`";
}

// Reference to an enclosing subprogram, carried as FusedLoc metadata to record
// the DWARF scope of an op that has been moved away from its lexical parent.
// Lets a later pass recover the original scope from the location alone, after
// the IR no longer reflects it through nesting.
def DIScopeRefAttr : AttrDef<Ada_Dialect, "DIScopeRef"> {
  let mnemonic = "di_scope";
  let summary = "Enclosing-subprogram DWARF scope for FusedLoc metadata";
  let parameters = (ins
    AttrParameter<"::mlir::FlatSymbolRefAttr", "enclosing subprogram sym_name">:$scope
  );
  let assemblyFormat = "`<` $scope `>`";
}

// Source goto label (@rm{5-8}), fused as FusedLoc metadata onto a label block's
// anchor op so AdaDebugInfoPass can emit a `DW_TAG_label`. Carries the label
// name and location; the DWARF scope comes from the enclosing subprogram.
def DILabelRefAttr : AttrDef<Ada_Dialect, "DILabelRef"> {
  let mnemonic = "di_label";
  let summary = "Source goto label debug information metadata";
  let parameters = (ins
    AttrParameter<"::mlir::StringAttr", "label name">:$name,
    AttrParameter<"::mlir::LocationAttr", "label location">:$loc
  );
  let assemblyFormat = "`<` $name `,` $loc `>`";
}

// Bare Ada source name of a subprogram, carried as FusedLoc metadata so that
// AdaDebugInfoPass can set DW_AT_name to the source name while DW_AT_linkage_name
// keeps the GNAT-mangled symbol. Captured by HoistNestedSymbolOperations before
// it overwrites the sym_name with the mangled form (after which the bare name is
// no longer recoverable).
def DINameAttr : AttrDef<Ada_Dialect, "DIName"> {
  let mnemonic = "di_name";
  let summary = "Bare Ada source name for FusedLoc metadata";
  let parameters = (ins
    AttrParameter<"::mlir::StringAttr", "bare Ada source name">:$name
  );
  let assemblyFormat = "`<` $name `>`";
}

// Constrained subtype whose dynamic subrange bound a descriptor value carries.
// LowerToLLVM attaches it to the lowered `insertvalue` location so that
// AdaDebugInfoPass can find each non-constant bound and bind a DI variable to
// it; the insertvalue position (0 low, 1 high) selects which bound.
def DIDynBoundAttr : AttrDef<Ada_Dialect, "DIDynBound"> {
  let mnemonic = "di_dyn_bound";
  let summary = "Subtype of a dynamic subrange bound for FusedLoc metadata";
  let parameters = (ins
    AttrParameter<"::mlir::FlatSymbolRefAttr", "constrained subtype sym_name">:$subtype
  );
  let assemblyFormat = "`<` $subtype `>`";
}

// Names of the DI variables carrying a constrained subtype's dynamic bounds.
// AdaDebugInfoPass attaches it to the `ada.type` location so buildSubrangeDITypes
// can look each up (by enclosing-subprogram scope + name) and use it as the
// DISubrangeType bound. A side is null when that bound is static.
def DISubrangeBoundsAttr : AttrDef<Ada_Dialect, "DISubrangeBounds"> {
  let mnemonic = "di_subrange_bounds";
  let summary = "Dynamic subrange bound variable names for FusedLoc metadata";
  let parameters = (ins
    OptionalParameter<"::mlir::StringAttr">:$lower,
    OptionalParameter<"::mlir::StringAttr">:$upper
  );
  let assemblyFormat = "`<` (`lower` $lower^)? (`upper` $upper^)? `>`";
}

//===----------------------------------------------------------------------===//
// AdaParamModeAttr
//===----------------------------------------------------------------------===//

// Source mode of a subprogram parameter (@rm{6-1}), an `ada.mode` argument
// attribute on `ada.subp`, independent of its ABI representation. Explicit
// source modes carry it. An omitted mode defaults to `in` and stays implicit.
def AdaMode_In : I32EnumAttrCase<"In", 0, "in">;
def AdaMode_InOut : I32EnumAttrCase<"InOut", 1, "in_out">;
def AdaMode_Out : I32EnumAttrCase<"Out", 2, "out">;

def AdaParamMode : I32EnumAttr<"AdaParamMode", "Ada parameter mode (@rm{6-1})",
    [AdaMode_In, AdaMode_InOut, AdaMode_Out]> {
  // The `EnumAttr` below generates `AdaParamModeAttr`; suppress the duplicate
  // class this enum would otherwise emit by default.
  let genSpecializedAttr = 0;
  let cppNamespace = "::mlir::ada";
}

// A registered dialect attr (unlike the operator enums, which surface only via
// op assembly directives), so it round-trips as a standalone `ada.mode` arg
// attr `#ada<mode out>`.
def AdaParamModeAttr : EnumAttr<Ada_Dialect, AdaParamMode, "mode">;

//===----------------------------------------------------------------------===//
// Library Unit Attributes
//===----------------------------------------------------------------------===//

def UnitImport : I32EnumAttrCase<"Import", 0, "import">;
def UnitElaborate : I32EnumAttrCase<"Elaborate", 1, "elaborate">;
def UnitElaborateAll : I32EnumAttrCase<"ElaborateAll", 2, "elaborate_all">;
def UnitDependencyKind : I32EnumAttr<"UnitDependencyKind",
    "Elaboration ordering required by an import",
    [UnitImport, UnitElaborate, UnitElaborateAll]> {
  let cppNamespace = "::mlir::ada";
}

def UnitDependencyKindParameter : EnumParameter<UnitDependencyKind> {
  let defaultValue = "::mlir::ada::UnitDependencyKind::Import";
}

// An imported unit and the interface fingerprint seen during compilation.
def UnitDependencyAttr : AttrDef<Ada_Dialect, "UnitDependency"> {
  let mnemonic = "unit_dependency";
  let assemblyFormat = "`<` $unit `,` $fingerprint (`,` $kind^)? `>`";
  let parameters = (ins "::mlir::FlatSymbolRefAttr":$unit,
                        "::mlir::StringAttr":$fingerprint,
                        UnitDependencyKindParameter:$kind);
}

def UnitFlag_None : I32BitEnumAttrCaseNone<"None", "none">;
def UnitFlag_Pure : I32BitEnumAttrCaseBit<"Pure", 0, "pure">;
def UnitFlag_Preelaborate : I32BitEnumAttrCaseBit<"Preelaborate", 1, "preelaborate">;
def UnitFlag_ElaborateBody : I32BitEnumAttrCaseBit<"ElaborateBody", 2, "elaborate_body">;

def LibraryUnitFlags : I32BitEnumAttr<"LibraryUnitFlags", "Ada library unit flags",
    [UnitFlag_None, UnitFlag_Pure, UnitFlag_Preelaborate, UnitFlag_ElaborateBody]> {
  let cppNamespace = "::mlir::ada";
}

def LibraryUnitFlagsParameter : EnumParameter<LibraryUnitFlags> {
  let defaultValue = "::mlir::ada::LibraryUnitFlags::None";
}

def LibraryUnitAttr : AttrDef<Ada_Dialect, "LibraryUnit"> {
  let mnemonic = "unit";
  let summary = "Elaboration dependencies of a compiled Ada library unit";
  let description = [{
    The module symbol names the library unit. Each present part lists its
    direct imports and their fingerprints. The module's fused location stores
    these dependencies and an
    `ada.fingerprint` entry for each compiled part. The frontend omits
    `ada.unit` when neither part has imports and rejects limited with clauses.

    The binder will link each module once and schedule its spec before its
    body. An ordinary import requires the imported declaration to precede the
    importing part. A standalone subprogram body supplies its own declaration.
    Each part participates in ordering even if it has no routine to call.
    Routine names follow from the module symbol and the part.

    The remaining controls are reserved for future use. `elaborate` also
    requires the imported body when present. `elaborate_all` extends ordering
    to its transitive dependencies and their bodies. `pure` and `preelaborate`
    record unit categorization. `elaborate_body` requires the body to follow
    its spec immediately.
  }];
  let parameters = (ins
    OptionalParameter<"::mlir::ArrayAttr">:$spec,
    OptionalParameter<"::mlir::ArrayAttr">:$body,
    LibraryUnitFlagsParameter:$flags
  );
  let assemblyFormat = "`<` struct($spec, $body, $flags) `>`";
  let genVerifyDecl = 1;
}

#endif // ADA_ATTRS
