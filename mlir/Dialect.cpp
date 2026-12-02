// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
// Copyright (c) 2024-2026 The LALVM Project

// NOTE: doxygen 1.15.0 limitation. Ops with more than one builder defined in
// this file trigger "no uniquely matching class member found" warnings. Doxygen
// scans Ops.h.inc globally and, when two overloads share the same parameter
// prefix, it cannot uniquely match each implementation to its declaration.
// Prefer a single builder per op to keep the generated docs warning-free.

#include "ada/Dialect.h"
#include "llvm/ADT/SmallPtrSet.h"

#include "mlir/IR/Attributes.h"
#include "mlir/IR/Builders.h"
#include "mlir/IR/BuiltinOps.h"
#include "mlir/IR/BuiltinTypes.h"
#include "mlir/IR/DialectImplementation.h"
#include "mlir/IR/Matchers.h"
#include "mlir/IR/OpImplementation.h"
#include "mlir/IR/Operation.h"
#include "mlir/IR/OperationSupport.h"
#include "mlir/IR/PatternMatch.h"
#include "mlir/IR/Value.h"
#include "mlir/Interfaces/FoldInterfaces.h"
#include "mlir/Interfaces/FunctionImplementation.h"
#include "mlir/Interfaces/MemorySlotInterfaces.h"
#include "mlir/Interfaces/SideEffectInterfaces.h"
#include "mlir/Support/LLVM.h"
#include "llvm/ADT/APFloat.h"
#include "llvm/ADT/ArrayRef.h"
#include "llvm/ADT/STLExtras.h"
#include "llvm/ADT/SmallVector.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/ADT/StringRef.h"
#include "llvm/ADT/StringSwitch.h"
#include "llvm/ADT/TypeSwitch.h"
#include "llvm/Support/Casting.h"
#include <algorithm>
#include <string>

using namespace mlir;
using namespace mlir::ada;

#include "ada/AdaOpsEnums.cpp.inc"

#define GET_ATTRDEF_CLASSES
#include "ada/Attrs.cpp.inc"

#define GET_TYPEDEF_CLASSES
#include "ada/Types.cpp.inc"

#include "ada/Dialect.cpp.inc"

namespace {
// `ada.subp` is not `IsolatedFromAbove` (until ClosureConversion), so the
// folder would hoist constants out of it, up to the module body. Keep them in
// the subprogram they belong to.
struct AdaFoldInterface : public mlir::DialectFoldInterface {
  using DialectFoldInterface::DialectFoldInterface;

  bool shouldMaterializeInto(mlir::Region *region) const final {
    return mlir::isa<SubpOp>(region->getParentOp());
  }
};
} // namespace

bool mlir::ada::isNumericMachineType(mlir::Type type) {
  return mlir::isa<mlir::IntegerType, mlir::FloatType>(type);
}

//===----------------------------------------------------------------------===//
// RefType
//===----------------------------------------------------------------------===//

