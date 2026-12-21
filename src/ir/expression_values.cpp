#include "ir.h"
#include "ir/ast_analysis.h"
#include "ir/common.h"
#include "llvm_compat.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <llvm/Config/llvm-config.h>

using mlang::ir_detail::ast_analysis::contains_update_expression;
using mlang::ir_detail::common::Helpers;

namespace
{
bool isNarrowIntegerKind(TypeNode::TypeKind kind)
{
    return kind == TypeNode::TYPE_BIT || kind == TypeNode::TYPE_INT ||
           kind == TypeNode::TYPE_I8 || kind == TypeNode::TYPE_I16 ||
           kind == TypeNode::TYPE_I32 || kind == TypeNode::TYPE_I64 ||
           kind == TypeNode::TYPE_U8 || kind == TypeNode::TYPE_U16 ||
           kind == TypeNode::TYPE_U32 || kind == TypeNode::TYPE_U64;
}

std::string narrowTypeName(TypeNode::TypeKind kind)
{
    switch(kind)
    {
    case TypeNode::TYPE_BIT:
        return "bit";
    case TypeNode::TYPE_INT:
    case TypeNode::TYPE_I32:
        return "i32";
    case TypeNode::TYPE_I8:
        return "i8";
    case TypeNode::TYPE_I16:
        return "i16";
    case TypeNode::TYPE_I64:
        return "i64";
    case TypeNode::TYPE_U8:
        return "u8";
    case TypeNode::TYPE_U16:
        return "u16";
    case TypeNode::TYPE_U32:
        return "u32";
    case TypeNode::TYPE_U64:
        return "u64";
    default:
        return "non-integer";
    }
}

bool constantFitsIntegerCast(
    const llvm::ConstantInt* value,
    bool sourceUnsigned,
    unsigned targetBits,
    bool targetUnsigned)
{
    const llvm::APInt& raw = value->getValue();
    if(targetUnsigned)
    {
        if(!sourceUnsigned && raw.isNegative())
            return false;
        if(targetBits >= 64)
            return true;
        return raw.getLimitedValue() <= ((uint64_t{1} << targetBits) - 1);
    }

    const uint64_t targetMax =
        targetBits >= 64
            ? static_cast<uint64_t>(std::numeric_limits<int64_t>::max())
            : ((uint64_t{1} << (targetBits - 1)) - 1);
    if(sourceUnsigned)
        return raw.getLimitedValue() <= targetMax;

    const int64_t signedValue = raw.getSExtValue();
    const int64_t targetMin = targetBits >= 64
                                  ? std::numeric_limits<int64_t>::min()
                                  : -(int64_t{1} << (targetBits - 1));
    return signedValue >= targetMin &&
           signedValue <= static_cast<int64_t>(targetMax);
}
} // namespace

void CodeGenerator::emitNarrowCastRuntimeCheck(
    CastExpressionNode* node,
    llvm::Value* valid)
{
    llvm::Function* function = builder.GetInsertBlock()->getParent();
    if(!function)
    {
        reportError(
            node->line,
            "narrow_cast runtime check requires a function body");
        return;
    }

    llvm::BasicBlock* okBB =
        llvm::BasicBlock::Create(context, "narrow.ok", function);
    llvm::BasicBlock* failBB =
        llvm::BasicBlock::Create(context, "narrow.fail", function);
    builder.CreateCondBr(valid, okBB, failBB);

    builder.SetInsertPoint(failBB);
    initializeFormatFunctions();
#if LLVM_VERSION_MAJOR >= 21
    llvm::Value* formatStr = builder.CreateGlobalString(
        "narrow_cast panic at %s:%d: value cannot be represented as %s\n",
        "narrow.panic.format");
    llvm::Value* fileStr =
        builder.CreateGlobalString(diagnosticFileName(), "narrow.panic.file");
    llvm::Value* typeStr = builder.CreateGlobalString(
        narrowTypeName(node->targetType),
        "narrow.panic.type");
#else
    llvm::Value* formatStr = builder.CreateGlobalStringPtr(
        "narrow_cast panic at %s:%d: value cannot be represented as %s\n",
        "narrow.panic.format");
    llvm::Value* fileStr =
        builder
            .CreateGlobalStringPtr(diagnosticFileName(), "narrow.panic.file");
    llvm::Value* typeStr = builder.CreateGlobalStringPtr(
        narrowTypeName(node->targetType),
        "narrow.panic.type");
#endif
#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* opaquePtrType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* opaquePtrType =
        llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
    llvm::Value* stderrVal =
        builder.CreateLoad(opaquePtrType, stderrPtr, "stderr");
    builder.CreateCall(
        fprintfFunc,
        {stderrVal,
         formatStr,
         fileStr,
         llvm::ConstantInt::get(llvm::Type::getInt32Ty(context), node->line),
         typeStr});
    builder.CreateCall(abortFunc, {});
    builder.CreateUnreachable();
    builder.SetInsertPoint(okBB);
}

llvm::Value* CodeGenerator::integerToFloatingPoint(
    llvm::Value* value,
    llvm::Type* targetType,
    ExpressionNode* source,
    int line,
    const char* name)
{
    TypeNode* sourceType = inferExpressionTypeNode(source, line);
    if(value->getType()->isIntegerTy(1) ||
       (sourceType && isUnsignedType(sourceType->kind)))
        return builder.CreateUIToFP(value, targetType, name);
    return builder.CreateSIToFP(value, targetType, name);
}

llvm::Value* CodeGenerator::generateCastExpression(CastExpressionNode* node)
{
    llvm::Value* value = generateExpression(node->expression);
    if(!value)
        return nullptr;

    TypeNode* sourceTypeNode =
        inferExpressionTypeNode(node->expression, node->line);

    if(node->checkedNarrow && (!value->getType()->isIntegerTy() ||
                               !isNarrowIntegerKind(node->targetType)))
    {
        reportError(
            node->line,
            "narrow_cast requires integer source and target types");
        return nullptr;
    }

    if(node->targetType == TypeNode::TYPE_BIT)
    {
        llvm::Type* bitType = llvm::Type::getInt1Ty(context);
        if(value->getType()->isIntegerTy(1))
            return value;

        if(!value->getType()->isIntegerTy())
        {
            reportError(
                node->line,
                "bit cast expects an integer or bool value");
            return nullptr;
        }

        if(auto* ci = llvm::dyn_cast<llvm::ConstantInt>(value))
        {
            const uint64_t raw = ci->getZExtValue();
            if(raw > 1u)
            {
                reportError(
                    node->line,
                    node->checkedNarrow
                        ? "narrow_cast constant value cannot be represented "
                          "as bit"
                        : "bit cast expects integer value 0 or 1");
                return nullptr;
            }
        }

        if(node->checkedNarrow && checkedNarrowCasts &&
           !llvm::isa<llvm::ConstantInt>(value))
        {
            llvm::Value* valid = builder.CreateICmpULE(
                value,
                llvm::ConstantInt::get(value->getType(), 1),
                "narrow.bit.valid");
            emitNarrowCastRuntimeCheck(node, valid);
        }

        return builder.CreateICmpNE(
            value,
            llvm::ConstantInt::get(value->getType(), 0),
            "bitcast");
    }

    llvm::Type* targetType = getLLVMType(node->targetType);
    llvm::Type* sourceType = value->getType();

    if(sourceType == targetType && !node->checkedNarrow)
        return value;

    if(sourceType->isIntegerTy() && targetType->isIntegerTy())
    {
        bool sourceUnsigned =
            sourceType->isIntegerTy(1) ||
            (sourceTypeNode && isUnsignedType(sourceTypeNode->kind));
        const bool targetUnsigned =
            targetType->isIntegerTy(1) || isUnsignedType(node->targetType);

        if(node->checkedNarrow)
        {
            if(auto* constant = llvm::dyn_cast<llvm::ConstantInt>(value))
            {
                if(!constantFitsIntegerCast(
                       constant,
                       sourceUnsigned,
                       targetType->getIntegerBitWidth(),
                       targetUnsigned))
                {
                    reportError(
                        node->line,
                        "narrow_cast constant value cannot be "
                        "represented as " +
                            narrowTypeName(node->targetType));
                    return nullptr;
                }
            }
        }

        llvm::Value* castValue = builder.CreateIntCast(
            value,
            targetType,
            !sourceUnsigned,
            sourceUnsigned ? "narrow.zextcast" : "narrow.sextcast");

        if(!node->checkedNarrow || !checkedNarrowCasts ||
           llvm::isa<llvm::ConstantInt>(value))
            return castValue;

        llvm::Value* restored = builder.CreateIntCast(
            castValue,
            sourceType,
            !targetUnsigned,
            "narrow.roundtrip");
        llvm::Value* valid =
            builder.CreateICmpEQ(value, restored, "narrow.roundtrip.ok");
        if(!sourceUnsigned && targetUnsigned)
        {
            llvm::Value* nonNegative = builder.CreateICmpSGE(
                value,
                llvm::ConstantInt::get(sourceType, 0),
                "narrow.source.nonnegative");
            valid = builder.CreateAnd(valid, nonNegative, "narrow.valid");
        }
        else if(sourceUnsigned && !targetUnsigned)
        {
            llvm::Value* nonNegative = builder.CreateICmpSGE(
                castValue,
                llvm::ConstantInt::get(targetType, 0),
                "narrow.target.nonnegative");
            valid = builder.CreateAnd(valid, nonNegative, "narrow.valid");
        }

        emitNarrowCastRuntimeCheck(node, valid);
        return castValue;
    }

    // Integer to float/double
    if(sourceType->isIntegerTy())
    {
        if(targetType->isFloatTy() || targetType->isDoubleTy())
        {
            return integerToFloatingPoint(
                value,
                targetType,
                node->expression,
                node->line,
                "casttmp");
        }
    }

    // Float/double to integer
    if(sourceType->isFloatingPointTy())
    {
        if(targetType->isIntegerTy())
        {
            return isUnsignedType(node->targetType)
                       ? builder.CreateFPToUI(value, targetType, "casttmp")
                       : builder.CreateFPToSI(value, targetType, "casttmp");
        }
        // Float to double or double to float
        if(targetType->isFloatingPointTy())
        {
            return builder.CreateFPCast(value, targetType, "casttmp");
        }
    }

    return value;
}

static bool isNumericTypeKind(TypeNode::TypeKind kind)
{
    switch(kind)
    {
    case TypeNode::TYPE_INT:
    case TypeNode::TYPE_FLOAT:
    case TypeNode::TYPE_DOUBLE:
    case TypeNode::TYPE_I8:
    case TypeNode::TYPE_I16:
    case TypeNode::TYPE_I32:
    case TypeNode::TYPE_I64:
    case TypeNode::TYPE_U8:
    case TypeNode::TYPE_U16:
    case TypeNode::TYPE_U32:
    case TypeNode::TYPE_U64:
        return true;
    default:
        return false;
    }
}

FunctionTypeNode* CodeGenerator::inferFunctionItemType(
    IdentifierNode* identifier)
{
    if(!identifier || namedValues.count(identifier->name) ||
       globalNamedValues.count(identifier->name))
        return nullptr;
    auto overloads = functionOverloads.find(identifier->name);
    if(overloads == functionOverloads.end())
        return nullptr;

    FunctionDefNode* match = nullptr;
    for(const auto& overload : overloads->second)
    {
        if(!isOverloadVisible(overload) || !overload.node)
            continue;
        if(!overload.node->parameters || overload.node->parameters->isVarArg ||
           !overload.node->typeParams.empty())
        {
            reportError(
                identifier->line,
                "cannot infer callable type for generic or variadic "
                "function item '" +
                    identifier->name +
                    "'; add an explicit fn(...) -> ... annotation");
            return nullptr;
        }
        if(match)
        {
            reportError(
                identifier->line,
                "function item '" + identifier->name +
                    "' is overloaded; add an explicit fn(...) -> ... "
                    "annotation");
            return nullptr;
        }
        match = overload.node;
    }
    if(!match)
    {
        reportError(
            identifier->line,
            "no visible non-generic function item named '" + identifier->name +
                "'");
        return nullptr;
    }

    auto* parameters = new TypeListNode();
    for(auto* parameter : match->parameters->parameters)
        parameters->addType(cloneTypeNode(parameter->type));
    return new FunctionTypeNode(parameters, cloneTypeNode(match->returnType));
}

llvm::Value* CodeGenerator::generateFunctionItemValue(
    IdentifierNode* identifier,
    FunctionTypeNode* callableType)
{
    if(!identifier || !callableType)
        return nullptr;
    auto overloads = functionOverloads.find(identifier->name);
    if(overloads == functionOverloads.end())
        return nullptr;

    std::vector<FunctionOverloadInfo*> matches;
    for(auto& overload : overloads->second)
    {
        if(!isOverloadVisible(overload) || !overload.node ||
           !overload.function || !overload.node->parameters ||
           overload.node->parameters->isVarArg ||
           !overload.node->typeParams.empty() ||
           overload.node->parameters->parameters.size() !=
               (callableType->parameterTypes
                    ? callableType->parameterTypes->types.size()
                    : 0))
            continue;
        auto* candidateParams = new TypeListNode();
        for(auto* parameter : overload.node->parameters->parameters)
            candidateParams->addType(cloneTypeNode(parameter->type));
        auto* candidateType = new FunctionTypeNode(
            candidateParams,
            cloneTypeNode(overload.node->returnType));
        if(typeMangle(candidateType) == typeMangle(callableType))
            matches.push_back(&overload);
    }

    if(matches.size() == 1)
    {
        if(matches.front()->node->isCeval)
        {
            reportError(
                identifier->line,
                "ceval function '" + identifier->name +
                    "' cannot be used as a runtime function value");
            return nullptr;
        }
        llvm::Function* target = matches.front()->function;
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* erasedPointerType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* erasedPointerType =
            llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
        std::vector<llvm::Type*> thunkParams = {erasedPointerType};
        for(auto& parameter : target->args())
            thunkParams.push_back(parameter.getType());
        llvm::FunctionType* thunkType = llvm::FunctionType::get(
            target->getReturnType(),
            thunkParams,
            false);
        static size_t functionItemThunkId = 0;
        llvm::Function* thunk = llvm::Function::Create(
            thunkType,
            llvm::Function::PrivateLinkage,
            "__mlang_function_item_" + std::to_string(functionItemThunkId++),
            module.get());
        llvm::BasicBlock* entry =
            llvm::BasicBlock::Create(context, "entry", thunk);
        auto savedIP = builder.saveIP();
        builder.SetInsertPoint(entry);
        std::vector<llvm::Value*> targetArgs;
        auto thunkArg = thunk->arg_begin();
        ++thunkArg; // The closure environment is unused.
        for(; thunkArg != thunk->arg_end(); ++thunkArg)
            targetArgs.push_back(&*thunkArg);
        llvm::CallInst* call = builder.CreateCall(target, targetArgs);
        if(target->getReturnType()->isVoidTy())
            builder.CreateRetVoid();
        else
            builder.CreateRet(call);
        builder.restoreIP(savedIP);

        llvm::Type* valueType = getLLVMTypeFromNode(callableType);
        auto* closureStruct =
            llvm::dyn_cast_or_null<llvm::StructType>(valueType);
        if(!closureStruct || closureStruct->getNumElements() != 2)
        {
            reportError(
                identifier->line,
                "unsupported callable representation for function "
                "item '" +
                    identifier->name + "'");
            return nullptr;
        }
        llvm::Value* value = llvm::UndefValue::get(closureStruct);
        value = builder.CreateInsertValue(
            value,
            builder.CreatePointerCast(thunk, erasedPointerType),
            0,
            "function.item.code");
        value = builder.CreateInsertValue(
            value,
            llvm::ConstantPointerNull::get(
                llvm::cast<llvm::PointerType>(erasedPointerType)),
            1,
            "function.item.environment");
        return value;
    }
    if(matches.size() > 1)
        reportError(
            identifier->line,
            "ambiguous function item '" + identifier->name +
                "' for callable signature");
    else
        reportError(
            identifier->line,
            "function item '" + identifier->name +
                "' does not match the expected callable signature");
    return nullptr;
}