llvm::LogicalResult
RefType::verify(llvm::function_ref<mlir::InFlightDiagnostic()> emitError,
                mlir::Type valueType) {
  auto qual = mlir::dyn_cast<QualType>(valueType);
  if (!qual || (!isNumericMachineType(qual.getMlirType()) &&
                !mlir::isa<ArrayType>(qual.getMlirType())))
    return emitError()
           << "ada.ref requires a scalar or array ada.qual value type, got "
           << valueType;
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// AdaDialect
//===----------------------------------------------------------------------===//

/// Dialect initialization, the instance will be owned by the context. This is
/// the point of registration of types and operations for the dialect.
void AdaDialect::initialize() {
  addOperations<
#define GET_OP_LIST
#include "ada/Ops.cpp.inc"
      >();
  addAttributes<
#define GET_ATTRDEF_LIST
#include "ada/Attrs.cpp.inc"
      >();
  addTypes<
#define GET_TYPEDEF_LIST
#include "ada/Types.cpp.inc"
      >();
  addInterfaces<AdaFoldInterface>();
}

//===----------------------------------------------------------------------===//
// LibraryUnitAttr
//===----------------------------------------------------------------------===//

LogicalResult
LibraryUnitAttr::verify(function_ref<InFlightDiagnostic()> emitError,
                        ArrayAttr spec, ArrayAttr body, LibraryUnitFlags) {
  if (!spec && !body)
    return emitError() << "expected a spec or body entry";
  for (auto part : {spec, body}) {
    if (!part)
      continue;
    llvm::SmallPtrSet<Attribute, 8> seen;
    for (Attribute attr : part) {
      auto unit = dyn_cast<FlatSymbolRefAttr>(attr);
      if (auto dependency = dyn_cast<UnitDependencyAttr>(attr))
        unit = dependency.getUnit();
      if (!unit)
        return emitError() << "expected a library unit dependency";
      if (!seen.insert(unit).second)
        return emitError() << "duplicate dependency " << unit;
    }
  }
  return success();
}

//===----------------------------------------------------------------------===//
// EnumTypeInfoAttr
//===----------------------------------------------------------------------===//

bool EnumTypeInfoAttr::hasPositionalRepresentation() const {
  return llvm::all_of(llvm::enumerate(getValues()), [](auto entry) {
    return entry.value() == static_cast<int64_t>(entry.index());
  });
}

std::optional<int64_t> EnumTypeInfoAttr::enumRep(llvm::StringRef name) const {
  for (auto [n, v] : literals())
    if (n == name)
      return v;
  return std::nullopt;
}

mlir::IntegerAttr mlir::ada::minimalWidthIntAttr(mlir::MLIRContext *ctx,
                                                 const llvm::APInt &value) {
  unsigned bits = value.getSignificantBits();
  return mlir::IntegerAttr::get(mlir::IntegerType::get(ctx, bits),
                                value.sextOrTrunc(bits));
}

/// Shared `LO to HI` bounds syntax of the type info attributes (see
/// IntegerTypeInfoAttr for the encoding).
static mlir::ParseResult parseRangeBounds(mlir::AsmParser &parser,
                                          mlir::Attribute &lower,
                                          mlir::Attribute &upper) {
  auto parseBound = [&](mlir::Attribute &bound) -> mlir::ParseResult {
    if (succeeded(parser.parseOptionalQuestion())) {
      bound = mlir::UnitAttr::get(parser.getContext());
      return mlir::success();
    }
    llvm::APInt value;
    mlir::OptionalParseResult res = parser.parseOptionalInteger(value);
    if (!res.has_value() || failed(*res))
      return parser.emitError(parser.getCurrentLocation(),
                              "expected integer or `?` range bound");
    bound = minimalWidthIntAttr(parser.getContext(), value);
    return mlir::success();
  };
  if (parseBound(lower) || parser.parseKeyword("to") || parseBound(upper))
    return mlir::failure();
  return mlir::success();
}

static void printRangeBounds(mlir::AsmPrinter &p, mlir::IntegerAttr lower,
                             mlir::IntegerAttr upper) {
  auto printBound = [&](mlir::IntegerAttr bound) {
    if (bound)
      bound.getValue().print(p.getStream(), /*isSigned=*/true);
    else
      p << '?';
  };
  p << "range ";
  printBound(lower);
  p << " to ";
  printBound(upper);
}

/// Assembly format: `<"name1" = val1, "name2" = val2>` for an enumeration
/// declaration; `<range LO to HI>` for a constrained enum subtype (bounds
/// are representation values).
mlir::Attribute EnumTypeInfoAttr::parse(mlir::AsmParser &parser, mlir::Type) {
  llvm::SmallVector<mlir::Attribute> names;
  llvm::SmallVector<int64_t> values;
  mlir::Attribute lower, upper;

  if (parser.parseLess())
    return {};
  if (succeeded(parser.parseOptionalKeyword("range"))) {
    if (parseRangeBounds(parser, lower, upper))
      return {};
  } else if (parser.parseCommaSeparatedList([&]() -> mlir::ParseResult {
               std::string s;
               int64_t val;
               if (parser.parseString(&s) || parser.parseEqual() ||
                   parser.parseInteger(val))
                 return mlir::failure();
               names.push_back(mlir::StringAttr::get(parser.getContext(), s));
               values.push_back(val);
               return mlir::success();
             })) {
    return {};
  }
  if (parser.parseGreater())
    return {};

  return EnumTypeInfoAttr::get(parser.getContext(),
                               mlir::ArrayAttr::get(parser.getContext(), names),
                               values, lower, upper);
}

void EnumTypeInfoAttr::print(mlir::AsmPrinter &p) const {
  p << '<';
  if (hasRange()) {
    printRangeBounds(p, staticLower(), staticUpper());
  } else {
    llvm::interleaveComma(literals(), p.getStream(), [&](auto pair) {
      auto [name, val] = pair;
      p.printString(name);
      p << " = " << val;
    });
  }
  p << '>';
}

/// Assembly format: `<mod N>`, `<range LO to HI>`, `<mod N, range LO to HI>`,
/// or empty. LO/HI are integers, or `?` for a dynamic bound.
mlir::Attribute IntegerTypeInfoAttr::parse(mlir::AsmParser &parser,
                                           mlir::Type) {
  mlir::IntegerAttr modulus;
  mlir::Attribute lower, upper;

  if (failed(parser.parseOptionalLess()))
    return IntegerTypeInfoAttr::get(parser.getContext(), modulus, lower, upper);

  bool expectRange = true;
  if (succeeded(parser.parseOptionalKeyword("mod"))) {
    llvm::APInt value;
    mlir::OptionalParseResult res = parser.parseOptionalInteger(value);
    if (!res.has_value() || failed(*res))
      return {};
    modulus = minimalWidthIntAttr(parser.getContext(), value);
    expectRange = succeeded(parser.parseOptionalComma());
  }

  if (expectRange) {
    if (parser.parseKeyword("range") || parseRangeBounds(parser, lower, upper))
      return {};
  }

  if (parser.parseGreater())
    return {};
  return IntegerTypeInfoAttr::get(parser.getContext(), modulus, lower, upper);
}

std::optional<std::pair<llvm::APSInt, llvm::APSInt>>
IntegerTypeInfoAttr::staticBounds() const {
  mlir::IntegerAttr lo = staticLower(), hi = staticUpper();
  if (!lo || !hi)
    return std::nullopt;
  return std::make_pair(boundValue(lo), boundValue(hi));
}

void IntegerTypeInfoAttr::print(mlir::AsmPrinter &p) const {
  mlir::IntegerAttr modulus = getModulus();
  if (!modulus && !hasRange())
    return;
  p << '<';
  if (modulus) {
    p << "mod ";
    modulus.getValue().print(p.getStream(), /*isSigned=*/false);
    if (hasRange())
      p << ", ";
  }
  if (hasRange())
    printRangeBounds(p, staticLower(), staticUpper());
  p << '>';
}

//===----------------------------------------------------------------------===//
// TypeOp
//===----------------------------------------------------------------------===//

/// Builds a `TypeOp` with the given Ada type name, MLIR type, and metadata.
/// @param odsBuilder MLIR op builder used to intern `name` as a `StringAttr`.
/// @param odsState   Operation construction state accumulating attributes.
/// @param name       Ada type declaration name.
/// @param mlirType   Corresponding MLIR type wrapped in a `TypeAttr`.
/// @param typeInfo   Kind-specific metadata. One of the Ada dialect type info
///                   attributes, or null (unconstrained subtype).
/// @param parent     Immediate subtype mark, or null for a type declaration.
void TypeOp::build(mlir::OpBuilder &odsBuilder, mlir::OperationState &odsState,
                   llvm::StringRef name, mlir::Type mlirType,
                   mlir::Attribute typeInfo, mlir::FlatSymbolRefAttr parent) {
  odsState.addAttribute(getSymNameAttrName(odsState.name),
                        odsBuilder.getStringAttr(name));
  odsState.addAttribute(getMlirTypeAttrName(odsState.name),
                        mlir::TypeAttr::get(mlirType));
  if (typeInfo)
    odsState.addAttribute(getTypeInfoAttrName(odsState.name), typeInfo);
  if (parent) {
    odsState.addAttribute(getKindAttrName(odsState.name),
                          odsBuilder.getI32IntegerAttr(
                              static_cast<int32_t>(AdaTypeKind::Subtype)));
    odsState.addAttribute(getParentAttrName(odsState.name), parent);
  }
}

bool TypeOp::isAnonymous() {
  return bareName(getSymName()).starts_with(kAnonymousTypePrefix);
}

bool TypeOp::hasDefaultValue() {
  for (TypeOp type = *this; type;) {
    if (type.getHasDefaultValueAttr())
      return true;
    auto base = type.getParentAttr();
    type = base ? lookupAdaType(type, base) : TypeOp{};
  }
  return false;
}

TypeOp TypeOp::getConstraintType() {
  TypeOp type = *this;
  while (type.isSubtype() && !type.getTypeInfoAttr()) {
    auto parent = lookupAdaType(type, type.getParentAttr());
    if (!parent)
      break;
    type = parent;
  }
  return type;
}

bool TypeOp::hasDynamicRange() {
  auto info = mlir::dyn_cast_or_null<IntegerTypeInfoAttr>(
      getConstraintType().getTypeInfoAttr());
  return info && info.hasRange() && !info.staticBounds();
}

llvm::LogicalResult TypeOp::verify() {
  if (static_cast<bool>(getKindAttr()) != static_cast<bool>(getParentAttr()))
    return emitOpError("kind and parent must be specified together");
  if (mlir::Attribute info = getTypeInfoAttr()) {
    if (!mlir::isa<EnumTypeInfoAttr, IntegerTypeInfoAttr, FloatTypeInfoAttr,
                   ArrayTypeInfoAttr>(info))
      return emitOpError() << "unsupported type_info attribute kind";

    bool kindMatches;
    if (mlir::isa<FloatTypeInfoAttr>(info))
      kindMatches = mlir::isa<mlir::FloatType>(getMlirType());
    else if (mlir::isa<ArrayTypeInfoAttr>(info))
      kindMatches = mlir::isa<ada::ArrayType>(getMlirType());
    else
      kindMatches = mlir::isa<mlir::IntegerType>(getMlirType());

    if (!kindMatches)
      return emitOpError() << "type_info kind does not match mlir_type";

    // Reconcile array_info metadata with the layout type.
    if (auto arrayInfo = mlir::dyn_cast<ArrayTypeInfoAttr>(info)) {
      auto arrayType = mlir::cast<ada::ArrayType>(getMlirType());
      llvm::ArrayRef<int64_t> extents = arrayType.getExtents();
      if (arrayInfo.rank() != extents.size())
        return emitOpError() << "array_info rank " << arrayInfo.rank()
                             << " does not match type rank " << extents.size();

      for (unsigned d = 0; d < extents.size(); ++d) {
        mlir::IntegerAttr lo = arrayInfo.staticLower(d);
        mlir::IntegerAttr hi = arrayInfo.staticUpper(d);
        bool boundsStatic = lo && hi; // both bounds known
        bool extentStatic = !mlir::ShapedType::isDynamic(extents[d]);
        if (boundsStatic != extentStatic)
          return emitOpError()
                 << "dimension " << d
                 << ": extent and bounds disagree on being dynamic";
        if (boundsStatic) {
          auto count = arrayExtent(lo.getValue(), hi.getValue());
          if (!count)
            return emitOpError() << "array extent exceeds the layout limit at "
                                    "dimension "
                                 << d;
          if (count.value() != extents[d])
            return emitOpError() << "array_info bounds imply extent "
                                 << count.value() << " but type extent is "
                                 << extents[d] << " at dimension " << d;
        }
      }
    }
  } else if (!isSubtype()) {
    return emitOpError()
           << "non-subtype declaration must carry a type_info attribute";
  }
  return mlir::success();
}

/// Cross-check the types this one names.
llvm::LogicalResult
TypeOp::verifySymbolUses(mlir::SymbolTableCollection &symbolTables) {
  // Best-effort component check, mirroring the base link below.
  auto arrayInfo = mlir::dyn_cast_or_null<ArrayTypeInfoAttr>(getTypeInfoAttr());
  auto arrayType = mlir::dyn_cast<ada::ArrayType>(getMlirType());
  if (arrayInfo && arrayType)
    if (auto compOp = mlir::dyn_cast_or_null<TypeOp>(lookupSymbolFrom(
            getOperation(), arrayInfo.getComponent().getValue(),
            &symbolTables)))
      if (compOp.getMlirType() != arrayType.getComponentType())
        return emitOpError()
               << "array component '" << arrayInfo.getComponent().getValue()
               << "' has mlir_type " << compOp.getMlirType() << ", expected "
               << arrayType.getComponentType();
  if (auto parent = getParentAttr()) {
    // Best-effort cross-check: hoisting moves type symbols across scopes
    // mid-pipeline, so an unresolved parent is not an error here.
    auto *sym =
        lookupSymbolFrom(getOperation(), parent.getValue(), &symbolTables);
    if (auto parentOp = mlir::dyn_cast_or_null<TypeOp>(sym)) {
      if (parentOp.getMlirType() != getMlirType())
        return emitOpError()
               << "parent type '" << parent.getValue()
               << "' has different mlir_type (" << parentOp.getMlirType()
               << " vs " << getMlirType() << ")";
    } else if (sym) {
      return emitOpError() << "parent symbol '" << parent.getValue()
                           << "' is not an ada.type";
    }
  }
  return mlir::success();
}

// Provide a value for reads reached before any write. Return zero unless known
// type metadata excludes it, then use the integer range's lower bound or the
// first enumeration literal's representation value.
static mlir::Value createDefaultObjectValue(mlir::Operation *op,
                                            QualType typedType,
                                            mlir::OpBuilder &builder) {
  auto machineType = typedType.getMlirType();
  mlir::Attribute value = builder.getZeroAttr(machineType);
  if (auto integerType = mlir::dyn_cast<mlir::IntegerType>(machineType)) {
    auto typeOp = lookupAdaType(op, typedType.getAdaType());
    if (typeOp) {
      auto info = typeOp.getConstraintType().getTypeInfoAttr();
      if (auto integer = mlir::dyn_cast_or_null<IntegerTypeInfoAttr>(info)) {
        if (auto bounds = integer.staticBounds()) {
          llvm::APSInt zero(llvm::APInt(1, 0));
          if (!inStaticRange(zero, bounds->first, bounds->second))
            value = builder.getIntegerAttr(
                integerType, bounds->first.extOrTrunc(integerType.getWidth()));
        }
      } else if (auto enumeration =
                     mlir::dyn_cast_or_null<EnumTypeInfoAttr>(info)) {
        auto values = enumeration.getValues();
        if (!values.empty() && !llvm::is_contained(values, int64_t{0}))
          value = builder.getIntegerAttr(integerType, values.front());
      }
    }
  }
  return ConstantOp::create(builder, op->getLoc(), typedType, value);
}

//===----------------------------------------------------------------------===//
// ObjectOp
//===----------------------------------------------------------------------===//

// Promote only entry block scalars with a resolved base type.
llvm::SmallVector<mlir::MemorySlot> ObjectOp::getPromotableSlots() {
  if (!getOperation()->getBlock()->isEntryBlock())
    return {};
  auto qual = objectValueType(getType());
  if (!isNumericMachineType(qual.getMlirType()))
    return {};
  auto base = baseOfAdaType(*this, qual.getAdaType());
  if (!base)
    return {};
  return {{getResult(), QualType::get(getContext(), qual.getMlirType(), base)}};
}

mlir::Value ObjectOp::getDefaultValue(const mlir::MemorySlot &slot,
                                      mlir::OpBuilder &builder) {
  if (auto initial = getInitial()) {
    // The initializer need not dominate the start of the entry block.
    mlir::OpBuilder::InsertionGuard guard(builder);
    builder.setInsertionPointAfter(*this);
    return requalify(builder, unnamedLoc(getLoc()), initial, slot.elemType);
  }
  return createDefaultObjectValue(*this, mlir::cast<QualType>(slot.elemType),
                                  builder);
}

void ObjectOp::handleBlockArgument(const mlir::MemorySlot &slot,
                                   mlir::BlockArgument argument,
                                   mlir::OpBuilder &builder) {}

std::optional<mlir::PromotableAllocationOpInterface>
ObjectOp::handlePromotionComplete(const mlir::MemorySlot &slot,
                                  mlir::Value defaultValue,
                                  mlir::OpBuilder &builder) {
  // Only remove defaults created for promotion, never the original initializer.
  if (defaultValue && defaultValue != getInitial() && defaultValue.use_empty())
    defaultValue.getDefiningOp()->erase();
  erase();
  return std::nullopt;
}

llvm::LogicalResult ObjectOp::verify() {
  auto function = (*this)->getParentOfType<mlir::FunctionOpInterface>();
  if (!function)
    return emitOpError("must be nested in a subprogram or function");

  auto valueType = objectValueType(getType());
  if (getInitial() &&
      mlir::cast<QualType>(getInitial().getType()).getMlirType() !=
          valueType.getMlirType())
    return emitOpError("initializer and object must share a machine type");

  return mlir::success();
}

// The initializer may have the object's nominal type or its resolved base type.
llvm::LogicalResult ObjectOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  if (!getInitial())
    return mlir::success();
  auto qual = objectValueType(getType());
  auto initial = mlir::cast<QualType>(getInitial().getType());
  if (initial == qual)
    return mlir::success();
  auto base = baseOfAdaType(*this, qual.getAdaType());
  if (!base || initial.getAdaType() != base ||
      initial.getMlirType() != qual.getMlirType())
    return emitOpError(
        "initializer must have the object's nominal or base type");
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// ReadOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult ReadOp::verify() {
  auto valueType = objectValueType(getReference().getType());
  if (mlir::cast<QualType>(getType()).getMlirType() != valueType.getMlirType())
    return emitOpError(
        "result and referenced object must share a machine type");
  return mlir::success();
}

llvm::LogicalResult ReadOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  auto valueType = objectValueType(getReference().getType());
  auto resultType = mlir::cast<QualType>(getType());
  if (resultType == valueType)
    return mlir::success();
  auto base = baseOfAdaType(*this, valueType.getAdaType());
  if (!base || resultType.getAdaType() != base)
    return emitOpError("result must have the object's nominal or base type");
  return mlir::success();
}

bool ReadOp::loadsFrom(const mlir::MemorySlot &slot) {
  return getReference() == slot.ptr;
}

bool ReadOp::storesTo(const mlir::MemorySlot &slot) { return false; }

mlir::Value ReadOp::getStored(const mlir::MemorySlot &slot,
                              mlir::OpBuilder &builder, mlir::Value reachingDef,
                              const mlir::DataLayout &dataLayout) {
  llvm_unreachable("a read does not store a value");
}

bool ReadOp::canUsesBeRemoved(
    const mlir::MemorySlot &slot,
    const llvm::SmallPtrSetImpl<mlir::OpOperand *> &blockingUses,
    llvm::SmallVectorImpl<mlir::OpOperand *> &newBlockingUses,
    const mlir::DataLayout &dataLayout) {
  return blockingUses.size() == 1 &&
         (*blockingUses.begin())->get() == slot.ptr &&
         getReference() == slot.ptr;
}

mlir::DeletionKind ReadOp::removeBlockingUses(
    const mlir::MemorySlot &slot,
    const llvm::SmallPtrSetImpl<mlir::OpOperand *> &blockingUses,
    mlir::OpBuilder &builder, mlir::Value reachingDefinition,
    const mlir::DataLayout &dataLayout) {
  getResult().replaceAllUsesWith(
      requalify(builder, getLoc(), reachingDefinition, getType()));
  return mlir::DeletionKind::Delete;
}

namespace {
// Forward the last write in this block without crossing possible memory
// effects.
struct ForwardObjectWrite : public mlir::OpRewritePattern<ReadOp> {
  using OpRewritePattern::OpRewritePattern;

  llvm::LogicalResult
  matchAndRewrite(ReadOp op, mlir::PatternRewriter &rewriter) const override {
    for (auto *previous = op->getPrevNode(); previous;
         previous = previous->getPrevNode()) {
      if (auto write = mlir::dyn_cast<WriteOp>(previous)) {
        if (write.getReference() != op.getReference())
          break;
        rewriter.replaceOp(op, requalify(rewriter, op.getLoc(),
                                         write.getValue(), op.getType()));
        return mlir::success();
      }
      if (!mlir::isMemoryEffectFree(previous))
        break;
    }
    return mlir::failure();
  }
};
} // namespace

void ReadOp::getCanonicalizationPatterns(mlir::RewritePatternSet &results,
                                         mlir::MLIRContext *context) {
  results.add<ForwardObjectWrite>(context);
}

//===----------------------------------------------------------------------===//
// WriteOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult WriteOp::verify() {
  auto valueType = objectValueType(getReference().getType());
  if (getValue().getType() != valueType)
    return emitOpError("value must have the object's nominal type ")
           << valueType;
  return mlir::success();
}

bool WriteOp::loadsFrom(const mlir::MemorySlot &slot) { return false; }

bool WriteOp::storesTo(const mlir::MemorySlot &slot) {
  return getReference() == slot.ptr;
}

mlir::Value WriteOp::getStored(const mlir::MemorySlot &slot,
                               mlir::OpBuilder &builder,
                               mlir::Value reachingDef,
                               const mlir::DataLayout &dataLayout) {
  return requalify(builder, unnamedLoc(getLoc()), getValue(), slot.elemType);
}

bool WriteOp::canUsesBeRemoved(
    const mlir::MemorySlot &slot,
    const llvm::SmallPtrSetImpl<mlir::OpOperand *> &blockingUses,
    llvm::SmallVectorImpl<mlir::OpOperand *> &newBlockingUses,
    const mlir::DataLayout &dataLayout) {
  return blockingUses.size() == 1 &&
         (*blockingUses.begin())->get() == slot.ptr &&
         getReference() == slot.ptr;
}

mlir::DeletionKind WriteOp::removeBlockingUses(
    const mlir::MemorySlot &slot,
    const llvm::SmallPtrSetImpl<mlir::OpOperand *> &blockingUses,
    mlir::OpBuilder &builder, mlir::Value reachingDefinition,
    const mlir::DataLayout &dataLayout) {
  return mlir::DeletionKind::Delete;
}

namespace {
// Remove writes overwritten or restored from a read without intervening
// effects.
struct SimplifyObjectWrite : public mlir::OpRewritePattern<WriteOp> {
  using OpRewritePattern::OpRewritePattern;

  llvm::LogicalResult
  matchAndRewrite(WriteOp op, mlir::PatternRewriter &rewriter) const override {
    for (auto *next = op->getNextNode(); next; next = next->getNextNode()) {
      if (auto write = mlir::dyn_cast<WriteOp>(next)) {
        if (write.getReference() == op.getReference()) {
          rewriter.eraseOp(op);
          return mlir::success();
        }
      }
      // A later write might not execute if an intervening operation raises.
      if (!mlir::isPure(next))
        break;
    }

    auto read = op.getValue().getDefiningOp<ReadOp>();
    if (!read || read.getReference() != op.getReference() ||
        read->getBlock() != op->getBlock())
      return mlir::failure();
    for (auto *previous = op->getPrevNode(); previous;
         previous = previous->getPrevNode()) {
      if (previous == read.getOperation()) {
        rewriter.eraseOp(op);
        return mlir::success();
      }
      if (!mlir::isMemoryEffectFree(previous))
        break;
    }
    return mlir::failure();
  }
};
} // namespace

void WriteOp::getCanonicalizationPatterns(mlir::RewritePatternSet &results,
                                          mlir::MLIRContext *context) {
  results.add<SimplifyObjectWrite>(context);
}

//===----------------------------------------------------------------------===//
// ConstantOp
//===----------------------------------------------------------------------===//

// Assembly format: `:` <ada.qual type> `=` <value>
//   ada.constant : !ada.qual<i32, @standard.integer> = 42
//   ada.constant : !ada.qual<f32, @standard.float> = 1.000000e+00
//   ada.constant : !ada.qual<f64, @standard.long_float> = 0x400921FB54442D18
mlir::ParseResult ConstantOp::parse(mlir::OpAsmParser &parser,
                                    mlir::OperationState &result) {
  if (parser.parseColon())
    return mlir::failure();
  mlir::SMLoc typeLoc = parser.getCurrentLocation();
  mlir::Type resultType;
  if (parser.parseType(resultType))
    return mlir::failure();
  auto typedType = mlir::dyn_cast<mlir::ada::QualType>(resultType);
  if (!typedType)
    return parser.emitError(typeLoc, "expected !ada.qual result type");
  result.addTypes(resultType);
  if (parser.parseEqual())
    return mlir::failure();
  mlir::Attribute valueAttr;
  if (parser.parseAttribute(valueAttr, typedType.getMlirType()))
    return mlir::failure();
  result.addAttribute(getValueAttrName(result.name), valueAttr);
  return mlir::success();
}

void ConstantOp::print(mlir::OpAsmPrinter &p) {
  p << " : " << getResult().getType() << " = ";
  p.printAttributeWithoutType(getValue());
}

llvm::LogicalResult ConstantOp::verify() {
  auto typedResult = mlir::cast<ada::QualType>(getResult().getType());
  // Kind before type: the parser types any attribute it accepts to the
  // result's machine type, so a `StringAttr` can arrive typed `i32`.
  if (!mlir::isa<mlir::IntegerAttr, mlir::FloatAttr>(getValue()))
    return emitOpError() << "value must be an integer or float attribute";
  auto typedAttr = mlir::cast<mlir::TypedAttr>(getValue());
  if (typedAttr.getType() != typedResult.getMlirType())
    return emitOpError() << "value type (" << typedAttr.getType()
                         << ") does not match result mlir type ("
                         << typedResult.getMlirType() << ")";
  return mlir::success();
}

mlir::OpFoldResult ConstantOp::fold(FoldAdaptor) { return getValue(); }

std::optional<llvm::APSInt> ConstantOp::getIntValue() {
  auto attr = mlir::dyn_cast<mlir::IntegerAttr>(getValue());
  if (!attr)
    return std::nullopt;
  // The Ada type gives the signedness.
  auto type = mlir::cast<QualType>(getResult().getType());
  return llvm::APSInt(attr.getValue(), isUnsignedOrderQualType(*this, type));
}