std::string CodeGenerator::resolveFunctionItemTarget(
    IdentifierNode* identifier,
    FunctionTypeNode* callableType)
{
    if(!identifier || !callableType ||
       namedValues.count(identifier->name) != 0 ||
       globalNamedValues.count(identifier->name) != 0)
        return {};
    auto overloads = functionOverloads.find(identifier->name);
    if(overloads == functionOverloads.end())
        return {};

    const std::string expected = typeMangle(callableType);
    const FunctionOverloadInfo* match = nullptr;
    for(const auto& overload : overloads->second)
    {
        if(!isOverloadVisible(overload) || !overload.node ||
           !overload.node->parameters || overload.isVarArg ||
           !overload.node->typeParams.empty() ||
           overload.node->parameters->parameters.size() !=
               (callableType->parameterTypes
                    ? callableType->parameterTypes->types.size()
                    : 0))
            continue;
        auto* parameters = new TypeListNode();
        for(auto* parameter : overload.node->parameters->parameters)
            parameters->addType(cloneTypeNode(parameter->type));
        auto* candidate = new FunctionTypeNode(
            parameters,
            cloneTypeNode(overload.node->returnType));
        if(typeMangle(candidate) != expected)
            continue;
        if(match)
            return {};
        match = &overload;
    }
    return match ? match->node->name : std::string{};
}

std::set<std::string> CodeGenerator::getFunctionItemTargetsForName(
    const std::string& name) const
{
    auto known = functionItemVariables.find(name);
    if(known != functionItemVariables.end())
        return known->second.empty()
                   ? std::set<std::string>{"<unknown-callable>"}
                   : known->second;
    return {name};
}

// A list literal (or array fill) passed for a parameter declared as a list of
// a numeric type takes that element type, as it does when a `let` declares
// one. Otherwise its integer literals default to i64 while the callee reads
// its declared width: `f([6, 7, 8])` with `fn f(v: list<i32>)` read 0 as the
// second element. A list value carries no element type, so nothing else
// would catch the mismatch. Other arguments generate as usual.
llvm::Value* CodeGenerator::generateArgumentValue(
    ExpressionNode* arg,
    TypeNode* declaredType)
{
    if(auto* callableType = dynamic_cast<FunctionTypeNode*>(declaredType))
    {
        if(auto* identifier = dynamic_cast<IdentifierNode*>(arg))
        {
            if(functionOverloads.count(identifier->name) &&
               !namedValues.count(identifier->name) &&
               !globalNamedValues.count(identifier->name))
                return generateFunctionItemValue(identifier, callableType);
        }
    }

    if(auto* fixed = dynamic_cast<FixedArrayTypeNode*>(declaredType))
        return generateFixedArrayValue(arg, fixed, arg->line);
    auto* listType = dynamic_cast<GenericListTypeNode*>(declaredType);
    if(listType && listType->elementType &&
       isNumericTypeKind(listType->elementType->kind))
    {
        if(llvm::Type* elemType = getLLVMTypeFromNode(listType->elementType))
        {
            if(auto* listLit = dynamic_cast<ListLiteralNode*>(arg))
                return generateListLiteral(
                    listLit,
                    elemType,
                    listType->elementType);
            if(auto* arrFill = dynamic_cast<ArrayFillNode*>(arg))
                return generateArrayFill(arrFill, elemType);
        }
    }
    return generateExpression(arg, declaredType);
}

// The declared type of argument `index` when every overload that takes
// `argCount` arguments declares the same type there; nullptr otherwise, so an
// ambiguous call keeps generating its arguments untyped.
TypeNode* CodeGenerator::overloadParameterType(
    const std::vector<FunctionOverloadInfo>& overloads,
    size_t argCount,
    size_t index) const
{
    const bool hasConcreteSpecialization = std::any_of(
        overloads.begin(),
        overloads.end(),
        [](const auto& info)
        { return info.node && !info.node->concreteTypeBindings.empty(); });
    TypeNode* found = nullptr;
    std::string foundKey;
    for(const auto& info : overloads)
    {
        if(!info.node || !info.node->parameters ||
           (hasConcreteSpecialization &&
            info.node->concreteTypeBindings.empty()) ||
           info.node->parameters->isVarArg ||
           info.node->parameters->parameters.size() != argCount)
            continue;
        ParameterNode* param = info.node->parameters->parameters[index];
        if(!param || !param->type)
            return nullptr;
        std::string key = typeMangle(param->type);
        if(found && key != foundKey)
            return nullptr;
        found = param->type;
        foundKey = key;
    }
    return found;
}

llvm::Value* CodeGenerator::generateListLiteral(
    ListLiteralNode* node,
    llvm::Type* declaredElemType,
    TypeNode* declaredElemTypeNode)
{
    initializeStdlibFunctions();

    // List structure: { i64 size, ptr data }
    llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* ptrType =
        llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif

    if(!node->elements || node->elements->elements.empty())
    {
        // Empty list: return {0, null}
        std::vector<llvm::Type*> listStructTypes = {i64Type, ptrType};
        llvm::StructType* listStructType =
            llvm::StructType::get(context, listStructTypes);

        llvm::Value* listStruct = llvm::UndefValue::get(listStructType);
        listStruct = builder.CreateInsertValue(
            listStruct,
            llvm::ConstantInt::get(i64Type, 0),
            0);
        listStruct = builder.CreateInsertValue(
            listStruct,
            llvm::ConstantPointerNull::get(
                llvm::cast<llvm::PointerType>(ptrType)),
            1);
        return listStruct;
    }

    // Generate all elements
    std::vector<llvm::Value*> elementValues;
    // Preferred element type: use declared type if provided, else infer from
    // first
    llvm::Type* elementType = declaredElemType;

    for(auto* elem : node->elements->elements)
    {
        llvm::Value* val = nullptr;
        if(auto* nested = dynamic_cast<ListLiteralNode*>(elem))
        {
            if(auto* nestedType =
                   dynamic_cast<GenericListTypeNode*>(declaredElemTypeNode))
            {
                val = generateListLiteral(
                    nested,
                    getLLVMTypeFromNode(nestedType->elementType),
                    nestedType->elementType);
            }
        }
        if(!val)
            val = generateExpression(elem);
        if(!val)
            return nullptr;
        if(!elementType)
        {
            elementType = val->getType();
        }
        // Coerce element to match the target element type (e.g., truncate i64 →
        // i32)
        if(val->getType() != elementType)
        {
            auto* declaredTuple =
                dynamic_cast<TupleTypeNode*>(declaredElemTypeNode);
            auto* sourceTuple =
                llvm::dyn_cast<llvm::StructType>(val->getType());
            auto* targetTuple = llvm::dyn_cast<llvm::StructType>(elementType);
            if(declaredTuple && sourceTuple && targetTuple &&
               sourceTuple->getNumElements() == targetTuple->getNumElements() &&
               declaredTuple->elementTypes &&
               declaredTuple->elementTypes->types.size() ==
                   targetTuple->getNumElements())
            {
                llvm::Value* convertedTuple =
                    llvm::UndefValue::get(targetTuple);
                for(unsigned field = 0; field < targetTuple->getNumElements();
                    ++field)
                {
                    llvm::Value* fieldValue = builder.CreateExtractValue(
                        val,
                        {field},
                        "list.tuple.field");
                    llvm::Type* targetFieldType =
                        targetTuple->getElementType(field);
                    if(fieldValue->getType() != targetFieldType)
                    {
                        llvm::Type* sourceFieldType = fieldValue->getType();
                        if(sourceFieldType->isIntegerTy() &&
                           targetFieldType->isIntegerTy())
                        {
                            unsigned sourceBits =
                                sourceFieldType->getIntegerBitWidth();
                            unsigned targetBits =
                                targetFieldType->getIntegerBitWidth();
                            if(sourceBits > targetBits)
                                fieldValue = builder.CreateTrunc(
                                    fieldValue,
                                    targetFieldType,
                                    "list.tuple.trunc");
                            else
                                fieldValue = builder.CreateSExt(
                                    fieldValue,
                                    targetFieldType,
                                    "list.tuple.ext");
                        }
                        else if(
                            sourceFieldType->isFloatingPointTy() &&
                            targetFieldType->isFloatingPointTy())
                            fieldValue = builder.CreateFPCast(
                                fieldValue,
                                targetFieldType,
                                "list.tuple.fpcast");
                        else if(
                            sourceFieldType->isIntegerTy() &&
                            targetFieldType->isFloatingPointTy())
                            fieldValue = builder.CreateSIToFP(
                                fieldValue,
                                targetFieldType,
                                "list.tuple.sitofp");
                        else if(
                            sourceFieldType->isFloatingPointTy() &&
                            targetFieldType->isIntegerTy())
                            fieldValue = builder.CreateFPToSI(
                                fieldValue,
                                targetFieldType,
                                "list.tuple.fptosi");
                        else
                        {
                            reportError(
                                node->line,
                                "list tuple element field type does "
                                "not match its declared type");
                            return nullptr;
                        }
                    }
                    convertedTuple = builder.CreateInsertValue(
                        convertedTuple,
                        fieldValue,
                        {field},
                        "list.tuple.converted");
                }
                val = convertedTuple;
            }
            else if(val->getType()->isIntegerTy() && elementType->isIntegerTy())
            {
                unsigned valBits = val->getType()->getIntegerBitWidth();
                unsigned tgtBits = elementType->getIntegerBitWidth();
                if(valBits > tgtBits)
                    val = builder.CreateTrunc(val, elementType, "elem.trunc");
                else
                    val = builder.CreateSExt(val, elementType, "elem.ext");
            }
            else if(
                val->getType()->isFloatingPointTy() &&
                elementType->isFloatingPointTy())
                val = builder.CreateFPCast(val, elementType, "elem.fpcast");
        }
        elementValues.push_back(val);
    }

    int64_t listSize = static_cast<int64_t>(elementValues.size());

    // Allocate heap storage for elements. List/array mutation grows this
    // buffer with realloc, so stack-backed alloca storage would be invalid.
    llvm::Value* arraySizeVal = llvm::ConstantInt::get(i64Type, listSize);
    uint64_t elemSizeU = module->getDataLayout().getTypeAllocSize(elementType);
    llvm::Value* elemSize = llvm::ConstantInt::get(i64Type, elemSizeU);
    llvm::Value* byteSize =
        builder.CreateMul(arraySizeVal, elemSize, "list.bytes");
    llvm::Value* dataAlloc =
        builder.CreateCall(mallocFunc, {byteSize}, "listdata");

    // Store each element
    for(size_t i = 0; i < elementValues.size(); ++i)
    {
        llvm::Value* idx = llvm::ConstantInt::get(i64Type, i);
        llvm::Value* elemPtr =
            builder.CreateGEP(elementType, dataAlloc, idx, "elemptr");
        builder.CreateStore(elementValues[i], elemPtr);
    }

    // Create list struct
    std::vector<llvm::Type*> listStructTypes = {i64Type, ptrType};
    llvm::StructType* listStructType =
        llvm::StructType::get(context, listStructTypes);

    llvm::Value* listStruct = llvm::UndefValue::get(listStructType);
    listStruct = builder.CreateInsertValue(
        listStruct,
        llvm::ConstantInt::get(i64Type, listSize),
        0);
    listStruct = builder.CreateInsertValue(listStruct, dataAlloc, 1);

    return listStruct;
}

llvm::Value* CodeGenerator::generateArrayFill(
    ArrayFillNode* node,
    llvm::Type* declaredElemType)
{
    initializeStdlibFunctions();

    // [val; N] — a list of N copies of val
    llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* ptrType =
        llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif

    llvm::Value* fillVal = generateExpression(node->value);
    llvm::Value* countVal = generateExpression(node->count);
    if(!fillVal || !countVal)
        return nullptr;

    // Coerce fill value to the declared element type (e.g., i64 literal → i32)
    llvm::Type* elemType =
        declaredElemType ? declaredElemType : fillVal->getType();
    if(fillVal->getType() != elemType)
    {
        if(fillVal->getType()->isIntegerTy() && elemType->isIntegerTy())
        {
            unsigned srcBits = fillVal->getType()->getIntegerBitWidth();
            unsigned dstBits = elemType->getIntegerBitWidth();
            if(srcBits > dstBits)
                fillVal = builder.CreateTrunc(fillVal, elemType, "fill.trunc");
            else
                fillVal = builder.CreateSExt(fillVal, elemType, "fill.ext");
        }
    }

    // Extend count to i64
    if(countVal->getType() != i64Type)
        countVal = builder.CreateSExt(countVal, i64Type, "fill.count");

    // Allocate heap storage for count elements. Filled lists/arrays can escape
    // or later grow with realloc, so stack-backed storage would be invalid.
    uint64_t elemSizeU = module->getDataLayout().getTypeAllocSize(elemType);
    llvm::Value* elemSize = llvm::ConstantInt::get(i64Type, elemSizeU);
    llvm::Value* byteSize = builder.CreateMul(countVal, elemSize, "fill.bytes");
    llvm::Value* dataAlloc =
        builder.CreateCall(mallocFunc, {byteSize}, "filldata");

    // Loop to store the fill value at each index
    llvm::Function* function = builder.GetInsertBlock()->getParent();
    llvm::AllocaInst* idxAlloca = builder.CreateAlloca(i64Type, nullptr, "fi");
    builder.CreateStore(llvm::ConstantInt::get(i64Type, 0), idxAlloca);

    llvm::BasicBlock* condBB =
        llvm::BasicBlock::Create(context, "fill.cond", function);
    llvm::BasicBlock* bodyBB =
        llvm::BasicBlock::Create(context, "fill.body", function);
    llvm::BasicBlock* endBB =
        llvm::BasicBlock::Create(context, "fill.end", function);

    builder.CreateBr(condBB);

    builder.SetInsertPoint(condBB);
    llvm::Value* idx = builder.CreateLoad(i64Type, idxAlloca, "fi");
    llvm::Value* cmp = builder.CreateICmpSLT(idx, countVal, "fill.cond");
    builder.CreateCondBr(cmp, bodyBB, endBB);

    builder.SetInsertPoint(bodyBB);
    llvm::Value* elemPtr =
        builder.CreateGEP(elemType, dataAlloc, idx, "fill.ptr");
    builder.CreateStore(fillVal, elemPtr);
    llvm::Value* nextIdx =
        builder.CreateAdd(idx, llvm::ConstantInt::get(i64Type, 1), "fi.next");
    builder.CreateStore(nextIdx, idxAlloca);
    builder.CreateBr(condBB);

    builder.SetInsertPoint(endBB);

    // Build list struct { size, data }
    std::vector<llvm::Type*> listStructTypes = {i64Type, ptrType};
    llvm::StructType* listStructType =
        llvm::StructType::get(context, listStructTypes);

    llvm::Value* listStruct = llvm::UndefValue::get(listStructType);
    listStruct = builder.CreateInsertValue(listStruct, countVal, 0);
    listStruct = builder.CreateInsertValue(listStruct, dataAlloc, 1);
    return listStruct;
}