//===----------------------------------------------------------------------===//
// ConvertOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult ConvertOp::verify() {
  // Only numeric values are converted.
  mlir::Type source =
      mlir::cast<ada::QualType>(getInput().getType()).getMlirType();
  mlir::Type target =
      mlir::cast<ada::QualType>(getResult().getType()).getMlirType();
  if (!isNumericMachineType(source))
    return emitOpError() << "unsupported source type: " << source;
  if (!isNumericMachineType(target))
    return emitOpError() << "unsupported target type: " << target;
  // An implicit conversion stays within one numeric class (@rm{4-6}(60)). Only
  // an explicit one can convert between integer and float (@rm{4-6}(24.1/2)).
  if (getKind() == AdaConversionKind::Implicit &&
      mlir::isa<mlir::IntegerType>(source) !=
          mlir::isa<mlir::IntegerType>(target))
    return emitOpError() << "implicit conversion between integer and float: "
                         << source << " to " << target;
  return mlir::success();
}

llvm::LogicalResult ConvertOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  // A target subtype with a dynamic bound takes the descriptor elaborated at
  // its declaration (@rm{3-2-2}). Unresolved types are not checked.
  auto target = mlir::cast<QualType>(getType());
  if (getRange() || getInput().getType() == target)
    return mlir::success();
  TypeOp typeOp = lookupAdaType(*this, target.getAdaType());
  if (!typeOp || !typeOp.isSubtype())
    return mlir::success();
  if (typeOp.hasDynamicRange())
    return emitOpError() << "target subtype " << target.getAdaType()
                         << " has a dynamic bound but no range operand";
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// IndexOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult IndexOp::verify() {
  auto indexType = mlir::cast<ada::QualType>(getIndex().getType());

  auto arrayQual = objectValueType(getArray().getType());
  if (!arrayQual)
    return emitOpError("array operand must identify an Ada object");
  auto layout = mlir::dyn_cast<ada::ArrayType>(arrayQual.getMlirType());
  if (!layout)
    return emitOpError("array object must have an ada.array value type");

  // The index is an integer-machine qual.
  if (!mlir::isa<mlir::IntegerType>(indexType.getMlirType()))
    return emitOpError() << "index type must be an integer, got "
                         << indexType.getMlirType();

  // The result element is the array's component type.
  auto resultQual = objectValueType(getResult().getType());
  if (!resultQual)
    return emitOpError("result element type must be ada.qual");
  if (resultQual.getMlirType() != layout.getComponentType())
    return emitOpError() << "result component " << resultQual.getMlirType()
                         << " does not match array component "
                         << layout.getComponentType();

  return mlir::success();
}

//===----------------------------------------------------------------------===//
// RangeOp
//===----------------------------------------------------------------------===//

// Restrict the range's `boundType` to a scalar machine kind (matching
// `BinOp`/`CmpOp`) and pin the bounds' machine type to it. The bounds carry the
// base subtype identity, so the match is on the machine type alone.
llvm::LogicalResult RangeOp::verify() {
  mlir::Type boundType =
      mlir::cast<ada::RangeType>(getResult().getType()).getBoundType();
  if (!isNumericMachineType(boundType))
    return emitOpError() << "range bound type must be integer or float, got "
                         << boundType;
  mlir::Type boundMachineType =
      mlir::cast<ada::QualType>(getLow().getType()).getMlirType();
  if (boundMachineType != boundType)
    return emitOpError() << "bound machine type " << boundMachineType
                         << " does not match range bound type " << boundType;
  return mlir::success();
}

std::pair<mlir::TypedAttr, mlir::TypedAttr> RangeOp::staticBounds() {
  mlir::TypedAttr lo, hi;
  mlir::matchPattern(getLow(), mlir::m_Constant(&lo));
  mlir::matchPattern(getHigh(), mlir::m_Constant(&hi));
  return {lo, hi};
}

bool RangeOp::hasStaticBounds(const llvm::APSInt &lo, const llvm::APSInt &hi) {
  auto [low, high] = staticBounds();
  auto lowAttr = mlir::dyn_cast_or_null<mlir::IntegerAttr>(low);
  auto highAttr = mlir::dyn_cast_or_null<mlir::IntegerAttr>(high);
  if (!lowAttr || !highAttr)
    return false;
  auto qual = mlir::cast<QualType>(getLow().getType());
  bool isUnsigned = isUnsignedOrderQualType(*this, qual);
  return llvm::APSInt::compareValues(
             llvm::APSInt(lowAttr.getValue(), isUnsigned), lo) == 0 &&
         llvm::APSInt::compareValues(
             llvm::APSInt(highAttr.getValue(), isUnsigned), hi) == 0;
}

//===----------------------------------------------------------------------===//
// RangeCheckOp, IndexCheckOp and RequalifyOp
//===----------------------------------------------------------------------===//

/// These ops forward the machine value unchanged, so only the qualification
/// may differ between `value` and `result`.
template <typename OpTy>
static llvm::LogicalResult verifySameRepresentation(OpTy op) {
  auto source = mlir::cast<ada::QualType>(op.getValue().getType());
  auto target = mlir::cast<ada::QualType>(op.getResult().getType());
  if (source.getMlirType() != target.getMlirType())
    return op.emitOpError()
           << "value machine type " << source.getMlirType()
           << " does not match result machine type " << target.getMlirType();
  return mlir::success();
}

/// Both must belong to one type (share a base, @rm{3-2-2}), checked when both
/// `ada.type` symbols resolve.
template <typename OpTy> static llvm::LogicalResult verifySameBase(OpTy op) {
  auto source = mlir::cast<ada::QualType>(op.getValue().getType());
  auto target = mlir::cast<ada::QualType>(op.getResult().getType());
  mlir::FlatSymbolRefAttr sourceBase = baseOfAdaType(op, source.getAdaType());
  mlir::FlatSymbolRefAttr targetBase = baseOfAdaType(op, target.getAdaType());
  if (sourceBase && targetBase && sourceBase != targetBase)
    return op.emitOpError()
           << "value type " << source.getAdaType() << " and result type "
           << target.getAdaType() << " do not share a base type";
  return mlir::success();
}

llvm::LogicalResult RangeCheckOp::verify() {
  return verifySameRepresentation(*this);
}

llvm::LogicalResult
RangeCheckOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  return verifySameBase(*this);
}

llvm::LogicalResult IndexCheckOp::verify() {
  return verifySameRepresentation(*this);
}

llvm::LogicalResult
IndexCheckOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  return verifySameBase(*this);
}

llvm::LogicalResult RequalifyOp::verify() {
  return verifySameRepresentation(*this);
}

llvm::LogicalResult
RequalifyOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  return verifySameBase(*this);
}

// A requalification has no semantic effect: `A -> A` folds to its value.
mlir::OpFoldResult RequalifyOp::fold(FoldAdaptor) {
  if (getValue().getType() == getType())
    return getValue();
  return {};
}

namespace {
// Collapse `A -> B -> C` to `A -> C`: the intermediate requalification has no
// semantic effect. When `C` is `A`, the new op then folds away.
struct CollapseRequalifyChain : public mlir::OpRewritePattern<RequalifyOp> {
  using OpRewritePattern<RequalifyOp>::OpRewritePattern;

  llvm::LogicalResult
  matchAndRewrite(RequalifyOp op,
                  mlir::PatternRewriter &rewriter) const override {
    auto previous = op.getValue().getDefiningOp<RequalifyOp>();
    if (!previous)
      return mlir::failure();
    rewriter.replaceOpWithNewOp<RequalifyOp>(op, op.getResult().getType(),
                                             previous.getValue());
    return mlir::success();
  }
};
} // namespace

void RequalifyOp::getCanonicalizationPatterns(mlir::RewritePatternSet &results,
                                              mlir::MLIRContext *context) {
  results.add<CollapseRequalifyChain>(context);
}

//===----------------------------------------------------------------------===//
// AttrOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult AttrOp::verify() {
  // The only bound-reading attributes modelled so far (@rm{3-5}); names are
  // lowercased, as Ada identifiers are normalized elsewhere.
  if (getName() != "first" && getName() != "last")
    return emitOpError() << "unsupported attribute '" << getName()
                         << "'; expected \"first\" or \"last\"";
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// Operator assembly-format directives
//===----------------------------------------------------------------------===//

// `custom<Operator>($kind)`: the predefined operator as a quoted keyword
// (`"+"`, `"="`, `"not"`): the symbol/enum mapping is the only part of these
// ops not expressible declaratively. One directive, overloaded per operator
// enum, shared by `binop`, `cmp`, and `unop`.

/// Parse a quoted operator of the enum attribute `AttrTy`, named a `what`
/// operator in the diagnostic.
template <typename AttrTy>
static mlir::ParseResult parseOperatorKind(mlir::OpAsmParser &parser,
                                           AttrTy &kind, llvm::StringRef what) {
  std::string sym;
  SMLoc loc = parser.getCurrentLocation();
  if (parser.parseString(&sym))
    return mlir::failure();
  auto k = ada::symbolizeEnum<typename AttrTy::ValueType>(sym);
  if (!k)
    return parser.emitError(loc, "unknown ")
           << what << " operator '" << sym << "'";
  kind = AttrTy::get(parser.getContext(), *k);
  return mlir::success();
}
static mlir::ParseResult parseOperator(mlir::OpAsmParser &parser,
                                       ada::AdaBinaryOpAttr &kind) {
  return parseOperatorKind(parser, kind, "binary");
}
static mlir::ParseResult parseOperator(mlir::OpAsmParser &parser,
                                       ada::AdaRelationalOpAttr &kind) {
  return parseOperatorKind(parser, kind, "relational");
}
static mlir::ParseResult parseOperator(mlir::OpAsmParser &parser,
                                       ada::AdaUnaryOpAttr &kind) {
  return parseOperatorKind(parser, kind, "unary");
}

static void printOperator(mlir::OpAsmPrinter &p, mlir::Operation *,
                          ada::AdaBinaryOpAttr kind) {
  p.printString(ada::stringifyAdaBinaryOp(kind.getValue()));
}
static void printOperator(mlir::OpAsmPrinter &p, mlir::Operation *,
                          ada::AdaRelationalOpAttr kind) {
  p.printString(ada::stringifyAdaRelationalOp(kind.getValue()));
}
static void printOperator(mlir::OpAsmPrinter &p, mlir::Operation *,
                          ada::AdaUnaryOpAttr kind) {
  p.printString(ada::stringifyAdaUnaryOp(kind.getValue()));
}

// `custom<Checks>($checks)`: the optional `checks<overflow|...>` group on
// `ada.binop` and `ada.unop` (`|`-separated, matching the bit enum's spelling).
// An absent group leaves the attribute null.
static mlir::ParseResult parseChecks(mlir::OpAsmParser &parser,
                                     ada::AdaChecksAttr &checks) {
  if (failed(parser.parseOptionalKeyword("checks")))
    return mlir::success();
  auto bits = ada::AdaChecks{};
  if (parser.parseLess())
    return mlir::failure();
  do {
    llvm::StringRef flag;
    SMLoc flagLoc = parser.getCurrentLocation();
    if (parser.parseKeyword(&flag))
      return mlir::failure();
    auto bit = ada::symbolizeAdaChecks(flag);
    if (!bit)
      return parser.emitError(flagLoc, "unknown check '") << flag << "'";
    bits = bits | *bit;
  } while (succeeded(parser.parseOptionalVerticalBar()));
  if (parser.parseGreater())
    return mlir::failure();
  checks = ada::AdaChecksAttr::get(parser.getContext(), bits);
  return mlir::success();
}
static void printChecks(mlir::OpAsmPrinter &p, mlir::Operation *,
                        ada::AdaChecksAttr checks) {
  if (checks && checks.getValue() != ada::AdaChecks{})
    p << " checks<" << ada::stringifyAdaChecks(checks.getValue()) << ">";
}

/// The machine type of `type`: its underlying type for an `ada.qual`.
static mlir::Type machineTypeOf(mlir::Type type) {
  auto typed = mlir::dyn_cast<ada::QualType>(type);
  return typed ? typed.getMlirType() : type;
}

/// Operator values may have different subtypes of one type (@rm{4-5}): the
/// `types` must all be `ada.qual` or none, with one machine type. `what` names
/// them in the diagnostic ("operands", "operands and result").
static llvm::LogicalResult
verifySameMachineType(mlir::Operation *op, llvm::ArrayRef<mlir::Type> types,
                      llvm::StringRef what) {
  mlir::Type first = types.front();
  for (mlir::Type type : types.drop_front())
    if (mlir::isa<ada::QualType>(first) != mlir::isa<ada::QualType>(type) ||
        machineTypeOf(first) != machineTypeOf(type))
      return op->emitOpError()
             << "requires " << what << " to share a machine type, got " << first
             << " and " << type;
  return mlir::success();
}

/// Same, for the base type, checked for the `ada.type` symbols that resolve.
static llvm::LogicalResult verifySameBaseType(mlir::Operation *op,
                                              llvm::ArrayRef<mlir::Type> types,
                                              llvm::StringRef what) {
  mlir::FlatSymbolRefAttr firstSym, firstBase;
  for (mlir::Type type : types) {
    auto qual = mlir::dyn_cast<ada::QualType>(type);
    mlir::FlatSymbolRefAttr base =
        qual ? baseOfAdaType(op, qual.getAdaType()) : nullptr;
    if (!base)
      continue;
    if (!firstBase) {
      firstSym = qual.getAdaType();
      firstBase = base;
    } else if (base != firstBase) {
      return op->emitOpError()
             << "requires " << what << " to share a base type, got " << firstSym
             << " and " << qual.getAdaType();
    }
  }
  return mlir::success();
}

/// Operators apply to integer and float machine types only.
static llvm::LogicalResult verifyNumeric(mlir::Operation *op, mlir::Type type) {
  if (!isNumericMachineType(type))
    return op->emitOpError() << "unsupported operand type " << type
                             << "; expected integer or float";
  return mlir::success();
}

/// An op with a run-time check can raise Constraint_Error (@rm{11-5}), so it
/// must not be evaluated where the program would not evaluate it.
static mlir::Speculation::Speculatability
speculatabilityOf(std::optional<AdaChecks> checks) {
  return checks && *checks != AdaChecks{} ? mlir::Speculation::NotSpeculatable
                                          : mlir::Speculation::Speculatable;
}

// Model a possible raise as a write to preserve unused checks and their order
// relative to other effects. Unchecked operations have no memory effects.
static void checkEffects(
    std::optional<AdaChecks> checks,
    llvm::SmallVectorImpl<mlir::MemoryEffects::EffectInstance> &effects) {
  if (checks && *checks != AdaChecks{})
    effects.emplace_back(mlir::MemoryEffects::Write::get());
}

//===----------------------------------------------------------------------===//
// OverflowCheckOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult OverflowCheckOp::verify() {
  return verifyNumeric(*this, machineTypeOf(getLhs().getType()));
}

//===----------------------------------------------------------------------===//
// BinOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult BinOp::verify() {
  if (failed(verifySameMachineType(
          *this, {getLhs().getType(), getRhs().getType(), getType()},
          "operands and result")))
    return mlir::failure();
  mlir::Type type = machineTypeOf(getType());
  if (failed(verifyNumeric(*this, type)))
    return mlir::failure();
  // `mod` and `rem` are defined for integer types only (@rm{4-5-5}).
  if (mlir::isa<mlir::FloatType>(type) &&
      (getKind() == AdaBinaryOp::Mod || getKind() == AdaBinaryOp::Rem))
    return emitOpError() << "unsupported operand type " << type
                         << "; expected integer";
  return mlir::success();
}

llvm::LogicalResult BinOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  return verifySameBaseType(*this,
                            {getLhs().getType(), getRhs().getType(), getType()},
                            "operands and result");
}

mlir::Speculation::Speculatability BinOp::getSpeculatability() {
  return speculatabilityOf(getChecks());
}

void BinOp::getEffects(
    llvm::SmallVectorImpl<mlir::MemoryEffects::EffectInstance> &effects) {
  checkEffects(getChecks(), effects);
}

//===----------------------------------------------------------------------===//
// CmpOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult CmpOp::verify() {
  if (failed(verifySameMachineType(
          *this, {getLhs().getType(), getRhs().getType()}, "operands")) ||
      failed(verifyNumeric(*this, machineTypeOf(getLhs().getType()))))
    return mlir::failure();

  // Relational operators yield the predefined type Boolean (@rm{4-5-2}).
  mlir::Type resultType = machineTypeOf(getResult().getType());
  if (!resultType.isInteger(1))
    return emitOpError() << "result must be Boolean (i1), got " << resultType;
  return mlir::success();
}

llvm::LogicalResult CmpOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  return verifySameBaseType(*this, {getLhs().getType(), getRhs().getType()},
                            "operands");
}

//===----------------------------------------------------------------------===//
// UnOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult UnOp::verify() {
  mlir::Type type = machineTypeOf(getOperand().getType());
  if (failed(verifySameMachineType(*this, {getOperand().getType(), getType()},
                                   "operand and result")) ||
      failed(verifyNumeric(*this, type)))
    return mlir::failure();

  if (mlir::isa<mlir::FloatType>(type) && getKind() == AdaUnaryOp::Not)
    return emitOpError() << "unsupported operand type " << type
                         << "; expected integer";

  if (type.isInteger(1) && getKind() != AdaUnaryOp::Not)
    return emitOpError() << "unsupported operand type " << type
                         << "; expected integer or float";

  return mlir::success();
}

llvm::LogicalResult UnOp::verifySymbolUses(mlir::SymbolTableCollection &) {
  return verifySameBaseType(*this, {getOperand().getType(), getType()},
                            "operand and result");
}

mlir::Speculation::Speculatability UnOp::getSpeculatability() {
  return speculatabilityOf(getChecks());
}

void UnOp::getEffects(
    llvm::SmallVectorImpl<mlir::MemoryEffects::EffectInstance> &effects) {
  checkEffects(getChecks(), effects);
}

//===----------------------------------------------------------------------===//
// UnwrapOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult UnwrapOp::verify() {
  auto qual = mlir::dyn_cast<ada::QualType>(getValue().getType());
  if (!qual)
    return emitOpError() << "operand must be an ada.qual type, got "
                         << getValue().getType();
  if (getResult().getType() != qual.getMlirType())
    return emitOpError() << "result type " << getResult().getType()
                         << " must be the operand's underlying type "
                         << qual.getMlirType();
  return mlir::success();
}

// Unwrapping a wrapped value gives the value back.
mlir::OpFoldResult UnwrapOp::fold(FoldAdaptor) {
  if (auto wrap = getValue().getDefiningOp<WrapOp>())
    return wrap.getValue();
  return {};
}

//===----------------------------------------------------------------------===//
// WrapOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult WrapOp::verify() {
  auto qual = mlir::cast<ada::QualType>(getResult().getType());
  if (getValue().getType() != qual.getMlirType())
    return emitOpError() << "operand type " << getValue().getType()
                         << " must be the result's underlying type "
                         << qual.getMlirType();
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// bareName
//===----------------------------------------------------------------------===//

llvm::StringRef mlir::ada::bareName(llvm::StringRef qualified) {
  llvm::StringRef seg = qualified.rsplit('.').second;
  if (seg.empty())
    seg = qualified;
  // Drop the `__N` collision suffix added by MLIRGen's makeUnique. Other double
  // underscores (in names LALVM generates) are kept.
  size_t pos = seg.rfind("__");
  if (pos != llvm::StringRef::npos && pos + 2 < seg.size() &&
      llvm::all_of(seg.substr(pos + 2), llvm::isDigit))
    seg = seg.substr(0, pos);
  return seg;
}

//===----------------------------------------------------------------------===//
// SubpOp
//===----------------------------------------------------------------------===//

/// Map a bare Ada operator symbol to the corresponding GNAT O-name.
/// `numArgs` disambiguates `+`/`-` (1 = unary, 2 = binary).
/// Returns an empty StringRef for non-operator symbols.
static llvm::StringRef gnatOperatorName(llvm::StringRef sym, unsigned numArgs) {
  if (sym == "+")
    return numArgs == 1 ? "Oplus" : "Oadd";
  if (sym == "-")
    return numArgs == 1 ? "Ominus" : "Osubtract";
  return llvm::StringSwitch<llvm::StringRef>(sym)
      .Case("&", "Oconcat")
      .Case("*", "Omultiply")
      .Case("**", "Oexpon")
      .Case("/", "Odivide")
      .Case("/=", "One")
      .Case("<", "Olt")
      .Case("<=", "Ole")
      .Case("=", "Oeq")
      .Case(">", "Ogt")
      .Case(">=", "Oge")
      .Case("abs", "Oabs")
      .Case("and", "Oand")
      .Case("mod", "Omod")
      .Case("not", "Onot")
      .Case("or", "Oor")
      .Case("rem", "Orem")
      .Case("xor", "Oxor")
      .Default("");
}