llvm::Value* CodeGenerator::generateMapLiteral(
    MapLiteralNode* node,
    llvm::Type* declaredKeyType,
    llvm::Type* declaredValueType)
{
    initializeStdlibFunctions();

    // Map structure: { i64 size, ptr keys, ptr values }
    llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* ptrType =
        llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif

    std::vector<llvm::Type*> mapStructTypes = {i64Type, ptrType, ptrType};
    llvm::StructType* mapStructType =
        llvm::StructType::get(context, mapStructTypes);

    if(!node->entries || node->entries->entries.empty())
    {
        // Empty map
        llvm::Value* mapStruct = llvm::UndefValue::get(mapStructType);
        mapStruct = builder.CreateInsertValue(
            mapStruct,
            llvm::ConstantInt::get(i64Type, 0),
            0);
        mapStruct = builder.CreateInsertValue(
            mapStruct,
            llvm::ConstantPointerNull::get(
                llvm::cast<llvm::PointerType>(ptrType)),
            1);
        mapStruct = builder.CreateInsertValue(
            mapStruct,
            llvm::ConstantPointerNull::get(
                llvm::cast<llvm::PointerType>(ptrType)),
            2);
        return mapStruct;
    }

    // Generate all key-value pairs
    std::vector<llvm::Value*> keyValues;
    std::vector<llvm::Value*> valueValues;
    llvm::Type* keyType = declaredKeyType;
    llvm::Type* valueType = declaredValueType;

    auto coerceMapLiteralValue = [&](llvm::Value* value,
                                     llvm::Type* targetType,
                                     const char* label) -> llvm::Value*
    {
        if(!value || !targetType || value->getType() == targetType)
            return value;
        llvm::Type* actualType = value->getType();
        if(actualType->isIntegerTy() && targetType->isIntegerTy())
        {
            unsigned actualBits = actualType->getIntegerBitWidth();
            unsigned targetBits = targetType->getIntegerBitWidth();
            if(actualBits > targetBits)
                return builder.CreateTrunc(
                    value,
                    targetType,
                    std::string(label) + ".trunc");
            if(actualBits < targetBits)
                return builder
                    .CreateSExt(value, targetType, std::string(label) + ".ext");
            return value;
        }
        if(actualType->isFloatingPointTy() && targetType->isFloatingPointTy())
            return builder.CreateFPCast(
                value,
                targetType,
                std::string(label) + ".fpcast");
        if(actualType->isIntegerTy() && targetType->isFloatingPointTy())
            return builder.CreateSIToFP(
                value,
                targetType,
                std::string(label) + ".sitofp");
        if(actualType->isFloatingPointTy() && targetType->isIntegerTy())
            return builder.CreateFPToSI(
                value,
                targetType,
                std::string(label) + ".fptosi");

        reportError(
            node->line,
            std::string("map literal ") + label +
                " type does not match declared map type");
        return nullptr;
    };

    for(auto* entry : node->entries->entries)
    {
        llvm::Value* keyVal = generateExpression(entry->key);
        llvm::Value* valVal = generateExpression(entry->value);
        if(!keyVal || !valVal)
            return nullptr;

        if(!keyType)
        {
            keyType = keyVal->getType();
            valueType = valVal->getType();
        }
        keyVal = coerceMapLiteralValue(keyVal, keyType, "key");
        valVal = coerceMapLiteralValue(valVal, valueType, "value");
        if(!keyVal || !valVal)
            return nullptr;

        keyValues.push_back(keyVal);
        valueValues.push_back(valVal);
    }

    int64_t mapSize = static_cast<int64_t>(keyValues.size());

    // Allocate heap storage for keys and values. Map values can escape the
    // current stack frame, so stack-backed alloca arrays would dangle.
    llvm::Value* sizeVal = llvm::ConstantInt::get(i64Type, mapSize);
    uint64_t keySizeU = module->getDataLayout().getTypeAllocSize(keyType);
    uint64_t valueSizeU = module->getDataLayout().getTypeAllocSize(valueType);
    llvm::Value* keyBytes = builder.CreateMul(
        sizeVal,
        llvm::ConstantInt::get(i64Type, keySizeU),
        "map.key.bytes");
    llvm::Value* valueBytes = builder.CreateMul(
        sizeVal,
        llvm::ConstantInt::get(i64Type, valueSizeU),
        "map.value.bytes");
    llvm::Value* keysAlloc =
        builder.CreateCall(mallocFunc, {keyBytes}, "mapkeys");
    llvm::Value* valsAlloc =
        builder.CreateCall(mallocFunc, {valueBytes}, "mapvals");

    // Store each key-value pair
    for(size_t i = 0; i < keyValues.size(); ++i)
    {
        llvm::Value* idx = llvm::ConstantInt::get(i64Type, i);
        llvm::Value* keyPtr =
            builder.CreateGEP(keyType, keysAlloc, idx, "keyptr");
        llvm::Value* valPtr =
            builder.CreateGEP(valueType, valsAlloc, idx, "valptr");
        builder.CreateStore(keyValues[i], keyPtr);
        builder.CreateStore(valueValues[i], valPtr);
    }

    // Create map struct
    llvm::Value* mapStruct = llvm::UndefValue::get(mapStructType);
    mapStruct = builder.CreateInsertValue(
        mapStruct,
        llvm::ConstantInt::get(i64Type, mapSize),
        0);
    mapStruct = builder.CreateInsertValue(mapStruct, keysAlloc, 1);
    mapStruct = builder.CreateInsertValue(mapStruct, valsAlloc, 2);

    return mapStruct;
}

llvm::Value* CodeGenerator::generateListIndexPointer(
    IndexExpressionNode* node,
    TypeNode*& elementTypeNode)
{
    if(contains_update_expression(node->index))
    {
        reportError(
            node->line,
            "index expression does not allow pre/post ++/--; update "
            "the index in a separate statement to avoid off-by-one "
            "and bounds bugs");
        return nullptr;
    }

    auto* baseId = dynamic_cast<IdentifierNode*>(node->base);
    TypeNode* baseType = getLValueType(node->base, node->line);
    if(auto* fixed = dynamic_cast<FixedArrayTypeNode*>(baseType))
    {
        elementTypeNode = fixed->elementType;
        return generateFixedArrayIndexPointer(node, fixed);
    }
    if(dynamic_cast<PointerTypeNode*>(baseType))
        return generatePointerIndexPointer(node, elementTypeNode);
    auto* listType = dynamic_cast<GenericListTypeNode*>(baseType);
    if(!listType)
    {
        reportError(node->line, "indexed assignment target must be an array");
        return nullptr;
    }

    llvm::Value* basePtr = nullptr;
    if(auto* nestedIndex = dynamic_cast<IndexExpressionNode*>(node->base))
    {
        TypeNode* nestedElementType = nullptr;
        basePtr = generateListIndexPointer(nestedIndex, nestedElementType);
    }
    else
    {
        basePtr = getLValuePointer(node->base, node->line);
    }
    if(!basePtr)
        return nullptr;

    llvm::Value* indexValue = generateExpression(node->index);
    if(!indexValue)
        return nullptr;

    auto* arrayType = dynamic_cast<ArrayTypeNode*>(baseType);
    if(arrayType)
    {
        int64_t constantIndex = 0;
        if(evaluateCompileTimeInt(node->index, constantIndex) &&
           (constantIndex < 0 || constantIndex >= arrayType->capacity))
        {
            reportError(
                node->line,
                "array index out of bounds: index=" +
                    std::to_string(constantIndex) +
                    " capacity=" + std::to_string(arrayType->capacity));
            return nullptr;
        }
    }

    elementTypeNode = listType->elementType;
    llvm::Type* elementType = getLLVMTypeFromNode(elementTypeNode);
    if(!elementType)
    {
        reportError(
            node->line,
            "cannot index array with unresolved element type '" +
                Helpers::type_name_for_error(elementTypeNode) + "'");
        return nullptr;
    }

    initializeFormatFunctions();
    llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* ptrType = llvm::PointerType::get(elementType, 0);
#endif
    llvm::StructType* listStructType =
        llvm::StructType::get(context, {i64Type, ptrType});
    llvm::Value* listStruct =
        builder.CreateLoad(listStructType, basePtr, "index.base");
    llvm::Value* listSize =
        builder.CreateExtractValue(listStruct, 0, "index.size");
    llvm::Value* dataPtr =
        builder.CreateExtractValue(listStruct, 1, "index.data");

    if(indexValue->getType() != i64Type)
        indexValue =
            builder.CreateSExtOrTrunc(indexValue, i64Type, "index.i64");

    llvm::Function* function = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock* okBlock =
        llvm::BasicBlock::Create(context, "index.assign.ok", function);
    llvm::BasicBlock* failBlock =
        llvm::BasicBlock::Create(context, "index.assign.fail", function);
    llvm::Value* nonNegative = builder.CreateICmpSGE(
        indexValue,
        llvm::ConstantInt::get(i64Type, 0),
        "index.nonnegative");
    llvm::Value* belowLength =
        builder.CreateICmpSLT(indexValue, listSize, "index.below_length");
    builder.CreateCondBr(
        builder.CreateAnd(nonNegative, belowLength),
        okBlock,
        failBlock);

    builder.SetInsertPoint(failBlock);
#if LLVM_VERSION_MAJOR >= 21
    llvm::Value* message = builder.CreateGlobalString(
        "list/span index out of bounds\n",
        "index.assign.bounds.msg");
#else
    llvm::Value* message = builder.CreateGlobalStringPtr(
        "list/span index out of bounds\n",
        "index.assign.bounds.msg");
#endif
#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* opaquePtrType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* opaquePtrType =
        llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
    llvm::Value* stderrValue =
        builder.CreateLoad(opaquePtrType, stderrPtr, "stderr");
    builder.CreateCall(fprintfFunc, {stderrValue, message});
    builder.CreateCall(abortFunc, {});
    builder.CreateUnreachable();

    builder.SetInsertPoint(okBlock);
    return builder
        .CreateGEP(elementType, dataPtr, indexValue, "index.element.ptr");
}

llvm::Value* CodeGenerator::generateIndexExpression(IndexExpressionNode* node)
{
    if(!validateBorrowRead(node, node->line))
        return nullptr;

    if(contains_update_expression(node->index))
    {
        reportError(
            node->line,
            "index expression does not allow pre/post ++/--; update "
            "the index in a separate statement to avoid off-by-one "
            "and bounds bugs");
        return nullptr;
    }

    auto* baseId = dynamic_cast<IdentifierNode*>(node->base);
    TypeNode* baseType = getLValueType(node->base, node->line);
    if(auto* fixed = dynamic_cast<FixedArrayTypeNode*>(baseType))
    {
        auto* pointer = generateFixedArrayIndexPointer(node, fixed);
        return pointer ? builder.CreateLoad(
                             getLLVMTypeFromNode(fixed->elementType),
                             pointer,
                             "fixedarray.element")
                       : nullptr;
    }
    if(dynamic_cast<PointerTypeNode*>(baseType))
    {
        TypeNode* element = nullptr;
        llvm::Value* address = generatePointerIndexPointer(node, element);
        return address ? builder.CreateLoad(
                             getLLVMTypeFromNode(element),
                             address,
                             "ptr.element")
                       : nullptr;
    }
    if(baseType && (baseType->kind == TypeNode::TYPE_STRING ||
                    baseType->kind == TypeNode::TYPE_STR8 ||
                    baseType->kind == TypeNode::TYPE_STR16))
    {
        llvm::Value* address = generateExpression(node->base);
        llvm::Value* index = generateExpression(node->index);
        if(!address || !index)
            return nullptr;
        if(!index->getType()->isIntegerTy())
        {
            reportError(node->line, "string index must be an integer");
            return nullptr;
        }
        if(!emitRuntimeNullPointerCheck(address, node->line))
            return nullptr;
        llvm::Type* integer = llvm::Type::getInt64Ty(context);
        llvm::Type* unit = baseType->kind == TypeNode::TYPE_STR16
                               ? llvm::Type::getInt16Ty(context)
                               : llvm::Type::getInt8Ty(context);
        TypeNode* indexType = inferExpressionTypeNode(node->index, node->line);
        index = builder.CreateIntCast(
            index,
            integer,
            !indexType || !isUnsignedType(indexType->kind));
        llvm::Function* function = builder.GetInsertBlock()->getParent();
        auto* start = builder.GetInsertBlock();
        auto* loop =
            llvm::BasicBlock::Create(context, "string.index.scan", function);
        auto* step =
            llvm::BasicBlock::Create(context, "string.index.step", function);
        auto* done =
            llvm::BasicBlock::Create(context, "string.index.done", function);
        auto* fail =
            llvm::BasicBlock::Create(context, "string.index.fail", function);
        builder.CreateCondBr(
            builder.CreateICmpSLT(index, llvm::ConstantInt::get(integer, 0)),
            fail,
            loop);
        builder.SetInsertPoint(loop);
        auto* cursor = builder.CreatePHI(integer, 2, "string.cursor");
        cursor->addIncoming(llvm::ConstantInt::get(integer, 0), start);
        auto* byte = builder.CreateLoad(
            unit,
            builder.CreateGEP(unit, address, cursor),
            "string.unit");
        builder.CreateCondBr(builder.CreateICmpEQ(cursor, index), done, step);
        builder.SetInsertPoint(step);
        auto* next =
            builder.CreateAdd(cursor, llvm::ConstantInt::get(integer, 1));
        cursor->addIncoming(next, step);
        builder.CreateCondBr(
            builder.CreateICmpEQ(byte, llvm::ConstantInt::get(unit, 0)),
            fail,
            loop);
        builder.SetInsertPoint(fail);
        initializeFormatFunctions();
        builder.CreateCall(abortFunc, {});
        builder.CreateUnreachable();
        builder.SetInsertPoint(done);
        return byte;
    }
    llvm::Value* baseValue = nullptr;
    llvm::Value* basePtr = nullptr;
    if(dynamic_cast<IndexExpressionNode*>(node->base))
        baseValue = generateExpression(node->base);
    else
        basePtr = getLValuePointer(node->base, node->line);
    if(!baseValue && !basePtr)
        return nullptr;

    llvm::Value* indexVal = generateExpression(node->index);
    if(!indexVal)
        return nullptr;

    auto* listType = dynamic_cast<GenericListTypeNode*>(baseType);
    if(listType)
    {
        auto* arrayType = dynamic_cast<ArrayTypeNode*>(baseType);
        std::optional<int64_t> arrayCapacity;
        std::optional<int64_t> knownArrayLength;
        if(arrayType)
            arrayCapacity = arrayType->capacity;
        if(baseId)
        {
            auto arrayCapIt = arrayCapacities.find(baseId->name);
            if(arrayCapIt != arrayCapacities.end())
                arrayCapacity = arrayCapIt->second;
            auto knownLenIt = arrayKnownLengths.find(baseId->name);
            if(knownLenIt != arrayKnownLengths.end())
                knownArrayLength = knownLenIt->second;
        }

        if(arrayCapacity)
        {
            int64_t knownIndex = 0;
            if(evaluateCompileTimeInt(node->index, knownIndex))
            {
                if(knownIndex < 0)
                {
                    reportError(
                        node->line,
                        "array index out of bounds: index=" +
                            std::to_string(knownIndex) +
                            " capacity=" + std::to_string(*arrayCapacity));
                    return nullptr;
                }
                if(knownArrayLength && knownIndex >= *knownArrayLength)
                {
                    reportError(
                        node->line,
                        "array index out of bounds: index=" +
                            std::to_string(knownIndex) +
                            " len=" + std::to_string(*knownArrayLength) +
                            " capacity=" + std::to_string(*arrayCapacity));
                    return nullptr;
                }
                if(knownIndex >= *arrayCapacity)
                {
                    reportError(
                        node->line,
                        "array index out of bounds: index=" +
                            std::to_string(knownIndex) +
                            " capacity=" + std::to_string(*arrayCapacity));
                    return nullptr;
                }
            }
        }

        initializeFormatFunctions();

        // List indexing
        TypeNode* elemTypeNode = listType->elementType;
        llvm::Type* elementType = getLLVMTypeFromNode(elemTypeNode);
        if(!elementType)
        {
            reportError(
                node->line,
                "cannot index list with unresolved element type '" +
                    Helpers::type_name_for_error(elemTypeNode) + "'");
            return nullptr;
        }

        llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* ptrType = llvm::PointerType::get(elementType, 0);
#endif

        std::vector<llvm::Type*> listStructTypes = {i64Type, ptrType};
        llvm::StructType* listStructType =
            llvm::StructType::get(context, listStructTypes);

        // Load list struct
        llvm::Value* listStruct =
            baseValue ? baseValue
                      : builder.CreateLoad(listStructType, basePtr, "list");
        llvm::Value* listSize =
            builder.CreateExtractValue(listStruct, 0, "size");
        llvm::Value* dataPtr =
            builder.CreateExtractValue(listStruct, 1, "data");

        // Ensure index is i64
        if(indexVal->getType() != i64Type)
        {
            indexVal = builder.CreateSExtOrTrunc(indexVal, i64Type, "idx64");
        }

        llvm::Function* function = builder.GetInsertBlock()->getParent();
        llvm::BasicBlock* okBB =
            llvm::BasicBlock::Create(context, "index.ok", function);
        llvm::BasicBlock* failBB =
            llvm::BasicBlock::Create(context, "index.fail", function);

        llvm::Value* nonNegative = builder.CreateICmpSGE(
            indexVal,
            llvm::ConstantInt::get(i64Type, 0),
            "index.nonneg");
        llvm::Value* withinUpper =
            builder.CreateICmpSLT(indexVal, listSize, "index.upper");
        llvm::Value* inBounds =
            builder.CreateAnd(nonNegative, withinUpper, "index.inbounds");
        builder.CreateCondBr(inBounds, okBB, failBB);

        builder.SetInsertPoint(failBB);
#if LLVM_VERSION_MAJOR >= 21
        llvm::Value* formatStr = builder.CreateGlobalString(
            "list/span index out of bounds\n",
            "index.bounds.msg");
#else
        llvm::Value* formatStr = builder.CreateGlobalStringPtr(
            "list/span index out of bounds\n",
            "index.bounds.msg");
#endif
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* opaquePtrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* opaquePtrType =
            llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
        llvm::Value* stderrVal =
            builder.CreateLoad(opaquePtrType, stderrPtr, "stderr");
        builder.CreateCall(fprintfFunc, {stderrVal, formatStr});
        builder.CreateCall(abortFunc, {});
        builder.CreateUnreachable();

        builder.SetInsertPoint(okBB);

        // Get element pointer and load
        llvm::Value* elemPtr =
            builder.CreateGEP(elementType, dataPtr, indexVal, "elemptr");
        return builder.CreateLoad(elementType, elemPtr, "elem");
    }

    // Check if it's a map
    TypeNode* mapKeyTypeNode = nullptr;
    TypeNode* mapValueTypeNode = nullptr;
    if(auto* mapType = dynamic_cast<MapTypeNode*>(baseType))
    {
        mapKeyTypeNode = mapType->keyType;
        mapValueTypeNode = mapType->valueType;
    }
    else if(baseId)
    {
        auto mapIt = mapKeyValueTypes.find(baseId->name);
        if(mapIt != mapKeyValueTypes.end())
        {
            mapKeyTypeNode = mapIt->second.first;
            mapValueTypeNode = mapIt->second.second;
        }
    }
    if(mapKeyTypeNode && mapValueTypeNode)
    {
        // Map lookup - linear search for key
        TypeNode* keyTypeNode = mapKeyTypeNode;
        TypeNode* valTypeNode = mapValueTypeNode;
        llvm::Type* keyType = getLLVMTypeFromNode(keyTypeNode);
        llvm::Type* valueType = getLLVMTypeFromNode(valTypeNode);
        if(!keyType || !valueType)
        {
            reportError(
                node->line,
                "cannot index map with unresolved key/value type '" +
                    Helpers::type_name_for_error(keyTypeNode) + "'/'" +
                    Helpers::type_name_for_error(valTypeNode) + "'");
            return nullptr;
        }
        if(indexVal->getType() != keyType)
        {
            llvm::Type* indexType = indexVal->getType();
            if(indexType->isIntegerTy() && keyType->isIntegerTy())
                indexVal =
                    builder
                        .CreateSExtOrTrunc(indexVal, keyType, "map.key.cast");
            else if(
                indexType->isFloatingPointTy() && keyType->isFloatingPointTy())
                indexVal =
                    builder.CreateFPCast(indexVal, keyType, "map.key.cast");
            else if(indexType->isIntegerTy() && keyType->isFloatingPointTy())
                indexVal =
                    builder.CreateSIToFP(indexVal, keyType, "map.key.cast");
            else if(indexType->isFloatingPointTy() && keyType->isIntegerTy())
                indexVal =
                    builder.CreateFPToSI(indexVal, keyType, "map.key.cast");
        }

        llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* ptrType = llvm::PointerType::get(keyType, 0);
#endif

        std::vector<llvm::Type*> mapStructTypes = {i64Type, ptrType, ptrType};
        llvm::StructType* mapStructType =
            llvm::StructType::get(context, mapStructTypes);

        // Load map struct
        llvm::Value* mapStruct =
            baseValue ? baseValue
                      : builder.CreateLoad(mapStructType, basePtr, "map");
        llvm::Value* mapSize = builder.CreateExtractValue(mapStruct, 0, "size");
        llvm::Value* keysPtr = builder.CreateExtractValue(mapStruct, 1, "keys");
        llvm::Value* valsPtr = builder.CreateExtractValue(mapStruct, 2, "vals");

        // Linear search loop for key
        llvm::Function* function = builder.GetInsertBlock()->getParent();

        llvm::AllocaInst* idxVar =
            builder.CreateAlloca(i64Type, nullptr, "mapidx");
        builder.CreateStore(llvm::ConstantInt::get(i64Type, 0), idxVar);

        llvm::AllocaInst* resultVar =
            builder.CreateAlloca(valueType, nullptr, "mapresult");
        // Initialize with default value
        builder.CreateStore(llvm::Constant::getNullValue(valueType), resultVar);
        llvm::Type* i1Type = llvm::Type::getInt1Ty(context);
        llvm::AllocaInst* foundVar =
            builder.CreateAlloca(i1Type, nullptr, "mapfound");
        builder.CreateStore(llvm::ConstantInt::getFalse(context), foundVar);

        llvm::BasicBlock* condBB =
            llvm::BasicBlock::Create(context, "map.cond", function);
        llvm::BasicBlock* bodyBB =
            llvm::BasicBlock::Create(context, "map.body");
        llvm::BasicBlock* incBB = llvm::BasicBlock::Create(context, "map.inc");
        llvm::BasicBlock* endBB = llvm::BasicBlock::Create(context, "map.end");

        builder.CreateBr(condBB);

        builder.SetInsertPoint(condBB);
        llvm::Value* currentIdx = builder.CreateLoad(i64Type, idxVar, "idx");
        llvm::Value* cond =
            builder.CreateICmpSLT(currentIdx, mapSize, "mapcond");
        builder.CreateCondBr(cond, bodyBB, endBB);

        bodyBB->insertInto(function);
        builder.SetInsertPoint(bodyBB);

        // Compare keys
        llvm::Value* keyPtr =
            builder.CreateGEP(keyType, keysPtr, currentIdx, "keyptr");
        llvm::Value* currentKey = builder.CreateLoad(keyType, keyPtr, "curkey");

        llvm::Value* keyMatch;
        if(keyType->isIntegerTy())
        {
            keyMatch = builder.CreateICmpEQ(currentKey, indexVal, "keymatch");
        }
        else if(keyType->isFloatingPointTy())
        {
            keyMatch = builder.CreateFCmpOEQ(currentKey, indexVal, "keymatch");
        }
        else
        {
            // For strings/pointers, need strcmp or pointer comparison
            keyMatch = builder.CreateICmpEQ(currentKey, indexVal, "keymatch");
        }

        llvm::BasicBlock* foundBB =
            llvm::BasicBlock::Create(context, "map.found", function);
        builder.CreateCondBr(keyMatch, foundBB, incBB);

        builder.SetInsertPoint(foundBB);
        llvm::Value* valPtr =
            builder.CreateGEP(valueType, valsPtr, currentIdx, "valptr");
        llvm::Value* foundVal =
            builder.CreateLoad(valueType, valPtr, "foundval");
        builder.CreateStore(foundVal, resultVar);
        builder.CreateStore(llvm::ConstantInt::getTrue(context), foundVar);
        builder.CreateBr(endBB);

        incBB->insertInto(function);
        builder.SetInsertPoint(incBB);
        llvm::Value* nextIdx = builder.CreateAdd(
            builder.CreateLoad(i64Type, idxVar, ""),
            llvm::ConstantInt::get(i64Type, 1),
            "nextidx");
        builder.CreateStore(nextIdx, idxVar);
        builder.CreateBr(condBB);

        endBB->insertInto(function);
        builder.SetInsertPoint(endBB);

        initializeFormatFunctions();
        llvm::BasicBlock* okBB =
            llvm::BasicBlock::Create(context, "map.lookup.ok", function);
        llvm::BasicBlock* missingBB =
            llvm::BasicBlock::Create(context, "map.lookup.missing", function);
        llvm::Value* found = builder.CreateLoad(i1Type, foundVar, "map.found");
        builder.CreateCondBr(found, okBB, missingBB);

        builder.SetInsertPoint(missingBB);
#if LLVM_VERSION_MAJOR >= 21
        llvm::Value* formatStr = builder.CreateGlobalString(
            "map key not found\n",
            "map.lookup.missing.msg");
#else
        llvm::Value* formatStr = builder.CreateGlobalStringPtr(
            "map key not found\n",
            "map.lookup.missing.msg");
#endif
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* opaquePtrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* opaquePtrType =
            llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
        llvm::Value* stderrVal =
            builder.CreateLoad(opaquePtrType, stderrPtr, "stderr");
        builder.CreateCall(fprintfFunc, {stderrVal, formatStr});
        builder.CreateCall(abortFunc, {});
        builder.CreateUnreachable();

        builder.SetInsertPoint(okBB);
        return builder.CreateLoad(valueType, resultVar, "mapval");
    }

    std::string baseName = baseId ? baseId->name : "expression";
    reportError(
        node->line,
        "cannot index non-list/non-map variable: " + baseName);
    return nullptr;
}

llvm::Value* CodeGenerator::generateTupleLiteral(TupleLiteralNode* node)
{
    if(!node->elements || node->elements->elements.empty())
    {
        reportError(node->line, "tuple must have at least one element");
        return nullptr;
    }

    // Generate all elements and determine their types
    std::vector<llvm::Value*> elementValues;
    std::vector<llvm::Type*> elementTypes;

    for(auto* elem : node->elements->elements)
    {
        llvm::Value* val = generateExpression(elem);
        if(!val)
            return nullptr;
        elementValues.push_back(val);
        elementTypes.push_back(val->getType());
    }

    // Create the tuple struct type
    llvm::StructType* tupleType = llvm::StructType::get(context, elementTypes);

    // Create the tuple value
    llvm::Value* tupleVal = llvm::UndefValue::get(tupleType);
    for(size_t i = 0; i < elementValues.size(); ++i)
    {
        tupleVal = builder.CreateInsertValue(
            tupleVal,
            elementValues[i],
            static_cast<unsigned>(i),
            "tuple.elem");
    }

    return tupleVal;
}

llvm::Value* CodeGenerator::generateTupleAccess(TupleAccessNode* node)
{
    if(!validateBorrowRead(node, node->line))
        return nullptr;

    // Get the tuple variable
    auto* baseId = dynamic_cast<IdentifierNode*>(node->tuple);
    if(!baseId)
    {
        reportError(node->line, "tuple access requires an identifier");
        return nullptr;
    }

    llvm::Value* tuplePtr = namedValues[baseId->name];
    if(!tuplePtr)
    {
        reportError(node->line, "unknown variable: " + baseId->name);
        return nullptr;
    }

    // Check if it's a tuple
    auto it = tupleElementTypes.find(baseId->name);
    if(it == tupleElementTypes.end())
    {
        reportError(
            node->line,
            "cannot access tuple element: '" + baseId->name +
                "' is not a tuple");
        return nullptr;
    }

    const std::vector<TypeNode*>& elemTypes = it->second;

    // Bounds check
    if(node->index < 0 || static_cast<size_t>(node->index) >= elemTypes.size())
    {
        reportError(
            node->line,
            "tuple index " + std::to_string(node->index) +
                " out of bounds (tuple has " +
                std::to_string(elemTypes.size()) + " elements)");
        return nullptr;
    }

    // Build the tuple struct type using getLLVMTypeFromNode for proper struct
    // support
    std::vector<llvm::Type*> tupleTypes;
    for(auto* t : elemTypes)
    {
        llvm::Type* elemType = getLLVMTypeFromNode(t);
        if(!elemType)
        {
            reportError(node->line, "invalid type in tuple");
            return nullptr;
        }
        tupleTypes.push_back(elemType);
    }
    llvm::StructType* tupleStructType =
        llvm::StructType::get(context, tupleTypes);

    // Load the tuple struct
    llvm::Value* tupleVal =
        builder.CreateLoad(tupleStructType, tuplePtr, "tuple");

    // Extract the element
    return builder.CreateExtractValue(
        tupleVal,
        static_cast<unsigned>(node->index),
        "tuple.elem");
}