/// Return the GNAT ABI name for this subprogram, derived from the unique
/// qualified dialect sym_name: split on the dot, map operator segments to their
/// GNAT O-names (e.g. + to Oadd) via gnatOperatorName, and join with double
/// underscores (e.g. proc.b.inner to proc__b__inner). Library subprogram units
/// (a public symbol with a single segment) get the _ada_ prefix; reading
/// visibility rather than the op's parent keeps the name stable across passes
/// that move the op to module level.
std::string SubpOp::getMangledName() {
  llvm::SmallVector<llvm::StringRef> segs;
  getSymName().split(segs, '.');
  std::string name;
  for (size_t i = 0; i < segs.size(); ++i) {
    std::string seg = segs[i].str();
    // Arity is only known for the leaf segment (this op); a non-leaf operator
    // scope is rare and defaults to binary.
    unsigned arity =
        (i + 1 == segs.size()) ? getFunctionType().getNumInputs() : 2;
    if (seg.size() <= 3)
      if (llvm::StringRef gnat = gnatOperatorName(seg, arity); !gnat.empty())
        seg = gnat.str();
    if (!name.empty())
      name += "__";
    name += seg;
  }
  // Only library subprogram units are prefixed by `_ada_` (GNAT), i.e. a public
  // symbol with no enclosing scope (segs.size() == 1).
  if (isPublic() && segs.size() == 1)
    return libraryLevelSymbol(name);
  return name;
}

std::string mlir::ada::libraryLevelSymbol(llvm::StringRef name) {
  return ("_ada_" + name).str();
}

/// Builds a `SubpOp` and creates its entry block with arguments matching the
/// function type inputs.
/// @param odsBuilder MLIR op builder.
/// @param odsState   Operation construction state accumulating attributes.
/// @param name       Ada subprogram name (bare, no ABI mangling).
/// @param type       Function type. Empty result list for procedures, one
///                   result type for functions.
/// @param attrs      Additional named attributes (e.g. arg/res attrs).
void SubpOp::build(mlir::OpBuilder &odsBuilder, mlir::OperationState &odsState,
                   llvm::StringRef name, mlir::FunctionType type,
                   llvm::ArrayRef<mlir::NamedAttribute> attrs) {
  buildWithEntryBlock(odsBuilder, odsState, name, type, attrs,
                      type.getInputs());
}

unsigned SubpOp::getNumSourceFormals() {
  unsigned count = getFunctionType().getNumInputs();
  for (unsigned i = 0; i < count; ++i)
    if (getArgAttr(i, "ada.capture"))
      return i;
  return count;
}

AdaParamMode SubpOp::getFormalMode(unsigned index) {
  auto mode = getArgAttrOfType<AdaParamModeAttr>(index, "ada.mode");
  return mode ? mode.getValue() : AdaParamMode::In;
}

bool SubpOp::formalNeedsInput(unsigned index) {
  if (getFormalMode(index) != AdaParamMode::Out)
    return true;
  auto ref = mlir::dyn_cast<RefType>(getFunctionType().getInput(index));
  if (!ref)
    return false;
  auto qual = mlir::cast<QualType>(ref.getValueType());
  auto type = lookupAdaType(*this, qual.getAdaType());
  return type && type.hasDefaultValue();
}

llvm::LogicalResult SubpOp::verify() {
  for (mlir::Type result : getFunctionType().getResults())
    if (mlir::isa<RefType>(result))
      return emitOpError("cannot return an object reference");

  bool seenCapture = false;
  for (auto [i, type] : llvm::enumerate(getFunctionType().getInputs())) {
    auto modeAttr = getArgAttr(i, "ada.mode");
    if (modeAttr && !mlir::isa<AdaParamModeAttr>(modeAttr))
      return emitOpError("ada.mode must be an Ada parameter mode");
    auto mode = mlir::dyn_cast_or_null<AdaParamModeAttr>(modeAttr);
    if (auto capture = getArgAttr(i, "ada.capture")) {
      if (!mlir::isa<mlir::UnitAttr>(capture) || modeAttr)
        return emitOpError("captures require a unit ada.capture and "
                           "no source parameter mode");
      seenCapture = true;
      continue;
    }
    if (seenCapture)
      return emitOpError("capture arguments must follow source formals");
    if (mlir::isa<RefType>(type) &&
        (!mode || (mode.getValue() != AdaParamMode::Out &&
                   mode.getValue() != AdaParamMode::InOut))) {
      return emitOpError("reference formals require out or in_out ada.mode");
    }
  }
  return mlir::success();
}

/// Assembly format: standard MLIR function syntax (name, argument list,
/// optional `->` result type, attribute dictionary, region).
mlir::ParseResult SubpOp::parse(mlir::OpAsmParser &parser,
                                mlir::OperationState &result) {
  auto buildFuncType =
      [](mlir::Builder &builder, llvm::ArrayRef<mlir::Type> argTypes,
         llvm::ArrayRef<mlir::Type> results,
         mlir::function_interface_impl::VariadicFlag,
         std::string &) { return builder.getFunctionType(argTypes, results); };
  return mlir::function_interface_impl::parseFunctionOp(
      parser, result, /*allowVariadic=*/false,
      getFunctionTypeAttrName(result.name), buildFuncType,
      getArgAttrsAttrName(result.name), getResAttrsAttrName(result.name));
}

void SubpOp::print(mlir::OpAsmPrinter &p) {
  mlir::function_interface_impl::printFunctionOp(
      p, *this, /*isVariadic=*/false, getFunctionTypeAttrName(),
      getArgAttrsAttrName(), getResAttrsAttrName());
}

//===----------------------------------------------------------------------===//
// Common helpers
//===----------------------------------------------------------------------===//

/// Resolve the nested symbol `name` visible from `from`, walking enclosing
/// scopes up to the module. `lookupNearestSymbolFrom` cannot be used because
/// `SubpOp` is not itself a SymbolTable: its nested symbols (`ada.subp`,
/// `ada.type`) live in an interior `ada.decls`, a sibling of the statements
/// rather than an ancestor, so at each enclosing `SubpOp` the walk searches
/// that subprogram's `ada.decls` children too.
mlir::Operation *
mlir::ada::lookupSymbolFrom(mlir::Operation *from, llvm::StringRef name,
                            mlir::SymbolTableCollection *symbolTables) {
  auto lookupIn = [&](mlir::Operation *scope) {
    if (symbolTables)
      return symbolTables->lookupSymbolIn(
          scope, mlir::StringAttr::get(from->getContext(), name));
    return mlir::SymbolTable::lookupSymbolIn(scope, name);
  };
  for (mlir::Operation *scope = from; scope; scope = scope->getParentOp()) {
    if (mlir::isa<DeclsOp, mlir::ModuleOp>(scope))
      if (auto *sym = lookupIn(scope))
        return sym;
    if (auto subp = mlir::dyn_cast<SubpOp>(scope))
      for (mlir::Block &block : subp.getBody())
        for (mlir::Operation &op : block)
          if (auto decls = mlir::dyn_cast<DeclsOp>(&op))
            if (auto *sym = lookupIn(decls))
              return sym;
  }
  return nullptr;
}

TypeOp mlir::ada::lookupAdaType(mlir::Operation *from,
                                mlir::FlatSymbolRefAttr sym) {
  mlir::Operation *symbol = lookupSymbolFrom(from, sym.getValue());
  if (auto typeOp = mlir::dyn_cast_or_null<TypeOp>(symbol))
    return typeOp;
  // A subprogram hoisted out of its scope by ClosureConversion still names the
  // types of that scope, which stay in its `ada.decls` until
  // HoistNestedSymbolOperations. Type symbols are fully qualified, hence unique
  // in the module: search every `ada.decls`.
  auto module = mlir::dyn_cast<mlir::ModuleOp>(from);
  if (!module)
    module = from->getParentOfType<mlir::ModuleOp>();
  if (!module)
    return {};
  TypeOp found;
  module.walk([&](DeclsOp decls) {
    found = mlir::dyn_cast_or_null<TypeOp>(
        mlir::SymbolTable::lookupSymbolIn(decls, sym.getValue()));
    return found ? mlir::WalkResult::interrupt() : mlir::WalkResult::advance();
  });
  return found;
}

mlir::FlatSymbolRefAttr mlir::ada::baseOfAdaType(mlir::Operation *from,
                                                 mlir::FlatSymbolRefAttr sym) {
  TypeOp typeOp = lookupAdaType(from, sym);
  if (!typeOp)
    return {};
  auto root = rootOfAdaType(typeOp);
  return root ? mlir::FlatSymbolRefAttr::get(root.getSymNameAttr())
              : mlir::FlatSymbolRefAttr{};
}

QualType mlir::ada::baseOfAdaType(mlir::Operation *from, QualType type) {
  auto base = baseOfAdaType(from, type.getAdaType());
  return base ? QualType::get(type.getContext(), type.getMlirType(), base)
              : QualType{};
}

TypeOp mlir::ada::rootOfAdaType(TypeOp typeOp) {
  while (typeOp && typeOp.isSubtype()) {
    TypeOp baseOp = lookupAdaType(typeOp, typeOp.getParentAttr());
    if (!baseOp)
      break;
    typeOp = baseOp;
  }
  return typeOp;
}

TypeOp mlir::ada::rootOfAdaType(mlir::Operation *from,
                                mlir::FlatSymbolRefAttr sym) {
  return rootOfAdaType(lookupAdaType(from, sym));
}

mlir::IntegerAttr mlir::ada::modulusOfAdaType(TypeOp typeOp) {
  // A subtype records only its range: the modulus lives on the root.
  TypeOp root = rootOfAdaType(typeOp);
  if (!root)
    return {};
  auto info =
      mlir::dyn_cast_or_null<IntegerTypeInfoAttr>(root.getTypeInfoAttr());
  return info ? info.getModulus() : mlir::IntegerAttr();
}