llvm::Value* CodeGenerator::generateStructLiteral(StructLiteralNode* node)
{
    std::string structTypeName = node->structName;

    // Check if this is a generic struct instantiation (has type arguments)
    if(node->structName == "result" && node->typeArgs.empty())
    {
        reportError(
            node->line,
            "result literals require type arguments (e.g. "
            "Ok<i32, str8>(...))");
        return nullptr;
    }
    if(node->structName == "option" && node->typeArgs.empty())
    {
        reportError(
            node->line,
            "option literals require type arguments (e.g. "
            "Some<i32>(...))");
        return nullptr;
    }
    if(!node->typeArgs.empty())
        if(!node->typeArgs.empty())
        {
            // Convert typeArgs from strings to TypeNodes
            // The typeArgs in StructLiteralNode are stored as strings from the
            // parser We need to look them up and create proper TypeNode
            // references
            std::vector<TypeNode*> typeArgNodes;
            for(const auto& typeArgStr : node->typeArgs)
            {
                // Parse nested generic arguments (e.g. `Mdspan<T>`) before
                // substituting the active bindings. Treating the whole string
                // as a StructTypeRefNode leaves nested parameters unresolved,
                // producing types such as option_Mdspan_T in a monomorphized
                // generic function.
                TypeNode* typeArg = Helpers::type_from_text(typeArgStr);
                if(!typeArg)
                {
                    reportError(
                        node->line,
                        "invalid generic type argument: " + typeArgStr);
                    return nullptr;
                }

                std::vector<std::string> typeParamNames;
                std::vector<TypeNode*> typeParamTypes;
                for(const auto& binding : activeTypeParamBindings)
                {
                    if(binding.second)
                    {
                        typeParamNames.push_back(binding.first);
                        typeParamTypes.push_back(binding.second);
                    }
                }
                for(const auto& binding : activeFunctionTypeBindings)
                {
                    if(!binding.second ||
                       activeTypeParamBindings.count(binding.first) != 0)
                        continue;
                    typeParamNames.push_back(binding.first);
                    typeParamTypes.push_back(binding.second);
                }
                if(!typeParamNames.empty())
                    typeArg = substituteTypeParams(
                        typeArg,
                        typeParamNames,
                        typeParamTypes);
                typeArgNodes.push_back(typeArg);
            }

            // Get or create the monomorphized struct type
            structTypeName =
                getOrCreateMonomorphizedStruct(node->structName, typeArgNodes);
        }

    // Get the struct type
    llvm::StructType* structType = getStructType(structTypeName);
    if(!structType)
    {
        reportError(node->line, "unknown struct type: " + structTypeName);
        return nullptr;
    }

    // Get struct member info
    auto memberIt = structMembers.find(structTypeName);
    if(memberIt == structMembers.end())
    {
        reportError(node->line, "no member info for struct: " + structTypeName);
        return nullptr;
    }
    const auto& members = memberIt->second;

    auto convertStructLiteralFieldValue =
        [&](llvm::Value* fieldValue,
            llvm::Type* expectedType,
            TypeNode* expectedSemanticType,
            ExpressionNode* valueExpr,
            const std::string& fullFieldName) -> llvm::Value*
    {
        if(auto* traitObj =
               dynamic_cast<TraitObjectTypeNode*>(expectedSemanticType))
        {
            llvm::Value* traitValue = nullptr;
            TypeNode* exprType =
                valueExpr ? getLValueType(valueExpr, node->line) : nullptr;
            if(dynamic_cast<TraitObjectTypeNode*>(exprType))
            {
                traitValue =
                    fieldValue ? fieldValue : generateExpression(valueExpr);
                return coerceTraitObjectValue(
                    traitValue,
                    expectedType,
                    node->line);
            }
            if(exprType)
                return buildTraitObjectValue(
                    valueExpr,
                    traitObj->traitName,
                    node->line,
                    /*heapCopy=*/true);

            traitValue =
                fieldValue ? fieldValue : generateExpression(valueExpr);
            return coerceTraitObjectValue(traitValue, expectedType, node->line);
        }

        if(!fieldValue)
            return nullptr;

        llvm::Type* actualType = fieldValue->getType();
        if(actualType == expectedType)
            return fieldValue;

        if(actualType->isIntegerTy() && expectedType->isIntegerTy())
        {
            unsigned actualBits = actualType->getIntegerBitWidth();
            unsigned expectedBits = expectedType->getIntegerBitWidth();
            if(actualBits > expectedBits)
                return builder.CreateTrunc(fieldValue, expectedType, "trunc");
            if(actualBits < expectedBits)
                return builder.CreateSExt(fieldValue, expectedType, "sext");
            return fieldValue;
        }

        if(actualType->isFloatingPointTy() && expectedType->isFloatingPointTy())
            return builder.CreateFPCast(fieldValue, expectedType, "fpcast");

        if(actualType->isIntegerTy() && expectedType->isFloatingPointTy())
            return integerToFloatingPoint(
                fieldValue,
                expectedType,
                valueExpr,
                node->line,
                "sitofp");

        if(actualType->isFloatingPointTy() && expectedType->isIntegerTy())
            return builder.CreateFPToSI(fieldValue, expectedType, "fptosi");

        std::string actualTypeStr;
        std::string expectedTypeStr;

        if(actualType->isIntegerTy())
            actualTypeStr =
                "i" + std::to_string(actualType->getIntegerBitWidth());
        else if(actualType->isFloatTy())
            actualTypeStr = "f32";
        else if(actualType->isDoubleTy())
            actualTypeStr = "f64";
        else if(actualType->isPointerTy())
            actualTypeStr = "pointer";
        else if(actualType->isStructTy())
            actualTypeStr = actualType->getStructName().str().empty()
                                ? "struct"
                                : actualType->getStructName().str();
        else
            actualTypeStr = "unknown";

        if(expectedType->isIntegerTy())
            expectedTypeStr =
                "i" + std::to_string(expectedType->getIntegerBitWidth());
        else if(expectedType->isFloatTy())
            expectedTypeStr = "f32";
        else if(expectedType->isDoubleTy())
            expectedTypeStr = "f64";
        else if(expectedType->isPointerTy())
            expectedTypeStr = "pointer";
        else if(expectedType->isStructTy())
            expectedTypeStr = expectedType->getStructName().str().empty()
                                  ? "struct"
                                  : expectedType->getStructName().str();
        else
            expectedTypeStr = "unknown";

        reportError(
            node->line,
            "type mismatch for field '" + fullFieldName + "' in struct '" +
                structTypeName + "': expected '" + expectedTypeStr +
                "', got '" + actualTypeStr + "'");
        return nullptr;
    };

    std::function<std::string(TypeNode*)> getNestedStructTypeName =
        [&](TypeNode* type) -> std::string
    {
        if(!type)
            return "";

        if(auto* structRef = dynamic_cast<StructTypeRefNode*>(type))
            return structRef->structName;

        if(auto* genericRef = dynamic_cast<GenericStructTypeRefNode*>(type))
            return getOrCreateMonomorphizedStruct(
                genericRef->structName,
                genericRef->typeArgs);

        return "";
    };

    std::function<llvm::Value*(
        const std::string&,
        llvm::StructType*,
        const std::vector<std::pair<std::string, TypeNode*>>&,
        llvm::Value*,
        const std::vector<std::string>&,
        size_t,
        ExpressionNode*,
        const std::string&,
        bool)>
        applyNestedFieldInit =
            [&](const std::string& currentStructName,
                llvm::StructType* currentStructType,
                const std::vector<std::pair<std::string, TypeNode*>>&
                    currentMembers,
                llvm::Value* currentStructVal,
                const std::vector<std::string>& fieldParts,
                size_t partIndex,
                ExpressionNode* valueExpr,
                const std::string& fullFieldName,
                bool enforceAccess) -> llvm::Value*
    {
        if(partIndex >= fieldParts.size())
            return currentStructVal;

        int memberIndex = -1;
        for(size_t i = 0; i < currentMembers.size(); ++i)
        {
            if(currentMembers[i].first == fieldParts[partIndex])
            {
                memberIndex = static_cast<int>(i);
                break;
            }
        }

        if(memberIndex < 0)
        {
            reportError(
                node->line,
                "unknown field '" + fieldParts[partIndex] + "' in struct '" +
                    currentStructName + "'");
            return nullptr;
        }
        if(enforceAccess && !canAccessStructField(
                                currentStructName,
                                memberIndex,
                                node->line,
                                fieldParts[partIndex]))
        {
            return nullptr;
        }

        const StructFieldLayout* layout =
            getStructFieldLayout(currentStructName, memberIndex);
        if(!layout)
        {
            reportError(
                node->line,
                "missing field layout for '" + fieldParts[partIndex] +
                    "' in struct '" + currentStructName + "'");
            return nullptr;
        }

        if(partIndex + 1 == fieldParts.size())
        {
            llvm::Value* fieldValue = nullptr;
            if(auto* nestedLit = dynamic_cast<StructLiteralNode*>(valueExpr))
            {
                if(nestedLit->structName.empty())
                {
                    std::string expectedStructName = getNestedStructTypeName(
                        currentMembers[memberIndex].second);
                    if(expectedStructName.empty())
                    {
                        reportError(
                            node->line,
                            "field '" + fullFieldName + "' in struct '" +
                                currentStructName +
                                "' does not accept an anonymous object "
                                "literal");
                        return nullptr;
                    }

                    StructLiteralNode contextual(expectedStructName);
                    contextual.line = nestedLit->line;
                    contextual.fields = nestedLit->fields;
                    contextual.typeArgs = nestedLit->typeArgs;
                    fieldValue = generateStructLiteral(&contextual);
                }
            }

            if(!fieldValue)
            {
                if(auto* fixed = dynamic_cast<FixedArrayTypeNode*>(
                       currentMembers[memberIndex].second))
                    fieldValue =
                        generateFixedArrayValue(valueExpr, fixed, node->line);
                else if(
                    auto* expectedList = dynamic_cast<GenericListTypeNode*>(
                        currentMembers[memberIndex].second))
                {
                    if(auto* expectedArray = dynamic_cast<ArrayTypeNode*>(
                           currentMembers[memberIndex].second))
                    {
                        if(auto size = fixedArrayInitializerSize(valueExpr))
                        {
                            if(*size < 0)
                            {
                                reportError(
                                    node->line,
                                    "array initializer size must be "
                                    "non-negative");
                                return nullptr;
                            }
                            if(*size > expectedArray->capacity)
                            {
                                reportError(
                                    node->line,
                                    "array initializer for field '" +
                                        fullFieldName + "' has " +
                                        std::to_string(*size) +
                                        " elements but " +
                                        expectedArray->toString() +
                                        " capacity is " +
                                        std::to_string(
                                            expectedArray->capacity));
                                return nullptr;
                            }
                        }
                    }
                    llvm::Type* expectedElemType =
                        getLLVMTypeFromNode(expectedList->elementType);
                    if(auto* listLit =
                           dynamic_cast<ListLiteralNode*>(valueExpr))
                        fieldValue =
                            generateListLiteral(listLit, expectedElemType);
                    else if(
                        auto* arrFill = dynamic_cast<ArrayFillNode*>(valueExpr))
                        fieldValue =
                            generateArrayFill(arrFill, expectedElemType);
                }
                else if(
                    auto* expectedMap = dynamic_cast<MapTypeNode*>(
                        currentMembers[memberIndex].second))
                {
                    llvm::Type* expectedKeyType =
                        getLLVMTypeFromNode(expectedMap->keyType);
                    llvm::Type* expectedValueType =
                        getLLVMTypeFromNode(expectedMap->valueType);
                    if(auto* mapLit = dynamic_cast<MapLiteralNode*>(valueExpr))
                    {
                        fieldValue = generateMapLiteral(
                            mapLit,
                            expectedKeyType,
                            expectedValueType);
                    }
                }
            }

            if(!fieldValue)
                fieldValue = generateExpression(
                    valueExpr,
                    currentMembers[memberIndex].second);
            if(!fieldValue)
            {
                reportError(
                    node->line,
                    "failed to generate value for field '" + fullFieldName +
                        "'");
                return nullptr;
            }

            llvm::Type* expectedType =
                layout->packedBit
                    ? llvm::Type::getInt1Ty(context)
                    : currentStructType->getElementType(layout->storageIndex);
            fieldValue = convertStructLiteralFieldValue(
                fieldValue,
                expectedType,
                currentMembers[memberIndex].second,
                valueExpr,
                fullFieldName);
            if(!fieldValue)
                return nullptr;

            if(layout->packedBit)
            {
                llvm::Type* storageType =
                    currentStructType->getElementType(layout->storageIndex);
                llvm::Value* currentStorage = builder.CreateExtractValue(
                    currentStructVal,
                    {layout->storageIndex},
                    currentStructName + "." + fullFieldName + ".storage");
                llvm::Value* zextValue = builder.CreateZExt(
                    fieldValue,
                    storageType,
                    currentStructName + "." + fullFieldName + ".zext");
                llvm::Value* shifted = builder.CreateShl(
                    zextValue,
                    llvm::ConstantInt::get(storageType, layout->bitOffset),
                    currentStructName + "." + fullFieldName + ".shift");
                llvm::Value* mask = llvm::ConstantInt::get(
                    storageType,
                    static_cast<uint64_t>(1u) << layout->bitOffset);
                llvm::Value* cleared = builder.CreateAnd(
                    currentStorage,
                    builder.CreateNot(mask),
                    currentStructName + "." + fullFieldName + ".clear");
                llvm::Value* combined = builder.CreateOr(
                    cleared,
                    shifted,
                    currentStructName + "." + fullFieldName + ".combine");
                return builder.CreateInsertValue(
                    currentStructVal,
                    combined,
                    {layout->storageIndex},
                    currentStructName + "." + fullFieldName);
            }

            fieldValue = applyStructCopySemantics(
                fieldValue,
                currentMembers[memberIndex].second);
            return builder.CreateInsertValue(
                currentStructVal,
                fieldValue,
                {layout->storageIndex},
                currentStructName + "." + fullFieldName);
        }

        if(layout->packedBit)
        {
            reportError(
                node->line,
                "field '" + fieldParts[partIndex] + "' in struct '" +
                    currentStructName + "' is not a nested struct");
            return nullptr;
        }

        std::string nestedStructName =
            getNestedStructTypeName(currentMembers[memberIndex].second);
        if(nestedStructName.empty())
        {
            reportError(
                node->line,
                "field '" + fieldParts[partIndex] + "' in struct '" +
                    currentStructName + "' is not a nested struct");
            return nullptr;
        }

        auto nestedMembersIt = structMembers.find(nestedStructName);
        if(nestedMembersIt == structMembers.end())
        {
            reportError(
                node->line,
                "no member info for struct: " + nestedStructName);
            return nullptr;
        }

        llvm::Type* storageType =
            currentStructType->getElementType(layout->storageIndex);
        auto* nestedStructType = llvm::dyn_cast<llvm::StructType>(storageType);
        if(!nestedStructType)
        {
            reportError(
                node->line,
                "field '" + fieldParts[partIndex] + "' in struct '" +
                    currentStructName + "' is not stored as a struct");
            return nullptr;
        }

        llvm::Value* nestedValue = builder.CreateExtractValue(
            currentStructVal,
            {layout->storageIndex},
            currentStructName + "." + fieldParts[partIndex] + ".extract");
        nestedValue = applyNestedFieldInit(
            nestedStructName,
            nestedStructType,
            nestedMembersIt->second,
            nestedValue,
            fieldParts,
            partIndex + 1,
            valueExpr,
            fullFieldName,
            enforceAccess);
        if(!nestedValue)
            return nullptr;

        nestedValue = applyStructCopySemantics(
            nestedValue,
            currentMembers[memberIndex].second);
        return builder.CreateInsertValue(
            currentStructVal,
            nestedValue,
            {layout->storageIndex},
            currentStructName + "." + fieldParts[partIndex]);
    };

    // Build the struct value
    llvm::Value* structVal = llvm::Constant::getNullValue(structType);

    // Apply per-member defaults (from `var x: T{expr};` or
    // `let x: T = expr;` field declarations). A by-value struct field without
    // a default of its own takes its type's defaults, recursively, so
    // `Outer {}` matches building each nested `Inner {}`. Explicit field
    // initializers in the literal below will overwrite anything set here.
    std::function<llvm::Value*(
        const std::string&,
        llvm::StructType*,
        const std::vector<std::pair<std::string, TypeNode*>>&,
        llvm::Value*,
        int)>
        applyMemberDefaults =
            [&](const std::string& currentStructName,
                llvm::StructType* currentStructType,
                const std::vector<std::pair<std::string, TypeNode*>>&
                    currentMembers,
                llvm::Value* currentStructVal,
                int depth) -> llvm::Value*
    {
        auto defaultsIt = structMemberDefaults.find(currentStructName);
        const std::map<std::string, ExpressionNode*>* defaults =
            defaultsIt != structMemberDefaults.end() ? &defaultsIt->second
                                                     : nullptr;
        for(size_t i = 0; depth < 64 && i < currentMembers.size(); ++i)
        {
            if(defaults && defaults->count(currentMembers[i].first))
                continue;
            std::string nestedName =
                getNestedStructTypeName(currentMembers[i].second);
            if(nestedName.empty())
                continue;
            auto nestedMembersIt = structMembers.find(nestedName);
            const StructFieldLayout* layout =
                getStructFieldLayout(currentStructName, static_cast<int>(i));
            if(nestedMembersIt == structMembers.end() || !layout ||
               layout->packedBit)
                continue;
            auto* nestedType = llvm::dyn_cast<llvm::StructType>(
                currentStructType->getElementType(layout->storageIndex));
            if(!nestedType)
                continue;
            llvm::Value* nestedValue = builder.CreateExtractValue(
                currentStructVal,
                {layout->storageIndex},
                currentStructName + "." + currentMembers[i].first + ".default");
            nestedValue = applyMemberDefaults(
                nestedName,
                nestedType,
                nestedMembersIt->second,
                nestedValue,
                depth + 1);
            if(!nestedValue)
                return nullptr;
            currentStructVal = builder.CreateInsertValue(
                currentStructVal,
                nestedValue,
                {layout->storageIndex},
                currentStructName + "." + currentMembers[i].first);
        }
        if(defaults)
        {
            for(const auto& kv : *defaults)
            {
                currentStructVal = applyNestedFieldInit(
                    currentStructName,
                    currentStructType,
                    currentMembers,
                    currentStructVal,
                    {kv.first},
                    0,
                    kv.second,
                    kv.first,
                    false);
                if(!currentStructVal)
                    return nullptr;
            }
        }
        return currentStructVal;
    };
    structVal =
        applyMemberDefaults(structTypeName, structType, members, structVal, 0);
    if(!structVal)
        return nullptr;

    // Process each field initialization
    for(const auto& fieldInit : node->fields)
    {
        const std::string& fieldName = fieldInit.first;
        ExpressionNode* valueExpr = fieldInit.second;
        std::vector<std::string> fieldParts;
        size_t start = 0;
        while(start <= fieldName.size())
        {
            size_t dot = fieldName.find('.', start);
            if(dot == std::string::npos)
            {
                fieldParts.push_back(fieldName.substr(start));
                break;
            }
            fieldParts.push_back(fieldName.substr(start, dot - start));
            start = dot + 1;
        }

        if(fieldParts.empty())
        {
            reportError(node->line, "invalid field path in struct literal");
            return nullptr;
        }

        structVal = applyNestedFieldInit(
            structTypeName,
            structType,
            members,
            structVal,
            fieldParts,
            0,
            valueExpr,
            fieldName,
            true);
        if(!structVal)
            return nullptr;
    }

    return structVal;
}

llvm::Value* CodeGenerator::generateMatchExpression(MatchExpressionNode* node)
{
    if(!node || !node->target)
        return nullptr;

    llvm::Value* matchVal = generateExpression(node->target);
    if(!matchVal)
        return nullptr;
    auto incomingMoved = movedVariables;
    auto incomingPointerBorrowTarget = pointerBorrowTarget;
    auto incomingPointerBorrowParent = pointerBorrowParent;
    auto incomingActiveBorrowers = activeBorrowers;
    auto incomingAggregateBorrowOrigins = aggregateBorrowOrigins;
    auto incomingAggregateBorrowPlaces = aggregateBorrowPlaces;
    auto incomingAggregateBorrowFieldPlaces = aggregateBorrowFieldPlaces;
    auto incomingActiveMutBorrower = activeMutBorrower;

    bool hasOk = false;
    bool hasErr = false;
    bool hasLiteral = false;
    bool hasSome = false;
    bool hasNone = false;
    MatchArmNode* okArm = nullptr;
    MatchArmNode* errArm = nullptr;
    MatchArmNode* someArm = nullptr;
    MatchArmNode* noneArm = nullptr;
    MatchArmNode* wildcardArm = nullptr;
    std::vector<MatchArmNode*> literalArms;
    for(auto* arm : node->arms)
    {
        if(!arm || !arm->pattern)
            continue;
        switch(arm->pattern->kind)
        {
        case MatchPatternNode::PATTERN_OK:
            hasOk = true;
            if(okArm)
            {
                reportError(node->line, "duplicate Ok match arm");
                return nullptr;
            }
            okArm = arm;
            break;
        case MatchPatternNode::PATTERN_ERR:
            hasErr = true;
            if(errArm)
            {
                reportError(node->line, "duplicate Err match arm");
                return nullptr;
            }
            errArm = arm;
            break;
        case MatchPatternNode::PATTERN_SOME:
            hasSome = true;
            if(someArm)
            {
                reportError(node->line, "duplicate Some match arm");
                return nullptr;
            }
            someArm = arm;
            break;
        case MatchPatternNode::PATTERN_NONE:
            hasNone = true;
            if(noneArm)
            {
                reportError(node->line, "duplicate None match arm");
                return nullptr;
            }
            noneArm = arm;
            break;
        case MatchPatternNode::PATTERN_LITERAL:
            hasLiteral = true;
            literalArms.push_back(arm);
            break;
        case MatchPatternNode::PATTERN_WILDCARD:
            if(wildcardArm)
            {
                reportError(node->line, "duplicate wildcard match arm");
                return nullptr;
            }
            wildcardArm = arm;
            break;
        }
    }

    bool hasResult = hasOk || hasErr;
    bool hasOption = hasSome || hasNone;
    if(hasResult && (hasLiteral || hasOption))
    {
        reportError(node->line, "match cannot mix result and other patterns");
        return nullptr;
    }
    if(hasOption && hasLiteral)
    {
        reportError(node->line, "match cannot mix option and literal patterns");
        return nullptr;
    }

    auto bindValue =
        [&](const std::string& name, TypeNode* type, llvm::Value* value)
    {
        if(name.empty() || !type || !value)
            return;

        llvm::Type* llvmType = getLLVMTypeFromNode(type);
        if(!llvmType)
            return;

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(llvmType, nullptr, name);
        builder.CreateStore(value, alloca);
        namedValues[name] = alloca;
        recordVariableScopeDepth(name);

        if(auto* structRef = dynamic_cast<StructTypeRefNode*>(type))
        {
            std::string resolvedEnumName =
                resolveVisibleEnumName(structRef->structName);
            if(!resolvedEnumName.empty())
            {
                variableTypes[name] = TypeNode::TYPE_INT;
                enumVariableTypes[name] = resolvedEnumName;
            }
            else
            {
                variableTypes[name] = TypeNode::TYPE_STRUCT;
                structVariableTypes[name] = structRef->structName;
            }
        }
        else if(auto* genRef = dynamic_cast<GenericStructTypeRefNode*>(type))
        {
            variableTypes[name] = TypeNode::TYPE_STRUCT;
            structVariableTypes[name] = getOrCreateMonomorphizedStruct(
                genRef->structName,
                genRef->typeArgs);
        }
        else if(auto* listType = dynamic_cast<GenericListTypeNode*>(type))
        {
            variableTypes[name] = TypeNode::TYPE_LIST;
            listElementTypes[name] = listType->elementType;
        }
        else if(auto* mapType = dynamic_cast<MapTypeNode*>(type))
        {
            variableTypes[name] = TypeNode::TYPE_MAP;
            mapKeyValueTypes[name] =
                std::make_pair(mapType->keyType, mapType->valueType);
        }
        else if(auto* tupleType = dynamic_cast<TupleTypeNode*>(type))
        {
            variableTypes[name] = TypeNode::TYPE_TUPLE;
            std::vector<TypeNode*> elemTypes;
            for(auto* t : tupleType->elementTypes->types)
                elemTypes.push_back(t);
            tupleElementTypes[name] = elemTypes;
        }
        else if(auto* ptrType = dynamic_cast<PointerTypeNode*>(type))
        {
            variableTypes[name] = TypeNode::TYPE_PTR;
            pointerElementTypes[name] = ptrType->elementType;
        }
        else
        {
            variableTypes[name] = type->kind;
        }
    };

    auto generateArmValue =
        [&](MatchArmNode* arm,
            int valueIndex,
            TypeNode* valueType,
            std::set<std::string>* outMovedState,
            std::map<std::string, std::string>* outPointerBorrowTarget,
            std::map<std::string, std::string>* outPointerBorrowParent,
            std::map<std::string, std::set<std::string>>* outActiveBorrowers,
            std::map<std::string, std::set<std::string>>* outAggregateOrigins)
        -> llvm::Value*
    {
        auto savedNamedValues = namedValues;
        auto savedVariableTypes = variableTypes;
        auto savedStructVariableTypes = structVariableTypes;
        auto savedTraitObjectVariableTypes = traitObjectVariableTypes;
        auto savedEnumVariableTypes = enumVariableTypes;
        auto savedListElementTypes = listElementTypes;
        auto savedMapKeyValueTypes = mapKeyValueTypes;
        auto savedTupleElementTypes = tupleElementTypes;
        auto savedPointerElementTypes = pointerElementTypes;
        auto savedMovedVariables = movedVariables;
        auto savedPointerBorrowTarget = pointerBorrowTarget;
        auto savedPointerBorrowParent = pointerBorrowParent;
        auto savedActiveBorrowers = activeBorrowers;
        auto savedAggregateBorrowOrigins = aggregateBorrowOrigins;
        auto savedAggregateBorrowPlaces = aggregateBorrowPlaces;
        auto savedAggregateBorrowFieldPlaces = aggregateBorrowFieldPlaces;
        auto savedActiveMutBorrower = activeMutBorrower;
        auto savedCleanupScopes = cleanupScopes;
        auto savedVariableScopeDepth = variableScopeDepth;
        auto savedVariableScopeDepthScopes = variableScopeDepthScopes;
        auto savedFunctionItemVariables = functionItemVariables;

        std::string binding = arm && arm->pattern ? arm->pattern->binding : "";
        if(!binding.empty())
        {
            llvm::Value* payload =
                builder.CreateExtractValue(matchVal, valueIndex, "match.val");
            bindValue(binding, valueType, payload);
        }

        llvm::Value* armValue =
            arm ? generateExpression(arm->expression) : nullptr;
        if(outMovedState)
            *outMovedState = movedVariables;
        if(outPointerBorrowTarget)
            *outPointerBorrowTarget = pointerBorrowTarget;
        if(outPointerBorrowParent)
            *outPointerBorrowParent = pointerBorrowParent;
        if(outActiveBorrowers)
            *outActiveBorrowers = activeBorrowers;
        if(outAggregateOrigins)
            *outAggregateOrigins = aggregateBorrowOrigins;

        namedValues = savedNamedValues;
        variableTypes = savedVariableTypes;
        structVariableTypes = savedStructVariableTypes;
        traitObjectVariableTypes = savedTraitObjectVariableTypes;
        enumVariableTypes = savedEnumVariableTypes;
        listElementTypes = savedListElementTypes;
        mapKeyValueTypes = savedMapKeyValueTypes;
        tupleElementTypes = savedTupleElementTypes;
        pointerElementTypes = savedPointerElementTypes;
        movedVariables = savedMovedVariables;
        pointerBorrowTarget = savedPointerBorrowTarget;
        pointerBorrowParent = savedPointerBorrowParent;
        activeBorrowers = savedActiveBorrowers;
        aggregateBorrowOrigins = savedAggregateBorrowOrigins;
        aggregateBorrowPlaces = savedAggregateBorrowPlaces;
        aggregateBorrowFieldPlaces = savedAggregateBorrowFieldPlaces;
        activeMutBorrower = savedActiveMutBorrower;
        cleanupScopes = savedCleanupScopes;
        variableScopeDepth = savedVariableScopeDepth;
        variableScopeDepthScopes = savedVariableScopeDepthScopes;
        functionItemVariables = savedFunctionItemVariables;

        return armValue;
    };

    if(hasOk || hasErr)
    {
        llvm::Type* matchType = matchVal->getType();
        if(!matchType->isStructTy())
        {
            reportError(node->line, "match expects a result value");
            return nullptr;
        }

        auto* structType = llvm::cast<llvm::StructType>(matchType);
        std::string structName = structType->getName().str();
        if(structName.empty())
        {
            reportError(node->line, "match expects a named struct type");
            return nullptr;
        }

        auto memIt = structMembers.find(structName);
        if(memIt == structMembers.end())
        {
            reportError(node->line, "unknown struct type: " + structName);
            return nullptr;
        }

        int isOkIndex = -1;
        int okIndex = -1;
        int errIndex = -1;
        TypeNode* okType = nullptr;
        TypeNode* errType = nullptr;

        const auto& members = memIt->second;
        for(size_t i = 0; i < members.size(); ++i)
        {
            if(members[i].first == "is_ok")
                isOkIndex = static_cast<int>(i);
            else if(members[i].first == "ok")
            {
                okIndex = static_cast<int>(i);
                okType = members[i].second;
            }
            else if(members[i].first == "err")
            {
                errIndex = static_cast<int>(i);
                errType = members[i].second;
            }
        }

        if(isOkIndex < 0 || okIndex < 0 || errIndex < 0)
        {
            reportError(
                node->line,
                "match expects result with is_ok/ok/err fields");
            return nullptr;
        }

        if(!okArm)
            okArm = wildcardArm;
        if(!errArm)
            errArm = wildcardArm;
        if(!okArm || !errArm)
        {
            reportError(
                node->line,
                "match requires Ok and Err arms or wildcard");
            return nullptr;
        }

        llvm::Function* func = builder.GetInsertBlock()->getParent();
        llvm::BasicBlock* okBB =
            llvm::BasicBlock::Create(context, "match.ok", func);
        llvm::BasicBlock* errBB =
            llvm::BasicBlock::Create(context, "match.err", func);
        llvm::BasicBlock* mergeBB =
            llvm::BasicBlock::Create(context, "match.merge", func);

        llvm::Value* isOkVal =
            builder.CreateExtractValue(matchVal, isOkIndex, "match.is_ok");
        builder.CreateCondBr(isOkVal, okBB, errBB);

        builder.SetInsertPoint(okBB);
        pointerBorrowParent = incomingPointerBorrowParent;
        std::set<std::string> okMovedState;
        std::map<std::string, std::string> okPointerBorrowTarget;
        std::map<std::string, std::string> okPointerBorrowParent;
        std::map<std::string, std::set<std::string>> okActiveBorrowers;
        std::map<std::string, std::set<std::string>> okAggregateOrigins;
        llvm::Value* okValue = generateArmValue(
            okArm,
            okIndex,
            okType,
            &okMovedState,
            &okPointerBorrowTarget,
            &okPointerBorrowParent,
            &okActiveBorrowers,
            &okAggregateOrigins);
        if(!okValue)
            return nullptr;
        llvm::BasicBlock* okEnd = builder.GetInsertBlock();
        bool okFallsThrough =
            (mlang::llvm_compat::terminatorOrNull(okEnd) == nullptr);
        if(okFallsThrough)
            builder.CreateBr(mergeBB);

        builder.SetInsertPoint(errBB);
        pointerBorrowParent = incomingPointerBorrowParent;
        std::set<std::string> errMovedState;
        std::map<std::string, std::string> errPointerBorrowTarget;
        std::map<std::string, std::string> errPointerBorrowParent;
        std::map<std::string, std::set<std::string>> errActiveBorrowers;
        std::map<std::string, std::set<std::string>> errAggregateOrigins;
        llvm::Value* errValue = generateArmValue(
            errArm,
            errIndex,
            errType,
            &errMovedState,
            &errPointerBorrowTarget,
            &errPointerBorrowParent,
            &errActiveBorrowers,
            &errAggregateOrigins);
        if(!errValue)
            return nullptr;
        llvm::BasicBlock* errEnd = builder.GetInsertBlock();
        bool errFallsThrough =
            (mlang::llvm_compat::terminatorOrNull(errEnd) == nullptr);
        if(errFallsThrough)
            builder.CreateBr(mergeBB);

        builder.SetInsertPoint(mergeBB);
        std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> armValues;
        std::vector<std::set<std::string>> armMovedStates;
        std::vector<std::map<std::string, std::string>> armPointerBorrowStates;
        std::vector<std::map<std::string, std::string>> armPointerBorrowParents;
        std::vector<std::map<std::string, std::set<std::string>>>
            armActiveBorrowerStates;
        std::vector<std::map<std::string, std::set<std::string>>>
            armAggregateBorrowOriginStates;
        if(okFallsThrough)
        {
            armValues.push_back({okValue, okEnd});
            armMovedStates.push_back(okMovedState);
            armPointerBorrowStates.push_back(okPointerBorrowTarget);
            armPointerBorrowParents.push_back(okPointerBorrowParent);
            armActiveBorrowerStates.push_back(okActiveBorrowers);
            armAggregateBorrowOriginStates.push_back(okAggregateOrigins);
        }
        if(errFallsThrough)
        {
            armValues.push_back({errValue, errEnd});
            armMovedStates.push_back(errMovedState);
            armPointerBorrowStates.push_back(errPointerBorrowTarget);
            armPointerBorrowParents.push_back(errPointerBorrowParent);
            armActiveBorrowerStates.push_back(errActiveBorrowers);
            armAggregateBorrowOriginStates.push_back(errAggregateOrigins);
        }
        if(armValues.empty())
        {
            reportError(node->line, "match expression has no continuing arm");
            return nullptr;
        }
        llvm::Type* okValueType = armValues[0].first->getType();

        auto castInBlock = [&](llvm::Value* val,
                               llvm::Type* target,
                               llvm::BasicBlock* block) -> llvm::Value*
        {
            if(!val || !target || !block)
                return val;
            llvm::Type* src = val->getType();
            if(src == target)
                return val;
            llvm::IRBuilder<> castBuilder(
                mlang::llvm_compat::terminatorOrNull(block));
            if(src->isIntegerTy() && target->isIntegerTy())
            {
                unsigned srcBits = src->getIntegerBitWidth();
                unsigned dstBits = target->getIntegerBitWidth();
                if(srcBits > dstBits)
                    return castBuilder.CreateTrunc(val, target, "match.trunc");
                if(srcBits < dstBits)
                    return castBuilder.CreateSExt(val, target, "match.sext");
                return val;
            }
            if(src->isIntegerTy() && target->isFloatingPointTy())
                return castBuilder.CreateSIToFP(val, target, "match.sitofp");
            if(src->isFloatingPointTy() && target->isFloatingPointTy())
                return castBuilder.CreateFPCast(val, target, "match.fpcast");
            return val;
        };

        if(armValues.size() == 2 &&
           armValues[0].first->getType() != armValues[1].first->getType())
        {
            llvm::Type* errValueType = armValues[1].first->getType();
            llvm::Type* commonType = nullptr;
            if(okValueType->isIntegerTy() && errValueType->isIntegerTy())
            {
                unsigned okBits = okValueType->getIntegerBitWidth();
                unsigned errBits = errValueType->getIntegerBitWidth();
                commonType = okBits >= errBits ? okValueType : errValueType;
            }
            else if(
                okValueType->isFloatingPointTy() &&
                errValueType->isFloatingPointTy())
            {
                commonType =
                    okValueType->isDoubleTy() || errValueType->isDoubleTy()
                        ? llvm::Type::getDoubleTy(context)
                        : llvm::Type::getFloatTy(context);
            }
            else if(
                okValueType->isFloatingPointTy() && errValueType->isIntegerTy())
            {
                commonType = okValueType;
            }
            else if(
                okValueType->isIntegerTy() && errValueType->isFloatingPointTy())
            {
                commonType = errValueType;
            }

            if(!commonType)
            {
                reportError(node->line, "match arm types do not match");
                return nullptr;
            }

            armValues[0].first = castInBlock(
                armValues[0].first,
                commonType,
                armValues[0].second);
            armValues[1].first = castInBlock(
                armValues[1].first,
                commonType,
                armValues[1].second);
            okValueType = commonType;
        }

        if(okValueType->isVoidTy())
        {
            reportError(node->line, "match arms must return a value");
            return nullptr;
        }

        llvm::PHINode* phi = builder.CreatePHI(
            okValueType,
            (unsigned)armValues.size(),
            "match.result");
        for(const auto& pair : armValues)
            phi->addIncoming(pair.first, pair.second);
        std::set<std::string> mergedMoved;
        std::map<std::string, std::string> mergedPointerBorrowTarget;
        std::map<std::string, std::set<std::string>> mergedActiveBorrowers;
        for(const auto& st : armMovedStates)
            mergedMoved.insert(st.begin(), st.end());
        for(const auto& ptrState : armPointerBorrowStates)
        {
            for(const auto& kv : ptrState)
            {
                if(mergedPointerBorrowTarget.find(kv.first) ==
                   mergedPointerBorrowTarget.end())
                {
                    mergedPointerBorrowTarget[kv.first] = kv.second;
                }
            }
        }
        for(const auto& borrowersState : armActiveBorrowerStates)
        {
            for(const auto& kv : borrowersState)
            {
                auto& dst = mergedActiveBorrowers[kv.first];
                dst.insert(kv.second.begin(), kv.second.end());
            }
        }
        std::map<std::string, std::set<std::string>> mergedAggregateOrigins;
        for(const auto& originsState : armAggregateBorrowOriginStates)
        {
            for(const auto& kv : originsState)
            {
                auto& dst = mergedAggregateOrigins[kv.first];
                dst.insert(kv.second.begin(), kv.second.end());
            }
        }
        movedVariables = std::move(mergedMoved);
        pointerBorrowTarget = std::move(mergedPointerBorrowTarget);
        pointerBorrowParent = armPointerBorrowParents.front();
        for(auto it = pointerBorrowParent.begin();
            it != pointerBorrowParent.end();)
        {
            const bool presentOnEveryArm = std::all_of(
                armPointerBorrowParents.begin() + 1,
                armPointerBorrowParents.end(),
                [&](const auto& state)
                {
                    auto parent = state.find(it->first);
                    return parent != state.end() &&
                           parent->second == it->second;
                });
            if(!presentOnEveryArm)
                it = pointerBorrowParent.erase(it);
            else
                ++it;
        }
        activeBorrowers = std::move(mergedActiveBorrowers);
        aggregateBorrowOrigins = std::move(mergedAggregateOrigins);
        aggregateBorrowPlaces.clear();
        aggregateBorrowFieldPlaces.clear();
        return phi;
    }

    if(hasOption)
    {
        llvm::Type* matchType = matchVal->getType();
        if(!matchType->isStructTy())
        {
            reportError(node->line, "match expects an option value");
            return nullptr;
        }

        auto* structType = llvm::cast<llvm::StructType>(matchType);
        std::string structName = structType->getName().str();
        if(structName.empty())
        {
            reportError(node->line, "match expects a named struct type");
            return nullptr;
        }

        auto memIt = structMembers.find(structName);
        if(memIt == structMembers.end())
        {
            reportError(node->line, "unknown struct type: " + structName);
            return nullptr;
        }

        int isSomeIndex = -1;
        int valueIndex = -1;
        TypeNode* valueType = nullptr;

        const auto& members = memIt->second;
        for(size_t i = 0; i < members.size(); ++i)
        {
            if(members[i].first == "is_some")
                isSomeIndex = static_cast<int>(i);
            else if(members[i].first == "value")
            {
                valueIndex = static_cast<int>(i);
                valueType = members[i].second;
            }
        }

        if(isSomeIndex < 0 || valueIndex < 0)
        {
            reportError(
                node->line,
                "match expects option with is_some/value fields");
            return nullptr;
        }

        if(!someArm)
            someArm = wildcardArm;
        if(!noneArm)
            noneArm = wildcardArm;
        if(!someArm || !noneArm)
        {
            reportError(
                node->line,
                "match requires Some and None arms or wildcard");
            return nullptr;
        }

        llvm::Function* func = builder.GetInsertBlock()->getParent();
        llvm::BasicBlock* someBB =
            llvm::BasicBlock::Create(context, "match.some", func);
        llvm::BasicBlock* noneBB =
            llvm::BasicBlock::Create(context, "match.none", func);
        llvm::BasicBlock* mergeBB =
            llvm::BasicBlock::Create(context, "match.merge", func);

        llvm::Value* isSomeVal =
            builder.CreateExtractValue(matchVal, isSomeIndex, "match.is_some");
        builder.CreateCondBr(isSomeVal, someBB, noneBB);

        builder.SetInsertPoint(someBB);
        pointerBorrowParent = incomingPointerBorrowParent;
        std::set<std::string> someMovedState;
        std::map<std::string, std::string> somePointerBorrowTarget;
        std::map<std::string, std::string> somePointerBorrowParent;
        std::map<std::string, std::set<std::string>> someActiveBorrowers;
        std::map<std::string, std::set<std::string>> someAggregateOrigins;
        llvm::Value* someValue = generateArmValue(
            someArm,
            valueIndex,
            valueType,
            &someMovedState,
            &somePointerBorrowTarget,
            &somePointerBorrowParent,
            &someActiveBorrowers,
            &someAggregateOrigins);
        if(!someValue)
            return nullptr;
        llvm::BasicBlock* someEnd = builder.GetInsertBlock();
        bool someFallsThrough =
            (mlang::llvm_compat::terminatorOrNull(someEnd) == nullptr);
        if(someFallsThrough)
            builder.CreateBr(mergeBB);

        builder.SetInsertPoint(noneBB);
        pointerBorrowParent = incomingPointerBorrowParent;
        std::set<std::string> noneMovedState;
        std::map<std::string, std::string> nonePointerBorrowTarget;
        std::map<std::string, std::string> nonePointerBorrowParent;
        std::map<std::string, std::set<std::string>> noneActiveBorrowers;
        std::map<std::string, std::set<std::string>> noneAggregateOrigins;
        llvm::Value* noneValue = generateArmValue(
            noneArm,
            valueIndex,
            valueType,
            &noneMovedState,
            &nonePointerBorrowTarget,
            &nonePointerBorrowParent,
            &noneActiveBorrowers,
            &noneAggregateOrigins);
        if(!noneValue)
            return nullptr;
        llvm::BasicBlock* noneEnd = builder.GetInsertBlock();
        bool noneFallsThrough =
            (mlang::llvm_compat::terminatorOrNull(noneEnd) == nullptr);
        if(noneFallsThrough)
            builder.CreateBr(mergeBB);

        builder.SetInsertPoint(mergeBB);
        std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> armValues;
        std::vector<std::set<std::string>> armMovedStates;
        std::vector<std::map<std::string, std::string>> armPointerBorrowStates;
        std::vector<std::map<std::string, std::string>> armPointerBorrowParents;
        std::vector<std::map<std::string, std::set<std::string>>>
            armActiveBorrowerStates;
        std::vector<std::map<std::string, std::set<std::string>>>
            armAggregateBorrowOriginStates;
        if(someFallsThrough)
        {
            armValues.push_back({someValue, someEnd});
            armMovedStates.push_back(someMovedState);
            armPointerBorrowStates.push_back(somePointerBorrowTarget);
            armPointerBorrowParents.push_back(somePointerBorrowParent);
            armActiveBorrowerStates.push_back(someActiveBorrowers);
            armAggregateBorrowOriginStates.push_back(someAggregateOrigins);
        }
        if(noneFallsThrough)
        {
            armValues.push_back({noneValue, noneEnd});
            armMovedStates.push_back(noneMovedState);
            armPointerBorrowStates.push_back(nonePointerBorrowTarget);
            armPointerBorrowParents.push_back(nonePointerBorrowParent);
            armActiveBorrowerStates.push_back(noneActiveBorrowers);
            armAggregateBorrowOriginStates.push_back(noneAggregateOrigins);
        }
        if(armValues.empty())
        {
            reportError(node->line, "match expression has no continuing arm");
            return nullptr;
        }
        llvm::Type* someValueType = armValues[0].first->getType();

        auto castInBlock = [&](llvm::Value* val,
                               llvm::Type* target,
                               llvm::BasicBlock* block) -> llvm::Value*
        {
            if(!val || !target || !block)
                return val;
            llvm::Type* src = val->getType();
            if(src == target)
                return val;
            llvm::IRBuilder<> castBuilder(
                mlang::llvm_compat::terminatorOrNull(block));
            if(src->isIntegerTy() && target->isIntegerTy())
            {
                unsigned srcBits = src->getIntegerBitWidth();
                unsigned dstBits = target->getIntegerBitWidth();
                if(srcBits > dstBits)
                    return castBuilder.CreateTrunc(val, target, "match.trunc");
                if(srcBits < dstBits)
                    return castBuilder.CreateSExt(val, target, "match.sext");
                return val;
            }
            if(src->isIntegerTy() && target->isFloatingPointTy())
                return castBuilder.CreateSIToFP(val, target, "match.sitofp");
            if(src->isFloatingPointTy() && target->isFloatingPointTy())
                return castBuilder.CreateFPCast(val, target, "match.fpcast");
            return val;
        };

        if(armValues.size() == 2 &&
           armValues[0].first->getType() != armValues[1].first->getType())
        {
            llvm::Type* noneValueType = armValues[1].first->getType();
            llvm::Type* commonType = nullptr;
            if(someValueType->isIntegerTy() && noneValueType->isIntegerTy())
            {
                unsigned someBits = someValueType->getIntegerBitWidth();
                unsigned noneBits = noneValueType->getIntegerBitWidth();
                commonType =
                    someBits >= noneBits ? someValueType : noneValueType;
            }
            else if(
                someValueType->isFloatingPointTy() &&
                noneValueType->isFloatingPointTy())
            {
                commonType =
                    someValueType->isDoubleTy() || noneValueType->isDoubleTy()
                        ? llvm::Type::getDoubleTy(context)
                        : llvm::Type::getFloatTy(context);
            }
            else if(
                someValueType->isFloatingPointTy() &&
                noneValueType->isIntegerTy())
            {
                commonType = someValueType;
            }
            else if(
                someValueType->isIntegerTy() &&
                noneValueType->isFloatingPointTy())
            {
                commonType = noneValueType;
            }

            if(!commonType)
            {
                reportError(node->line, "match arm types do not match");
                return nullptr;
            }

            armValues[0].first = castInBlock(
                armValues[0].first,
                commonType,
                armValues[0].second);
            armValues[1].first = castInBlock(
                armValues[1].first,
                commonType,
                armValues[1].second);
            someValueType = commonType;
        }

        if(someValueType->isVoidTy())
        {
            reportError(node->line, "match arms must return a value");
            return nullptr;
        }

        llvm::PHINode* phi = builder.CreatePHI(
            someValueType,
            (unsigned)armValues.size(),
            "match.result");
        for(const auto& pair : armValues)
            phi->addIncoming(pair.first, pair.second);
        std::set<std::string> mergedMoved;
        std::map<std::string, std::string> mergedPointerBorrowTarget;
        std::map<std::string, std::set<std::string>> mergedActiveBorrowers;
        for(const auto& st : armMovedStates)
            mergedMoved.insert(st.begin(), st.end());
        for(const auto& ptrState : armPointerBorrowStates)
        {
            for(const auto& kv : ptrState)
            {
                if(mergedPointerBorrowTarget.find(kv.first) ==
                   mergedPointerBorrowTarget.end())
                {
                    mergedPointerBorrowTarget[kv.first] = kv.second;
                }
            }
        }
        for(const auto& borrowersState : armActiveBorrowerStates)
        {
            for(const auto& kv : borrowersState)
            {
                auto& dst = mergedActiveBorrowers[kv.first];
                dst.insert(kv.second.begin(), kv.second.end());
            }
        }
        std::map<std::string, std::set<std::string>> mergedAggregateOrigins;
        for(const auto& originsState : armAggregateBorrowOriginStates)
        {
            for(const auto& kv : originsState)
            {
                auto& dst = mergedAggregateOrigins[kv.first];
                dst.insert(kv.second.begin(), kv.second.end());
            }
        }
        movedVariables = std::move(mergedMoved);
        pointerBorrowTarget = std::move(mergedPointerBorrowTarget);
        pointerBorrowParent = armPointerBorrowParents.front();
        for(auto it = pointerBorrowParent.begin();
            it != pointerBorrowParent.end();)
        {
            const bool presentOnEveryArm = std::all_of(
                armPointerBorrowParents.begin() + 1,
                armPointerBorrowParents.end(),
                [&](const auto& state)
                {
                    auto parent = state.find(it->first);
                    return parent != state.end() &&
                           parent->second == it->second;
                });
            if(!presentOnEveryArm)
                it = pointerBorrowParent.erase(it);
            else
                ++it;
        }
        activeBorrowers = std::move(mergedActiveBorrowers);
        aggregateBorrowOrigins = std::move(mergedAggregateOrigins);
        aggregateBorrowPlaces.clear();
        aggregateBorrowFieldPlaces.clear();
        return phi;
    }

    if(!literalArms.empty() && !wildcardArm)
    {
        reportError(node->line, "literal match requires a wildcard arm");
        return nullptr;
    }

    if(literalArms.empty() && wildcardArm)
    {
        return generateExpression(wildcardArm->expression);
    }

    llvm::Type* matchType = matchVal->getType();
    if(matchType->isStructTy())
    {
        reportError(node->line, "literal match expects a scalar value");
        return nullptr;
    }

    auto buildLiteralCompare = [&](llvm::Value* litVal) -> llvm::Value*
    {
        if(!litVal)
            return nullptr;
        llvm::Type* targetType = matchType;
        llvm::Type* litType = litVal->getType();
        if(targetType->isIntegerTy())
        {
            if(!litType->isIntegerTy())
            {
                reportError(
                    node->line,
                    "literal pattern type does not match target");
                return nullptr;
            }
            unsigned dstBits = targetType->getIntegerBitWidth();
            unsigned srcBits = litType->getIntegerBitWidth();
            if(srcBits > dstBits)
                litVal = builder.CreateTrunc(litVal, targetType, "match.lit");
            else if(srcBits < dstBits)
                litVal = builder.CreateSExt(litVal, targetType, "match.lit");
            return builder.CreateICmpEQ(matchVal, litVal, "match.cmp");
        }
        if(targetType->isFloatingPointTy())
        {
            if(litType->isIntegerTy())
                litVal = builder.CreateSIToFP(litVal, targetType, "match.lit");
            else if(litType->isFloatingPointTy() && litType != targetType)
                litVal = builder.CreateFPCast(litVal, targetType, "match.lit");
            else if(!litType->isFloatingPointTy())
            {
                reportError(
                    node->line,
                    "literal pattern type does not match target");
                return nullptr;
            }
            return builder.CreateFCmpOEQ(matchVal, litVal, "match.fcmp");
        }
        if(targetType->isPointerTy())
        {
            if(!litType->isPointerTy())
            {
                reportError(
                    node->line,
                    "literal pattern type does not match target");
                return nullptr;
            }
            return builder.CreateICmpEQ(matchVal, litVal, "match.pcmp");
        }
        reportError(
            node->line,
            "literal match expects numeric or pointer type");
        return nullptr;
    };

    llvm::Function* func = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock* mergeBB =
        llvm::BasicBlock::Create(context, "match.merge", func);
    llvm::BasicBlock* wildcardBB = nullptr;
    if(wildcardArm)
        wildcardBB = llvm::BasicBlock::Create(context, "match.wildcard", func);

    std::vector<std::pair<llvm::Value*, llvm::BasicBlock*>> armValues;
    std::vector<std::set<std::string>> armMovedStates;
    std::vector<std::map<std::string, std::string>> armPointerBorrowStates;
    std::vector<std::map<std::string, std::string>> armPointerBorrowParents;
    std::vector<std::map<std::string, std::set<std::string>>>
        armActiveBorrowerStates;
    std::vector<std::map<std::string, std::set<std::string>>>
        armAggregateBorrowOriginStates;
    std::vector<llvm::BasicBlock*> armBlocks;

    llvm::BasicBlock* nextBB = nullptr;
    for(size_t i = 0; i < literalArms.size(); ++i)
    {
        MatchArmNode* arm = literalArms[i];
        llvm::BasicBlock* armBB =
            llvm::BasicBlock::Create(context, "match.case", func);
        bool isLast = (i + 1 == literalArms.size());
        llvm::BasicBlock* fallBB =
            isLast ? (wildcardBB ? wildcardBB : mergeBB)
                   : llvm::BasicBlock::Create(context, "match.next", func);

        llvm::Value* litVal = generateExpression(arm->pattern->literal);
        llvm::Value* cmp = buildLiteralCompare(litVal);
        if(!cmp)
            return nullptr;
        builder.CreateCondBr(cmp, armBB, fallBB);

        builder.SetInsertPoint(armBB);
        movedVariables = incomingMoved;
        pointerBorrowTarget = incomingPointerBorrowTarget;
        pointerBorrowParent = incomingPointerBorrowParent;
        activeBorrowers = incomingActiveBorrowers;
        aggregateBorrowOrigins = incomingAggregateBorrowOrigins;
        aggregateBorrowPlaces = incomingAggregateBorrowPlaces;
        aggregateBorrowFieldPlaces = incomingAggregateBorrowFieldPlaces;
        activeMutBorrower = incomingActiveMutBorrower;
        llvm::Value* armVal = generateExpression(arm->expression);
        if(!armVal)
            return nullptr;
        llvm::BasicBlock* armEnd = builder.GetInsertBlock();
        if(!mlang::llvm_compat::terminatorOrNull(armEnd))
        {
            armMovedStates.push_back(movedVariables);
            armPointerBorrowStates.push_back(pointerBorrowTarget);
            armPointerBorrowParents.push_back(pointerBorrowParent);
            armActiveBorrowerStates.push_back(activeBorrowers);
            armAggregateBorrowOriginStates.push_back(aggregateBorrowOrigins);
            builder.CreateBr(mergeBB);
            armValues.push_back({armVal, builder.GetInsertBlock()});
        }
        armBlocks.push_back(armBB);
        movedVariables = incomingMoved;
        pointerBorrowTarget = incomingPointerBorrowTarget;
        pointerBorrowParent = incomingPointerBorrowParent;
        activeBorrowers = incomingActiveBorrowers;
        aggregateBorrowOrigins = incomingAggregateBorrowOrigins;
        aggregateBorrowPlaces = incomingAggregateBorrowPlaces;
        aggregateBorrowFieldPlaces = incomingAggregateBorrowFieldPlaces;
        activeMutBorrower = incomingActiveMutBorrower;

        builder.SetInsertPoint(fallBB);
        nextBB = fallBB;
    }

    if(wildcardArm)
    {
        builder.SetInsertPoint(wildcardBB);
        movedVariables = incomingMoved;
        pointerBorrowTarget = incomingPointerBorrowTarget;
        pointerBorrowParent = incomingPointerBorrowParent;
        activeBorrowers = incomingActiveBorrowers;
        aggregateBorrowOrigins = incomingAggregateBorrowOrigins;
        aggregateBorrowPlaces = incomingAggregateBorrowPlaces;
        aggregateBorrowFieldPlaces = incomingAggregateBorrowFieldPlaces;
        activeMutBorrower = incomingActiveMutBorrower;
        llvm::Value* armVal = generateExpression(wildcardArm->expression);
        if(!armVal)
            return nullptr;
        llvm::BasicBlock* wildcardEnd = builder.GetInsertBlock();
        if(!mlang::llvm_compat::terminatorOrNull(wildcardEnd))
        {
            armMovedStates.push_back(movedVariables);
            armPointerBorrowStates.push_back(pointerBorrowTarget);
            armPointerBorrowParents.push_back(pointerBorrowParent);
            armActiveBorrowerStates.push_back(activeBorrowers);
            armAggregateBorrowOriginStates.push_back(aggregateBorrowOrigins);
            builder.CreateBr(mergeBB);
            armValues.push_back({armVal, builder.GetInsertBlock()});
        }
        movedVariables = incomingMoved;
        pointerBorrowTarget = incomingPointerBorrowTarget;
        pointerBorrowParent = incomingPointerBorrowParent;
        activeBorrowers = incomingActiveBorrowers;
        aggregateBorrowOrigins = incomingAggregateBorrowOrigins;
        aggregateBorrowPlaces = incomingAggregateBorrowPlaces;
        aggregateBorrowFieldPlaces = incomingAggregateBorrowFieldPlaces;
        activeMutBorrower = incomingActiveMutBorrower;
    }
    else
    {
        if(nextBB && nextBB != mergeBB)
            builder.SetInsertPoint(nextBB);
    }

    std::vector<llvm::Type*> armTypes;
    if(armValues.empty())
    {
        reportError(node->line, "match expression has no continuing arm");
        return nullptr;
    }
    armTypes.reserve(armValues.size());
    for(const auto& pair : armValues)
        armTypes.push_back(pair.first->getType());

    auto commonTypeFrom =
        [&](const std::vector<llvm::Type*>& types) -> llvm::Type*
    {
        if(types.empty())
            return nullptr;
        llvm::Type* common = types[0];
        bool anyFloat = common->isFloatingPointTy();
        bool anyInt = common->isIntegerTy();
        bool anyPtr = common->isPointerTy();
        bool anyStruct = common->isStructTy();

        unsigned maxIntBits = anyInt ? common->getIntegerBitWidth() : 0;
        bool anyDouble = common->isDoubleTy();

        for(size_t i = 1; i < types.size(); ++i)
        {
            llvm::Type* t = types[i];
            if(t == common)
                continue;
            if(t->isFloatingPointTy())
            {
                anyFloat = true;
                if(t->isDoubleTy())
                    anyDouble = true;
            }
            if(t->isIntegerTy())
            {
                anyInt = true;
                unsigned bits = t->getIntegerBitWidth();
                if(bits > maxIntBits)
                    maxIntBits = bits;
            }
            if(t->isPointerTy())
                anyPtr = true;
            if(t->isStructTy())
                anyStruct = true;
        }

        if(anyStruct)
        {
            for(auto* t : types)
            {
                if(t != types[0])
                    return nullptr;
            }
            return types[0];
        }

        if(anyPtr && !(anyFloat || anyInt))
        {
            for(auto* t : types)
            {
                if(!t->isPointerTy() || t != types[0])
                    return nullptr;
            }
            return types[0];
        }

        if(anyFloat)
            return anyDouble ? llvm::Type::getDoubleTy(context)
                             : llvm::Type::getFloatTy(context);
        if(anyInt)
            return llvm::Type::getIntNTy(context, maxIntBits);

        for(auto* t : types)
        {
            if(t != types[0])
                return nullptr;
        }
        return types[0];
    };

    llvm::Type* commonType = commonTypeFrom(armTypes);
    if(!commonType)
    {
        reportError(node->line, "match arm types do not match");
        return nullptr;
    }
    if(commonType->isVoidTy())
    {
        reportError(node->line, "match arms must return a value");
        return nullptr;
    }

    for(auto& pair : armValues)
    {
        llvm::Value* val = pair.first;
        llvm::BasicBlock* blk = pair.second;
        if(val->getType() == commonType)
            continue;
        llvm::IRBuilder<> castBuilder(
            mlang::llvm_compat::terminatorOrNull(blk));
        llvm::Value* casted = val;
        llvm::Type* src = val->getType();
        if(src->isIntegerTy() && commonType->isIntegerTy())
        {
            unsigned srcBits = src->getIntegerBitWidth();
            unsigned dstBits = commonType->getIntegerBitWidth();
            if(srcBits > dstBits)
                casted =
                    castBuilder.CreateTrunc(val, commonType, "match.trunc");
            else if(srcBits < dstBits)
                casted = castBuilder.CreateSExt(val, commonType, "match.sext");
        }
        else if(src->isIntegerTy() && commonType->isFloatingPointTy())
        {
            casted = castBuilder.CreateSIToFP(val, commonType, "match.sitofp");
        }
        else if(src->isFloatingPointTy() && commonType->isFloatingPointTy())
        {
            casted = castBuilder.CreateFPCast(val, commonType, "match.fpcast");
        }
        pair.first = casted;
    }
    builder.SetInsertPoint(mergeBB);
    llvm::PHINode* phi =
        builder
            .CreatePHI(commonType, (unsigned)armValues.size(), "match.result");
    for(const auto& pair : armValues)
        phi->addIncoming(pair.first, pair.second);
    std::set<std::string> mergedMoved;
    std::map<std::string, std::string> mergedPointerBorrowTarget;
    std::map<std::string, std::set<std::string>> mergedActiveBorrowers;
    for(const auto& st : armMovedStates)
        mergedMoved.insert(st.begin(), st.end());
    for(const auto& ptrState : armPointerBorrowStates)
    {
        for(const auto& kv : ptrState)
        {
            if(mergedPointerBorrowTarget.find(kv.first) ==
               mergedPointerBorrowTarget.end())
            {
                mergedPointerBorrowTarget[kv.first] = kv.second;
            }
        }
    }
    for(const auto& borrowersState : armActiveBorrowerStates)
    {
        for(const auto& kv : borrowersState)
        {
            auto& dst = mergedActiveBorrowers[kv.first];
            dst.insert(kv.second.begin(), kv.second.end());
        }
    }
    std::map<std::string, std::set<std::string>> mergedAggregateOrigins;
    for(const auto& originsState : armAggregateBorrowOriginStates)
    {
        for(const auto& kv : originsState)
        {
            auto& dst = mergedAggregateOrigins[kv.first];
            dst.insert(kv.second.begin(), kv.second.end());
        }
    }
    movedVariables = std::move(mergedMoved);
    pointerBorrowTarget = std::move(mergedPointerBorrowTarget);
    pointerBorrowParent = armPointerBorrowParents.front();
    for(auto it = pointerBorrowParent.begin(); it != pointerBorrowParent.end();)
    {
        const bool presentOnEveryArm = std::all_of(
            armPointerBorrowParents.begin() + 1,
            armPointerBorrowParents.end(),
            [&](const auto& state)
            {
                auto parent = state.find(it->first);
                return parent != state.end() && parent->second == it->second;
            });
        if(!presentOnEveryArm)
            it = pointerBorrowParent.erase(it);
        else
            ++it;
    }
    activeBorrowers = std::move(mergedActiveBorrowers);
    aggregateBorrowOrigins = std::move(mergedAggregateOrigins);
    aggregateBorrowPlaces.clear();
    aggregateBorrowFieldPlaces.clear();
    return phi;
}