mlir::IntegerAttr mlir::ada::modulusOfAdaType(mlir::Operation *from,
                                              mlir::FlatSymbolRefAttr sym) {
  return modulusOfAdaType(lookupAdaType(from, sym));
}

IntegerTypeInfoAttr
mlir::ada::intTypeInfoOfAdaType(mlir::Operation *from,
                                mlir::FlatSymbolRefAttr sym) {
  TypeOp typeOp = lookupAdaType(from, sym);
  return typeOp ? mlir::dyn_cast_or_null<IntegerTypeInfoAttr>(
                      typeOp.getConstraintType().getTypeInfoAttr())
                : IntegerTypeInfoAttr{};
}

bool mlir::ada::inStaticRange(const llvm::APSInt &value, const llvm::APSInt &lo,
                              const llvm::APSInt &hi) {
  return llvm::APSInt::compareValues(lo, value) <= 0 &&
         llvm::APSInt::compareValues(value, hi) <= 0;
}

bool mlir::ada::isKnownInStaticRange(mlir::Operation *from, mlir::Value value,
                                     const llvm::APSInt &lo,
                                     const llvm::APSInt &hi) {
  if (auto constant = value.getDefiningOp<ConstantOp>())
    if (auto known = constant.getIntValue())
      return inStaticRange(*known, lo, hi);
  auto qual = mlir::dyn_cast<QualType>(value.getType());
  auto info = qual ? intTypeInfoOfAdaType(from, qual.getAdaType())
                   : IntegerTypeInfoAttr{};
  auto bounds = info ? info.staticBounds() : std::nullopt;
  return bounds && inStaticRange(bounds->first, lo, hi) &&
         inStaticRange(bounds->second, lo, hi);
}

std::optional<int64_t> mlir::ada::arrayExtent(const llvm::APInt &lower,
                                              const llvm::APInt &upper) {
  // Only the extent must fit in int64_t. Use two extra bits so the signed
  // difference and the inclusive +1 are both exact before narrowing.
  unsigned width = std::max(lower.getBitWidth(), upper.getBitWidth()) + 2;
  llvm::APInt lo = lower.sext(width);
  llvm::APInt hi = upper.sext(width);
  if (hi.slt(lo))
    return 0;
  return (hi - lo + 1).trySExtValue();
}

bool mlir::ada::isUnsignedOrderQualType(mlir::Operation *from, QualType qual) {
  ada::TypeOp root = ada::rootOfAdaType(from, qual.getAdaType());
  if (!root)
    return false;
  if (auto intInfo = mlir::dyn_cast_or_null<ada::IntegerTypeInfoAttr>(
          root.getTypeInfoAttr()))
    return static_cast<bool>(intInfo.getModulus());
  if (auto enumInfo =
          mlir::dyn_cast_or_null<ada::EnumTypeInfoAttr>(root.getTypeInfoAttr()))
    return llvm::none_of(enumInfo.getValues(), [](int64_t v) { return v < 0; });
  return false;
}

mlir::ada::QualType mlir::ada::objectValueType(mlir::Type type) {
  if (auto ref = mlir::dyn_cast<RefType>(type))
    return mlir::dyn_cast<QualType>(ref.getValueType());
  if (auto memref = mlir::dyn_cast<mlir::MemRefType>(type))
    return mlir::dyn_cast<QualType>(memref.getElementType());
  return {};
}

llvm::APSInt mlir::ada::boundValue(mlir::IntegerAttr bound) {
  return llvm::APSInt(bound.getValue(), /*isUnsigned=*/false);
}

mlir::Value mlir::ada::createIntConstant(mlir::OpBuilder &builder,
                                         mlir::Location loc, QualType type,
                                         const llvm::APInt &value) {
  auto intType = mlir::cast<mlir::IntegerType>(type.getMlirType());
  return ConstantOp::create(
      builder, loc, type,
      mlir::IntegerAttr::get(intType, value.sextOrTrunc(intType.getWidth())));
}

mlir::Value mlir::ada::requalify(mlir::OpBuilder &builder, mlir::Location loc,
                                 mlir::Value value, mlir::Type type) {
  if (value.getType() == type)
    return value;
  return RequalifyOp::create(builder, loc, type, value);
}

mlir::Value mlir::ada::createRange(mlir::OpBuilder &builder, mlir::Location loc,
                                   mlir::Value lo, mlir::Value hi,
                                   mlir::FlatSymbolRefAttr sym) {
  auto boundType = mlir::cast<QualType>(lo.getType()).getMlirType();
  auto rangeType = RangeType::get(builder.getContext(), boundType, sym);
  return RangeOp::create(builder, loc, rangeType, lo, hi);
}

mlir::Value mlir::ada::getOrCreateStaticRange(
    mlir::OpBuilder &builder, mlir::Location loc, mlir::FlatSymbolRefAttr sym,
    QualType baseQual, const llvm::APInt &lo, const llvm::APInt &hi) {
  auto intType = mlir::cast<mlir::IntegerType>(baseQual.getMlirType());
  llvm::APInt low = lo.sextOrTrunc(intType.getWidth());
  llvm::APInt high = hi.sextOrTrunc(intType.getWidth());
  // A descriptor of `sym` with the same bounds, before the insertion point in
  // the same block, dominates it.
  if (mlir::Block *block = builder.getInsertionBlock()) {
    bool isUnsigned = isUnsignedOrderQualType(block->getParentOp(), baseQual);
    llvm::APSInt lower(low, isUnsigned), upper(high, isUnsigned);
    for (mlir::Operation &op :
         llvm::make_range(block->begin(), builder.getInsertionPoint()))
      if (auto rangeOp = mlir::dyn_cast<RangeOp>(&op))
        if (mlir::cast<RangeType>(rangeOp.getType()).getConstrainedType() ==
                sym &&
            rangeOp.hasStaticBounds(lower, upper))
          return rangeOp.getResult();
  }
  // Separate statements: the bounds are emitted in order.
  mlir::Value loValue = createIntConstant(builder, loc, baseQual, low);
  mlir::Value hiValue = createIntConstant(builder, loc, baseQual, high);
  return createRange(builder, loc, loValue, hiValue, sym);
}

mlir::Location mlir::ada::unnamedLoc(mlir::Location loc) {
  if (auto nameLoc = mlir::dyn_cast<mlir::NameLoc>(loc))
    return nameLoc.getChildLoc();
  return loc;
}

mlir::Location mlir::ada::attachAdaTypeRef(mlir::Location loc,
                                           mlir::FlatSymbolRefAttr adaType) {
  auto nameLoc = mlir::dyn_cast<mlir::NameLoc>(loc);
  if (!nameLoc)
    return loc;
  mlir::MLIRContext *ctx = loc.getContext();
  return mlir::NameLoc::get(
      nameLoc.getName(), mlir::FusedLoc::get(ctx, {nameLoc.getChildLoc()},
                                             DITypeRefAttr::get(ctx, adaType)));
}

//===----------------------------------------------------------------------===//
// CallOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult CallOp::verify() {
  if (getResult() && mlir::isa<RefType>(getResult().getType()))
    return emitOpError("cannot return an object reference");
  for (llvm::StringRef name :
       {"ada.actual_order", "ada.initial_formals", "ada.range_formals"})
    if (auto attr = (*this)->getAttr(name))
      if (!mlir::isa<mlir::DenseI32ArrayAttr>(attr))
        return emitOpError() << name << " must be a dense i32 array";
  if (auto attrs = getArgAttrsAttr())
    if (attrs.size() != getInputs().size())
      return emitOpError("arg_attrs must match the logical arguments");
  if (auto attrs = getResAttrsAttr())
    if (attrs.size() != getNumResults())
      return emitOpError("res_attrs must match the source results");
  for (auto [name, count] :
       {std::pair<llvm::StringRef, size_t>{"ada.initial_formals",
                                           getInitialValues().size()},
        {"ada.range_formals", getCopybackRanges().size()}}) {
    auto indices = (*this)->getAttrOfType<mlir::DenseI32ArrayAttr>(name);
    if ((!indices && count) ||
        (indices && static_cast<size_t>(indices.size()) != count))
      return emitOpError() << name << " must map each operand to a formal";
    if (!indices)
      continue;
    int32_t previous = -1;
    for (int32_t index : indices.asArrayRef()) {
      if (index <= previous || static_cast<size_t>(index) >= getInputs().size())
        return emitOpError()
               << name << " must contain increasing formal indices";
      previous = index;
    }
  }
  if (auto order =
          (*this)->getAttrOfType<mlir::DenseI32ArrayAttr>("ada.actual_order")) {
    llvm::SmallVector<bool> seen(order.size(), false);
    for (int32_t index : order.asArrayRef()) {
      if (index < 0 || static_cast<size_t>(index) >= seen.size() || seen[index])
        return emitOpError(
            "ada.actual_order must be a permutation of source formals");
      seen[index] = true;
    }
  }
  return mlir::success();
}

llvm::LogicalResult
CallOp::verifySymbolUses(mlir::SymbolTableCollection &symbolTables) {
  auto subp = mlir::dyn_cast_or_null<SubpOp>(
      lookupSymbolFrom(*this, getCallee(), &symbolTables));
  if (!subp)
    return mlir::success();

  if (subp.isProcedure() && getResult())
    return emitOpError() << "callee '" << getCallee()
                         << "' is a procedure but call carries a result";
  if (subp.isFunction() && !getResult())
    return emitOpError() << "callee '" << getCallee()
                         << "' is a function but call carries no result";
  auto type = subp.getFunctionType();
  if (getInputs().size() != type.getNumInputs())
    return emitOpError("logical arguments must match the callee signature");
  if (getResult() && getResult().getType() != type.getResult(0))
    return emitOpError("result type must match the callee result");

  unsigned sourceCount = subp.getNumSourceFormals();
  if (auto order =
          (*this)->getAttrOfType<mlir::DenseI32ArrayAttr>("ada.actual_order"))
    if (order.size() != sourceCount)
      return emitOpError("ada.actual_order must cover all source formals");

  auto initialIndices =
      (*this)->getAttrOfType<mlir::DenseI32ArrayAttr>("ada.initial_formals");
  auto rangeIndices =
      (*this)->getAttrOfType<mlir::DenseI32ArrayAttr>("ada.range_formals");
  unsigned initialPos = 0, rangePos = 0;
  for (unsigned i = 0; i < type.getNumInputs(); ++i) {
    mlir::Type formal = type.getInput(i);
    mlir::Type actual = getInputs()[i].getType();
    auto mode = i < sourceCount ? subp.getFormalMode(i) : AdaParamMode::In;
    bool writable = i < sourceCount && mode != AdaParamMode::In;
    bool hasInitial = initialIndices && initialPos < initialIndices.size() &&
                      initialIndices[initialPos] == static_cast<int32_t>(i);
    bool hasRange = rangeIndices && rangePos < rangeIndices.size() &&
                    rangeIndices[rangePos] == static_cast<int32_t>(i);
    if (!writable) {
      if (actual != formal)
        return emitOpError(
            "value and capture arguments must match their formal types");
      if (hasInitial || hasRange)
        return emitOpError(
            "only writable source formals have snapshots or copyback ranges");
      continue;
    }
    auto formalRef = mlir::dyn_cast<RefType>(formal);
    auto actualRef = mlir::dyn_cast<RefType>(actual);
    if (!formalRef || !actualRef)
      return emitOpError(
          "writable arguments and formals require ada.ref types");
    auto formalQual = mlir::cast<QualType>(formalRef.getValueType());
    auto actualQual = mlir::cast<QualType>(actualRef.getValueType());
    auto base = baseOfAdaType(*this, formalQual);
    if (!base || base != baseOfAdaType(*this, actualQual))
      return emitOpError(
          "writable actual and formal must share an Ada base and machine type");
    if (hasInitial != subp.formalNeedsInput(i))
      return emitOpError("missing or unexpected writable formal snapshot");
    if (hasInitial) {
      auto expected = mode == AdaParamMode::InOut ? formalQual : base;
      if (getInitialValues()[initialPos++].getType() != expected)
        return emitOpError(
            "snapshot type does not match the formal input type");
    }
    auto actualType = lookupAdaType(*this, actualQual.getAdaType());
    bool needsRange = actualType && actualType.hasDynamicRange();
    if (hasRange != needsRange)
      return emitOpError("missing or unexpected dynamic copyback range");
    if (hasRange) {
      auto range =
          mlir::dyn_cast<RangeType>(getCopybackRanges()[rangePos++].getType());
      if (!range || range.getConstrainedType() != actualQual.getAdaType() ||
          range.getBoundType() != actualQual.getMlirType())
        return emitOpError("copyback range must describe the actual subtype");
    }
  }
  if (initialPos != getInitialValues().size() ||
      rangePos != getCopybackRanges().size())
    return emitOpError(
        "snapshots and ranges must map to writable source formals");
  return mlir::success();
}

/// Builds a `CallOp`. Pass a null `resultType` for procedure calls (no
/// result) and a non-null type for function calls (one result).
void CallOp::build(mlir::OpBuilder &builder, mlir::OperationState &state,
                   mlir::FlatSymbolRefAttr callee, mlir::Type resultType,
                   mlir::ValueRange operands, mlir::ValueRange initialValues,
                   mlir::ValueRange copybackRanges) {
  if (resultType)
    state.addTypes(resultType);
  state.addAttribute(getCalleeAttrName(state.name), callee);
  state.addOperands(operands);
  state.addOperands(initialValues);
  state.addOperands(copybackRanges);
  state.addAttribute("operandSegmentSizes",
                     builder.getDenseI32ArrayAttr(
                         {static_cast<int32_t>(operands.size()),
                          static_cast<int32_t>(initialValues.size()),
                          static_cast<int32_t>(copybackRanges.size())}));
}

//===----------------------------------------------------------------------===//
// ReturnOp
//===----------------------------------------------------------------------===//

llvm::LogicalResult ReturnOp::verify() {
  auto subp = getAncestorOp();
  mlir::FunctionType funcType = subp.getFunctionType();
  const auto &results = funcType.getResults();
  if (getNumOperands() != results.size())
    return emitOpError() << "does not return the same number of values ("
                         << getNumOperands() << ") as the enclosing function ("
                         << results.size() << ")";
  if (!getInput())
    return mlir::success();

  auto inputType = getInput().getType();
  auto resultType = results.front();
  if (inputType != resultType)
    return emitOpError() << "type of return operand (" << inputType
                         << ") doesn't match function result type ("
                         << resultType << ")";
  return mlir::success();
}

//===----------------------------------------------------------------------===//
// ArrayTypeInfoAttr
//===----------------------------------------------------------------------===//

llvm::LogicalResult ArrayTypeInfoAttr::verify(
    llvm::function_ref<mlir::InFlightDiagnostic()> emitError,
    mlir::FlatSymbolRefAttr component,
    llvm::ArrayRef<mlir::FlatSymbolRefAttr> indexTypes,
    llvm::ArrayRef<mlir::Attribute> lowerBounds,
    llvm::ArrayRef<mlir::Attribute> upperBounds) {
  if (indexTypes.empty())
    return emitError() << "array_info: array must have at least one dimension";

  if (indexTypes.size() != lowerBounds.size() ||
      indexTypes.size() != upperBounds.size())
    return emitError() << "array_info: indexTypes/lowerBounds/upperBounds "
                          "arrays must have equal length";

  bool any =
      llvm::any_of(lowerBounds, [](mlir::Attribute b) { return (bool)b; });
  bool all =
      llvm::all_of(lowerBounds, [](mlir::Attribute b) { return (bool)b; });
  if (any != all)
    return emitError() << "array_info: dimensions must be all constrained or "
                          "all unconstrained";

  return mlir::success();
}

void ArrayTypeInfoAttr::print(mlir::AsmPrinter &p) const {
  p << "<component " << getComponent();
  for (unsigned d = 0, e = rank(); d < e; ++d) {
    p << ", dim " << getIndexTypes()[d];
    if (getLowerBounds()[d] || getUpperBounds()[d]) { // constrained dim
      p << " ";
      printRangeBounds(p, staticLower(d), staticUpper(d));
    }
  }
  p << ">";
}

mlir::Attribute ArrayTypeInfoAttr::parse(mlir::AsmParser &parser, mlir::Type) {
  llvm::SMLoc loc = parser.getCurrentLocation();
  mlir::FlatSymbolRefAttr component;
  llvm::SmallVector<mlir::FlatSymbolRefAttr> indexTypes;
  llvm::SmallVector<mlir::Attribute> lowerBounds, upperBounds;

  // `<component @c`
  if (parser.parseLess() || parser.parseKeyword("component") ||
      parser.parseAttribute(component))
    return {};

  // One list element per dimension: `dim @i range LO to HI`. An omitted range
  // leaves the bounds null, i.e. that dimension is unconstrained.
  auto parseDim = [&]() -> mlir::ParseResult {
    mlir::FlatSymbolRefAttr index;
    if (parser.parseKeyword("dim") || parser.parseAttribute(index))
      return mlir::failure();
    mlir::Attribute lo, hi;
    if (succeeded(parser.parseOptionalKeyword("range")) &&
        parseRangeBounds(parser, lo, hi))
      return mlir::failure();
    indexTypes.push_back(index);
    lowerBounds.push_back(lo);
    upperBounds.push_back(hi);
    return mlir::success();
  };

  // `, dim ..., dim ...>`
  if (parser.parseComma() || parser.parseCommaSeparatedList(parseDim) ||
      parser.parseGreater())
    return {};

  return getChecked([&] { return parser.emitError(loc); }, parser.getContext(),
                    component, indexTypes, lowerBounds, upperBounds);
}

//===----------------------------------------------------------------------===//
// ArrayType
//===----------------------------------------------------------------------===//

mlir::Type ArrayType::parse(mlir::AsmParser &parser) {
  llvm::SMLoc loc = parser.getCurrentLocation();
  mlir::Type component;
  llvm::SmallVector<mlir::Type> indexTypes;
  llvm::SmallVector<int64_t> extents;

  if (parser.parseLess() || parser.parseType(component))
    return {};

  auto parseDim = [&]() -> mlir::ParseResult {
    mlir::Type index;
    if (parser.parseType(index))
      return mlir::failure();
    int64_t extent;
    if (parser.parseKeyword("x"))
      return mlir::failure();
    if (succeeded(parser.parseOptionalQuestion()))
      extent = ShapedType::kDynamic;
    else if (parser.parseInteger(extent))
      return mlir::failure();
    indexTypes.push_back(index);
    extents.push_back(extent);
    return mlir::success();
  };

  if (parser.parseLSquare() || parser.parseCommaSeparatedList(parseDim) ||
      parser.parseRSquare() || parser.parseGreater())
    return {};

  return getChecked([&] { return parser.emitError(loc); }, parser.getContext(),
                    component, indexTypes, extents);
}

void ArrayType::print(mlir::AsmPrinter &p) const {
  p << "<" << getComponentType() << "[";
  llvm::interleaveComma(llvm::zip(getIndexTypes(), getExtents()), p,
                        [&](auto pair) {
                          auto [index, extent] = pair;
                          p << index << " x ";
                          if (mlir::ShapedType::isDynamic(extent))
                            p << '?';
                          else
                            p << extent;
                        });
  p << "]>";
}

llvm::LogicalResult
ArrayType::verify(function_ref<InFlightDiagnostic()> emitError,
                  Type componentType, ArrayRef<Type> indexTypes,
                  ArrayRef<int64_t> extents) {
  // Unreachable from text but guards `get()`.
  if (indexTypes.size() != extents.size())
    return emitError()
           << "array_type: indexTypes and extents must have equal length";

  for (int64_t e : extents)
    if (e < 0 && !mlir::ShapedType::isDynamic(e))
      return emitError()
             << "array_type: extent must be non-negative or dynamic";

  for (mlir::Type t : indexTypes)
    if (!mlir::isa<mlir::IntegerType>(t))
      return emitError() << "array_type: index type must be an integer";

  return mlir::success();
}

//===----------------------------------------------------------------------===//
// TableGen'd op method definitions
//===----------------------------------------------------------------------===//

#define GET_OP_CLASSES
#include "ada/Ops.cpp.inc"
