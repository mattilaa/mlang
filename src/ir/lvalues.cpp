#include "ir.h"
#include "ir/common.h"

#include <llvm/Config/llvm-config.h>

using mlang::ir_detail::common::Helpers;

llvm::Value* CodeGenerator::getLValuePointer(ExpressionNode* expr, int line)
{
    if(auto* id = dynamic_cast<IdentifierNode*>(expr))
    {
        if(!validateVariableAccessible(id->name, line, id->col))
            return nullptr;
        auto it = namedValues.find(id->name);
        return it->second;
    }

    if(auto* fieldAccess = dynamic_cast<FieldAccessNode*>(expr))
    {
        llvm::Value* structPtr = nullptr;
        std::string structTypeName;

        if(fieldAccess->object)
        {
            auto [ptr, typeName] =
                getStructPtrAndType(fieldAccess->object, line);
            if(!ptr)
                return nullptr;
            structPtr = ptr;
            structTypeName = typeName;
        }
        else
        {
            if(!validateVariableAccessible(
                   fieldAccess->structName,
                   line,
                   fieldAccess->col))
                return nullptr;
            structPtr = namedValues[fieldAccess->structName];
            if(!structPtr)
            {
                reportError(
                    line,
                    "unknown variable: " + fieldAccess->structName);
                return nullptr;
            }

            auto typeIt = structVariableTypes.find(fieldAccess->structName);
            if(typeIt == structVariableTypes.end())
            {
                reportError(
                    line,
                    "variable '" + fieldAccess->structName +
                        "' is not a struct");
                return nullptr;
            }
            structTypeName = typeIt->second;

            if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(structPtr))
            {
                llvm::Type* allocaType = alloca->getAllocatedType();
                if(allocaType->isPointerTy())
                {
                    structPtr = builder.CreateLoad(
                        allocaType,
                        alloca,
                        fieldAccess->structName + ".ptr");
                }
            }
        }

        auto memberIt = structMembers.find(structTypeName);
        if(memberIt == structMembers.end())
        {
            reportError(line, "unknown struct type: " + structTypeName);
            return nullptr;
        }

        int fieldIndex = -1;
        const auto& members = memberIt->second;
        for(size_t i = 0; i < members.size(); ++i)
        {
            if(members[i].first == fieldAccess->fieldName)
            {
                fieldIndex = static_cast<int>(i);
                break;
            }
        }

        if(fieldIndex < 0)
        {
            reportError(
                line,
                "struct '" + structTypeName + "' has no field named '" +
                    fieldAccess->fieldName + "'");
            return nullptr;
        }
        if(!canAccessStructField(
               structTypeName,
               fieldIndex,
               line,
               fieldAccess->fieldName))
            return nullptr;

        llvm::StructType* structType = getStructType(structTypeName);
        if(!structType)
            return nullptr;

        return builder.CreateStructGEP(
            structType,
            structPtr,
            static_cast<unsigned>(fieldIndex),
            fieldAccess->fieldName + "_ptr");
    }

    if(auto* index = dynamic_cast<IndexExpressionNode*>(expr))
    {
        TypeNode* elementType = nullptr;
        return generateListIndexPointer(index, elementType);
    }

    if(auto* tuple = dynamic_cast<TupleAccessNode*>(expr))
    {
        auto* baseId = dynamic_cast<IdentifierNode*>(tuple->tuple);
        if(!baseId)
        {
            reportError(line, "tuple access requires an identifier");
            return nullptr;
        }
        if(!validateVariableAccessible(baseId->name, line, baseId->col))
            return nullptr;
        auto value = namedValues.find(baseId->name);
        auto elements = tupleElementTypes.find(baseId->name);
        if(value == namedValues.end() || !value->second ||
           elements == tupleElementTypes.end())
        {
            reportError(
                line,
                "cannot access tuple element: '" + baseId->name +
                    "' is not a tuple");
            return nullptr;
        }
        if(tuple->index < 0 ||
           static_cast<size_t>(tuple->index) >= elements->second.size())
        {
            reportError(
                line,
                "tuple index " + std::to_string(tuple->index) +
                    " is out of bounds");
            return nullptr;
        }
        std::vector<llvm::Type*> tupleTypes;
        for(auto* element : elements->second)
        {
            llvm::Type* type = getLLVMTypeFromNode(element);
            if(!type)
                return nullptr;
            tupleTypes.push_back(type);
        }
        llvm::StructType* tupleType =
            llvm::StructType::get(context, tupleTypes);
        return builder.CreateStructGEP(
            tupleType,
            value->second,
            static_cast<unsigned>(tuple->index),
            "tuple.element.ptr");
    }

    if(auto* unary = dynamic_cast<UnaryOpNode*>(expr))
    {
        if(unary->op == UnaryOpNode::OP_DEREF)
        {
            if(!validatePointerDereference(unary->operand, line))
                return nullptr;

            llvm::Value* ptrVal = generateExpression(unary->operand);
            if(!ptrVal)
                return nullptr;
            if(!ptrVal->getType()->isPointerTy())
            {
                reportError(line, "dereference requires a pointer value");
                return nullptr;
            }
            if(!emitRuntimeNullPointerCheck(ptrVal, line))
                return nullptr;
            return ptrVal;
        }
    }

    reportError(line, "address-of operator requires an assignable expression");
    return nullptr;
}

TypeNode* CodeGenerator::getPointerElementType(ExpressionNode* expr, int line)
{
    if(auto* unary = dynamic_cast<UnaryOpNode*>(expr))
    {
        if(unary->op == UnaryOpNode::OP_ADDR)
            return getLValueType(unary->operand, line);
    }

    TypeNode* type = getLValueType(expr, line);
    if(auto* ptrNode = dynamic_cast<PointerTypeNode*>(type))
        return ptrNode->elementType;
    if(auto* reference = dynamic_cast<ReferenceTypeNode*>(type))
        return reference->elementType;

    reportError(line, "dereference requires a pointer value");
    return nullptr;
}

void CodeGenerator::generateAssignment(AssignmentNode* node)
{
    auto kind = variableTypes.find(node->name);
    if(kind != variableTypes.end() && (kind->second == TypeNode::TYPE_REF ||
                                       kind->second == TypeNode::TYPE_REF_MUT))
    {
        TypeNode* target =
            getLValueType(new IdentifierNode(node->name), node->line);
        auto* reference = dynamic_cast<ReferenceTypeNode*>(target);
        auto* address = dynamic_cast<UnaryOpNode*>(node->expression);
        TypeNode* source =
            address ? getLValueType(address->operand, node->line) : nullptr;
        if(!reference || !address ||
           (address->op != UnaryOpNode::OP_ADDR &&
            address->op != UnaryOpNode::OP_ADDR_MUT) ||
           (reference->isMutable && address->op != UnaryOpNode::OP_ADDR_MUT) ||
           !source || typeMangle(source) != typeMangle(reference->elementType))
        {
            reportError(
                node->line,
                "reference assignment requires a matching borrow");
            return;
        }
        for(const auto& parameter : inoutParams)
            if(parameter.second == node->name)
            {
                reportError(
                    node->line,
                    "rebinding a nested reference parameter is not supported");
                return;
            }
    }
    // Check if trying to assign to a constant (let) variable
    if(constantVariables.find(node->name) != constantVariables.end())
    {
        reportError(
            node->line,
            "cannot assign to constant variable '" + node->name +
                "' (declared with 'let')");
        return;
    }

    llvm::Value* variable = namedValues[node->name];
    if(!variable)
    {
        reportError(node->line, "unknown variable: '" + node->name + "'");
        return;
    }

    if(auto* sourceId = dynamic_cast<IdentifierNode*>(node->expression))
    {
        auto targetRuntime = runtimeClosureVariables.find(node->name);
        auto sourceRuntime = runtimeClosureVariables.find(sourceId->name);
        auto targetClosure = closureVariables.find(node->name);
        auto sourceClosure = closureVariables.find(sourceId->name);
        if(targetRuntime != runtimeClosureVariables.end() &&
           sourceRuntime != runtimeClosureVariables.end() &&
           targetClosure != closureVariables.end() &&
           sourceClosure != closureVariables.end() &&
           targetRuntime->second == targetClosure->second &&
           sourceRuntime->second == sourceClosure->second)
        {
            auto borrowers = activeBorrowers.find(node->name);
            if(borrowers != activeBorrowers.end())
            {
                for(const auto& borrower : borrowers->second)
                {
                    if(borrower != node->name)
                    {
                        reportError(
                            node->line,
                            "cannot assign to closure '" + node->name +
                                "' while borrowed by '" + borrower + "'");
                        return;
                    }
                }
            }

            ClosureNode* targetNode = targetClosure->second;
            ClosureNode* sourceNode = sourceClosure->second;
            const size_t targetCount =
                targetNode->parameters
                    ? targetNode->parameters->parameters.size()
                    : 0;
            const size_t sourceCount =
                sourceNode->parameters
                    ? sourceNode->parameters->parameters.size()
                    : 0;
            bool sameSignature = targetCount == sourceCount;
            for(size_t i = 0; sameSignature && i < targetCount; ++i)
            {
                auto* targetParam = targetNode->parameters->parameters[i];
                auto* sourceParam = sourceNode->parameters->parameters[i];
                sameSignature = targetParam && sourceParam &&
                                typeMangle(targetParam->type) ==
                                    typeMangle(sourceParam->type);
            }
            auto targetReturn = runtimeClosureReturnTypes.find(node->name);
            auto sourceReturn = runtimeClosureReturnTypes.find(sourceId->name);
            sameSignature = sameSignature &&
                            targetReturn != runtimeClosureReturnTypes.end() &&
                            sourceReturn != runtimeClosureReturnTypes.end() &&
                            typeMangle(targetReturn->second) ==
                                typeMangle(sourceReturn->second);
            if(!sameSignature)
            {
                reportError(
                    node->line,
                    "cannot assign closure with a different "
                    "signature to '" +
                        node->name + "'");
                return;
            }

            auto sourceSlotIt = namedValues.find(sourceId->name);
            auto* targetSlot = llvm::dyn_cast<llvm::AllocaInst>(variable);
            auto* sourceSlot =
                sourceSlotIt == namedValues.end()
                    ? nullptr
                    : llvm::dyn_cast<llvm::AllocaInst>(sourceSlotIt->second);
            if(!targetSlot || !sourceSlot ||
               targetSlot->getAllocatedType() != sourceSlot->getAllocatedType())
            {
                reportError(
                    node->line,
                    "runtime closure assignment requires compatible "
                    "local closure slots");
                return;
            }

            auto sourceOwners = runtimeClosureBorrowOwners.find(sourceId->name);
            if(sourceOwners != runtimeClosureBorrowOwners.end())
            {
                for(const auto& owner : sourceOwners->second)
                {
                    auto targetDepth = variableScopeDepth.find(node->name);
                    auto ownerDepth = variableScopeDepth.find(owner);
                    if(targetDepth != variableScopeDepth.end() &&
                       ownerDepth != variableScopeDepth.end() &&
                       targetDepth->second < ownerDepth->second)
                    {
                        reportError(
                            node->line,
                            "cannot assign closure '" + sourceId->name +
                                "' to longer-lived '" + node->name +
                                "'; it borrows local '" + owner + "'");
                        return;
                    }
                    if(activeMutBorrower.find(owner) != activeMutBorrower.end())
                    {
                        reportError(
                            node->line,
                            "cannot assign closure '" + sourceId->name +
                                "' while capture '" + owner +
                                "' is mutably borrowed");
                        return;
                    }
                }
            }

            releaseRuntimeClosureBorrows(node->name);
            llvm::Value* closureValue = builder.CreateLoad(
                sourceSlot->getAllocatedType(),
                sourceSlot,
                node->name + ".closure.assign.value");
            builder.CreateStore(closureValue, targetSlot);
            closureVariables[node->name] = sourceNode;
            runtimeClosureVariables[node->name] = sourceRuntime->second;
            runtimeClosureReturnTypes[node->name] = sourceReturn->second;
            auto& targetOwners = runtimeClosureBorrowOwners[node->name];
            targetOwners.clear();
            if(sourceOwners != runtimeClosureBorrowOwners.end())
            {
                targetOwners = sourceOwners->second;
                for(const auto& owner : targetOwners)
                    activeBorrowers[owner].insert(node->name);
            }
            return;
        }
    }

    if(auto* inlineClosure = dynamic_cast<ClosureNode*>(node->expression))
    {
        auto callableType = functionTypeVariables.find(node->name);
        if(callableType != functionTypeVariables.end())
        {
            FunctionTypeNode* expectedCallableType = callableType->second;
            auto borrowers = activeBorrowers.find(node->name);
            if(borrowers != activeBorrowers.end())
            {
                for(const auto& borrower : borrowers->second)
                {
                    if(borrower != node->name)
                    {
                        reportError(
                            node->line,
                            "cannot assign to callable '" + node->name +
                                "' while borrowed by '" + borrower + "'");
                        return;
                    }
                }
            }

            auto* contextual = contextualizeClosure(
                inlineClosure,
                dynamic_cast<FunctionTypeNode*>(expectedCallableType));
            if(!contextual)
                return;
            auto* expectedFunction =
                dynamic_cast<FunctionTypeNode*>(expectedCallableType);
            std::vector<std::pair<std::string, TypeNode*>> captures;
            TypeNode* closureReturnType = nullptr;
            if(!expectedFunction || !getRuntimeClosureCaptures(
                                        contextual,
                                        captures,
                                        closureReturnType))
                return;
            if(!closureReturnType || !expectedFunction->returnType ||
               typeMangle(closureReturnType) !=
                   typeMangle(expectedFunction->returnType))
            {
                reportError(
                    node->line,
                    "assigned closure return type does not match "
                    "callable type of '" +
                        node->name + "'");
                return;
            }
            auto targetDepth = variableScopeDepth.find(node->name);
            for(const auto& capture : captures)
            {
                auto captureDepth = variableScopeDepth.find(capture.first);
                if(targetDepth != variableScopeDepth.end() &&
                   captureDepth != variableScopeDepth.end() &&
                   targetDepth->second < captureDepth->second)
                {
                    reportError(
                        node->line,
                        "cannot assign closure borrowing local '" +
                            capture.first + "' to longer-lived '" + node->name +
                            "'");
                    return;
                }
            }
            releaseRuntimeClosureBorrows(node->name);
            closureVariables[node->name] = contextual;
            if(!tryGenerateRuntimeClosureValue(
                   node->name,
                   contextual,
                   node->line,
                   expectedCallableType))
                return;
            auto actual = functionTypeVariables.find(node->name);
            if(actual == functionTypeVariables.end() ||
               typeMangle(actual->second) != typeMangle(expectedCallableType))
            {
                reportError(
                    node->line,
                    "assigned closure does not match callable type of '" +
                        node->name + "'");
                return;
            }
            functionTypeVariables[node->name] = expectedCallableType;
            functionItemVariables[node->name] = {};
            return;
        }
    }

    std::unique_ptr<TypeNode> expectedSemanticType;
    auto callableTypeIt = functionTypeVariables.find(node->name);
    if(callableTypeIt != functionTypeVariables.end())
    {
        expectedSemanticType.reset(cloneTypeNode(callableTypeIt->second));
    }
    auto listTypeIt = listElementTypes.find(node->name);
    if(!expectedSemanticType && listTypeIt != listElementTypes.end())
    {
        expectedSemanticType =
            std::make_unique<GenericListTypeNode>(listTypeIt->second);
    }
    else if(!expectedSemanticType)
    {
        auto mapTypeIt = mapKeyValueTypes.find(node->name);
        if(mapTypeIt != mapKeyValueTypes.end())
        {
            expectedSemanticType = std::make_unique<
                MapTypeNode>(mapTypeIt->second.first, mapTypeIt->second.second);
        }
    }

    llvm::Value* value =
        generateExpression(node->expression, expectedSemanticType.get());
    if(!value)
        return;

    auto borIt = activeBorrowers.find(node->name);
    if(borIt != activeBorrowers.end() && !borIt->second.empty())
    {
        std::string by = *borIt->second.begin();
        reportError(
            node->line,
            "cannot assign to '" + node->name + "' while borrowed by '" + by +
                "'");
        return;
    }
    auto mutBorIt = activeMutBorrower.find(node->name);
    if(mutBorIt != activeMutBorrower.end())
    {
        reportError(
            node->line,
            "cannot assign to '" + node->name +
                "' directly while mutably borrowed by '" + mutBorIt->second +
                "'");
        return;
    }
    consumeMoveFromExpression(
        node->expression,
        node->line,
        "assigning to '" + node->name + "'");

    llvm::Type* targetType = nullptr;
    llvm::AllocaInst* targetAlloca = llvm::dyn_cast<llvm::AllocaInst>(variable);
    llvm::GlobalVariable* targetGlobal =
        llvm::dyn_cast<llvm::GlobalVariable>(variable);
    if(targetAlloca)
        targetType = targetAlloca->getAllocatedType();
    else if(targetGlobal)
        targetType = targetGlobal->getValueType();
    else if(closureCaptureReferenceAliases.count(node->name))
        targetType = getLLVMTypeFromNode(
            getLValueType(new IdentifierNode(node->name), node->line));
    else
    {
        reportError(
            node->line,
            "assignment target is not addressable: '" + node->name + "'");
        return;
    }

    llvm::Type* valueType = value->getType();

    // Convert value to target type if necessary
    if(valueType != targetType)
    {
        bool isEnumAssignment =
            enumVariableTypes.find(node->name) != enumVariableTypes.end();
        TypeNode::TypeKind enumBaseKind = TypeNode::TYPE_I32;
        if(isEnumAssignment)
        {
            std::string enumName =
                resolveVisibleEnumName(enumVariableTypes[node->name]);
            auto baseIt = enumBaseTypes.find(enumName);
            if(baseIt != enumBaseTypes.end())
                enumBaseKind = baseIt->second;
        }

        if(isEnumAssignment && Helpers::isEnumStringType(enumBaseKind) &&
           valueType->isPointerTy() && targetType->isPointerTy())
        {
            value = builder.CreateBitCast(value, targetType, "enum.assign.ptr");
        }
        else if(valueType->isIntegerTy() && targetType->isIntegerTy())
        {
            unsigned valueBits = valueType->getIntegerBitWidth();
            unsigned targetBits = targetType->getIntegerBitWidth();
            if(valueBits > targetBits)
            {
                value = builder.CreateTrunc(value, targetType, "trunc");
            }
            else if(valueBits < targetBits)
            {
                value = builder.CreateSExt(value, targetType, "sext");
            }
        }
        else if(valueType->isIntegerTy() && targetType->isFloatingPointTy())
        {
            value = integerToFloatingPoint(
                value,
                targetType,
                node->expression,
                node->line,
                "sitofp");
        }
        else if(valueType->isFloatingPointTy() && targetType->isIntegerTy())
        {
            value = builder.CreateFPToSI(value, targetType, "fptosi");
        }
        else if(
            valueType->isFloatingPointTy() && targetType->isFloatingPointTy())
        {
            value = builder.CreateFPCast(value, targetType, "fpcast");
        }
        else
        {
            reportError(
                node->line,
                (isEnumAssignment && Helpers::isEnumStringType(enumBaseKind))
                    ? "string-backed enum assignment requires str8 value"
                    : "type mismatch in assignment to variable '" + node->name +
                          "'");
            return;
        }
    }

    if(targetGlobal && !validateNoEscapingBorrow(
                           node->expression,
                           node->line,
                           "store in global/static '" + node->name + "'"))
        return;

    value = applyStructCopySemantics(value);

    // Replacing an initialized cleanup-bearing value ends its current
    // lifetime before the new value is stored. The RHS is evaluated first, so
    // a move from this same variable has already cleared its drop flag.
    for(auto scope = cleanupScopes.rbegin(); scope != cleanupScopes.rend();
        ++scope)
    {
        auto cleanup = std::find_if(
            scope->rbegin(),
            scope->rend(),
            [&](const ScopeCleanup& action)
            { return action.varName == node->name; });
        if(cleanup != scope->rend())
        {
            emitScopeCleanup(*cleanup, "assign");
            break;
        }
    }

    builder.CreateStore(value, variable);
    setActiveDropFlag(node->name, true);
    clearMovedVariable(node->name);
    if(functionTypeVariables.count(node->name) != 0)
    {
        if(auto* functionItem = dynamic_cast<IdentifierNode*>(node->expression))
        {
            auto copied = functionItemVariables.find(functionItem->name);
            if(copied != functionItemVariables.end())
                functionItemVariables[node->name] = copied->second;
            else
            {
                std::string target = resolveFunctionItemTarget(
                    functionItem,
                    functionTypeVariables[node->name]);
                functionItemVariables[node->name] =
                    target.empty() ? std::set<std::string>{}
                                   : std::set<std::string>{std::move(target)};
            }
        }
        else
            functionItemVariables[node->name] = {};
    }
    if(targetType->isPointerTy())
    {
        {
            auto* _borrow_unary = dynamic_cast<UnaryOpNode*>(node->expression);
            bool _is_mut_borrow =
                _borrow_unary && _borrow_unary->op == UnaryOpNode::OP_ADDR_MUT;
            registerPointerBorrow(
                node->name,
                node->expression,
                node->line,
                _is_mut_borrow);
        }
        if(auto knownNull = pointerExpressionKnownNull(node->expression))
            pointerKnownNull[node->name] = *knownNull;
        else
            pointerKnownNull.erase(node->name);
    }
    else
    {
        clearPointerBorrow(node->name);
        pointerKnownNull.erase(node->name);
    }
}

void CodeGenerator::generateFieldAssignment(FieldAssignmentNode* node)
{
    auto retainAggregateStoreOrigins = [&](const std::string& owner)
    {
        if(owner.empty())
            return;
        std::set<std::string> previousOrigins;
        auto previous = aggregateBorrowOrigins.find(owner);
        if(previous != aggregateBorrowOrigins.end())
            previousOrigins = previous->second;
        std::map<std::string, std::set<std::string>> previousPlaces;
        auto previousPlaceInfo = aggregateBorrowPlaces.find(owner);
        if(previousPlaceInfo != aggregateBorrowPlaces.end())
            previousPlaces = previousPlaceInfo->second;
        const auto previousPlacesBeforeFieldUpdate = previousPlaces;
        std::map<std::string, std::map<std::string, std::set<std::string>>>
            previousFieldPlaces;
        auto previousFieldInfo = aggregateBorrowFieldPlaces.find(owner);
        if(previousFieldInfo != aggregateBorrowFieldPlaces.end())
            previousFieldPlaces = previousFieldInfo->second;
        std::string destinationPath;
        const std::string targetPlace =
            node->target ? resolveBorrowPlaceFromLValue(node->target)
                         : owner + "." + node->fieldName;
        if(targetPlace.size() > owner.size() &&
           targetPlace.compare(0, owner.size(), owner) == 0 &&
           (targetPlace[owner.size()] == '.' ||
            targetPlace[owner.size()] == '['))
        {
            destinationPath = targetPlace.substr(owner.size());
            if(destinationPath.front() == '.')
                destinationPath.erase(0, 1);
        }
        auto fieldIsReplaced = [&](const std::string& fieldPath)
        {
            if(destinationPath.empty())
                return false;
            // Overlap is not enough: an unknown/dynamic index may overwrite
            // one of several slots, but cannot prove that any one prior slot
            // was removed. Prune only a definite path or a whole subtree.
            if(destinationPath.find("[*]") != std::string::npos)
                return false;
            if(fieldPath == destinationPath)
                return true;
            return fieldPath.size() > destinationPath.size() &&
                   fieldPath.compare(
                       0,
                       destinationPath.size(),
                       destinationPath) == 0 &&
                   (fieldPath[destinationPath.size()] == '.' ||
                    fieldPath[destinationPath.size()] == '[');
        };
        std::set<std::string> ownersWithPreciseFields;
        for(const auto& field : previousFieldPlaces)
            for(const auto& source : field.second)
                ownersWithPreciseFields.insert(source.first);
        for(auto field = previousFieldPlaces.begin();
            field != previousFieldPlaces.end();)
            if(fieldIsReplaced(field->first))
                field = previousFieldPlaces.erase(field);
            else
                ++field;
        for(const auto& sourceOwner : ownersWithPreciseFields)
        {
            std::set<std::string> retainedPlaces;
            for(const auto& field : previousFieldPlaces)
            {
                auto source = field.second.find(sourceOwner);
                if(source != field.second.end())
                    retainedPlaces
                        .insert(source->second.begin(), source->second.end());
            }
            if(retainedPlaces.empty())
            {
                previousOrigins.erase(sourceOwner);
                previousPlaces.erase(sourceOwner);
            }
            else
            {
                previousOrigins.insert(sourceOwner);
                previousPlaces[sourceOwner] = std::move(retainedPlaces);
            }
        }
        const bool hadExclusiveBorrow = isMutBorrower(owner);
        std::string previousExclusiveOwner;
        std::string previousExclusivePlace;
        std::vector<std::string> previousExclusiveKeys;
        std::vector<std::pair<std::string, std::string>>
            previousExclusivePlaces;
        if(hadExclusiveBorrow)
        {
            auto target = pointerBorrowTarget.find(owner);
            if(target != pointerBorrowTarget.end())
                previousExclusiveOwner = target->second;
            auto place = pointerBorrowPlace.find(owner);
            if(place != pointerBorrowPlace.end())
                previousExclusivePlace = place->second;
            for(const auto& active : activeMutBorrower)
                if(active.second == owner)
                    previousExclusiveKeys.push_back(active.first);

            auto sharedFields = aggregateBorrowFieldPlaces.find(owner);
            // Exclusive borrows currently have aggregate-place metadata but
            // no per-field map. Keep using the unfiltered snapshot here so a
            // field update cannot accidentally release one.
            for(const auto& byOwner : previousPlacesBeforeFieldUpdate)
                for(const auto& sourcePlace : byOwner.second)
                {
                    bool isShared = false;
                    if(sharedFields != aggregateBorrowFieldPlaces.end())
                        for(const auto& field : sharedFields->second)
                        {
                            auto fieldOwner = field.second.find(byOwner.first);
                            if(fieldOwner != field.second.end() &&
                               fieldOwner->second.count(sourcePlace) != 0)
                            {
                                isShared = true;
                                break;
                            }
                        }
                    if(!isShared)
                        previousExclusivePlaces
                            .emplace_back(byOwner.first, sourcePlace);
                }
        }

        trackAggregateBorrowOrigins(owner, node->expression, destinationPath);
        if(!mergeAggregateBorrowStateAfterUpdate(
               owner,
               previousOrigins,
               previousPlaces,
               previousExclusivePlaces,
               previousExclusiveKeys,
               previousExclusiveOwner,
               previousExclusivePlace,
               node->line))
            return;
        auto mergedFieldPlaces = std::move(previousFieldPlaces);
        auto updatedFieldInfo = aggregateBorrowFieldPlaces.find(owner);
        if(updatedFieldInfo != aggregateBorrowFieldPlaces.end())
            for(const auto& field : updatedFieldInfo->second)
                for(const auto& source : field.second)
                {
                    auto& places = mergedFieldPlaces[field.first][source.first];
                    places.insert(source.second.begin(), source.second.end());
                }
        if(mergedFieldPlaces.empty())
            aggregateBorrowFieldPlaces.erase(owner);
        else
            aggregateBorrowFieldPlaces[owner] = std::move(mergedFieldPlaces);
        auto currentOrigins = aggregateBorrowOrigins.find(owner);
        if(currentOrigins == aggregateBorrowOrigins.end() ||
           currentOrigins->second.empty())
        {
            if(currentOrigins != aggregateBorrowOrigins.end())
                aggregateBorrowOrigins.erase(currentOrigins);
            auto currentPlaces = aggregateBorrowPlaces.find(owner);
            if(currentPlaces != aggregateBorrowPlaces.end() &&
               currentPlaces->second.empty())
                aggregateBorrowPlaces.erase(currentPlaces);
        }
    };

    if(auto* tupleTarget = dynamic_cast<TupleAccessNode*>(node->target))
    {
        const std::string owner = resolveBorrowOwnerFromLValue(tupleTarget);
        const std::string targetPlace =
            resolveBorrowPlaceFromLValue(tupleTarget);
        if(owner.empty() || targetPlace.empty())
        {
            reportError(node->line, "invalid tuple assignment target");
            return;
        }
        if(constantVariables.count(owner) != 0)
        {
            reportError(
                node->line,
                "cannot mutate tuple '" + owner +
                    "' because it is immutable; use var or &mut");
            return;
        }

        auto rejectOverlappingBorrow = [&](const std::string& borrower)
        {
            if(!borrowerPlaceOverlaps(borrower, owner, targetPlace))
                return false;
            reportError(
                node->line,
                "cannot assign to tuple element of '" + owner +
                    "' while borrowed by '" + borrower + "'");
            return true;
        };
        auto sharedBorrowers = activeBorrowers.find(owner);
        if(sharedBorrowers != activeBorrowers.end())
            for(const auto& borrower : sharedBorrowers->second)
                if(rejectOverlappingBorrow(borrower))
                    return;
        for(const auto& mutableBorrow : activeMutBorrower)
        {
            if(rejectOverlappingBorrow(mutableBorrow.second))
                return;
        }

        auto tupleElements = tupleElementTypes.find(owner);
        if(tupleElements == tupleElementTypes.end() || tupleTarget->index < 0 ||
           static_cast<size_t>(tupleTarget->index) >=
               tupleElements->second.size())
        {
            reportError(node->line, "invalid tuple assignment index");
            return;
        }
        llvm::Value* targetPtr = getLValuePointer(tupleTarget, node->line);
        TypeNode* targetNode = tupleElements->second[tupleTarget->index];
        llvm::Type* targetType =
            targetNode ? getLLVMTypeFromNode(targetNode) : nullptr;
        llvm::Value* value =
            targetNode ? generateExpression(node->expression, targetNode)
                       : nullptr;
        if(!targetPtr || !targetType || !value)
            return;
        if(value->getType() != targetType)
        {
            if(value->getType()->isIntegerTy() && targetType->isIntegerTy())
                value = builder.CreateSExtOrTrunc(
                    value,
                    targetType,
                    "tuple.assign.int");
            else if(
                value->getType()->isFloatingPointTy() &&
                targetType->isFloatingPointTy())
                value =
                    builder
                        .CreateFPCast(value, targetType, "tuple.assign.float");
            else
            {
                reportError(node->line, "type mismatch in tuple assignment");
                return;
            }
        }
        consumeMoveFromExpression(
            node->expression,
            node->line,
            "assigning tuple element");
        builder.CreateStore(applyStructCopySemantics(value), targetPtr);
        clearMovedVariable(targetPlace);
        retainAggregateStoreOrigins(owner);
        return;
    }

    if(auto* indexTarget = dynamic_cast<IndexExpressionNode*>(node->target))
    {
        if(dynamic_cast<PointerTypeNode*>(
               getLValueType(indexTarget->base, node->line)))
        {
            BinaryOpNode address(
                BinaryOpNode::OP_PLUS,
                indexTarget->base,
                indexTarget->index);
            address.line = node->line;
            DerefAssignmentNode assignment(&address, node->expression);
            assignment.line = node->line;
            generateDerefAssignment(&assignment);
            return;
        }
        ExpressionNode* root = indexTarget;
        while(auto* index = dynamic_cast<IndexExpressionNode*>(root))
            root = index->base;
        auto* rootIdentifier = dynamic_cast<IdentifierNode*>(root);
        IdentifierNode fixedRoot(resolveBorrowOwnerFromLValue(root));
        const bool fixedTarget =
            dynamic_cast<FixedArrayTypeNode*>(
                getLValueType(indexTarget->base, node->line)) != nullptr;
        if(!rootIdentifier && fixedTarget && namedValues.count(fixedRoot.name))
            rootIdentifier = &fixedRoot;
        if(!rootIdentifier)
        {
            reportError(
                node->line,
                "mutable multiarray assignment requires a named "
                "multiarray root");
            return;
        }

        auto mutability = multiarrayMutability.find(rootIdentifier->name);
        const bool isMultiarray = mutability != multiarrayMutability.end();
        const bool isMutableListLike =
            !isMultiarray &&
            (fixedTarget || listElementTypes.find(rootIdentifier->name) !=
                                listElementTypes.end());
        if((isMultiarray && !mutability->second) ||
           (!isMultiarray && !isMutableListLike))
        {
            reportError(
                node->line,
                isMultiarray ? "indexed assignment requires mutmultiarray; '" +
                                   rootIdentifier->name + "' is immutable"
                             : "indexed assignment requires a mutable list or "
                               "array; '" +
                                   rootIdentifier->name + "' is not mutable");
            return;
        }
        if(constantVariables.count(rootIdentifier->name) != 0)
        {
            reportError(
                node->line,
                "cannot mutate indexed container '" + rootIdentifier->name +
                    "' because it is immutable; use var or &mut");
            return;
        }
        const std::string targetPlace =
            resolveBorrowPlaceFromLValue(indexTarget);
        const std::string ownerName = rootIdentifier->name;
        auto sharedBorrowers = activeBorrowers.find(ownerName);
        if(sharedBorrowers != activeBorrowers.end())
        {
            for(const auto& borrower : sharedBorrowers->second)
            {
                if(borrowerPlaceOverlaps(borrower, ownerName, targetPlace))
                {
                    reportError(
                        node->line,
                        "cannot mutate indexed element of '" + ownerName +
                            "' while borrowed by '" + borrower + "'");
                    return;
                }
            }
        }
        for(const auto& mutableBorrow : activeMutBorrower)
        {
            if(borrowerPlaceOverlaps(
                   mutableBorrow.second,
                   ownerName,
                   targetPlace))
            {
                reportError(
                    node->line,
                    "cannot mutate indexed element of '" + ownerName +
                        "' while borrowed by '" + mutableBorrow.second + "'");
                return;
            }
        }

        TypeNode* elementTypeNode = nullptr;
        llvm::Value* elementPointer =
            generateListIndexPointer(indexTarget, elementTypeNode);
        if(!elementPointer || !elementTypeNode)
            return;

        llvm::Type* targetType = getLLVMTypeFromNode(elementTypeNode);
        llvm::Value* value = generateExpression(node->expression);
        if(!targetType || !value)
            return;

        if(value->getType() != targetType)
        {
            if(value->getType()->isIntegerTy() && targetType->isIntegerTy())
                value = builder.CreateSExtOrTrunc(
                    value,
                    targetType,
                    "index.assign.int");
            else if(
                value->getType()->isFloatingPointTy() &&
                targetType->isFloatingPointTy())
                value =
                    builder
                        .CreateFPCast(value, targetType, "index.assign.float");
            else if(
                value->getType()->isIntegerTy() &&
                targetType->isFloatingPointTy())
                value = integerToFloatingPoint(
                    value,
                    targetType,
                    node->expression,
                    node->line,
                    "index.assign.sitofp");
            else if(
                value->getType()->isFloatingPointTy() &&
                targetType->isIntegerTy())
                value =
                    builder
                        .CreateFPToSI(value, targetType, "index.assign.fptosi");
            else
            {
                reportError(
                    node->line,
                    "type mismatch in mutable multiarray assignment");
                return;
            }
        }

        consumeMoveFromExpression(
            node->expression,
            node->line,
            "assigning mutable multiarray element");
        builder.CreateStore(value, elementPointer);
        clearMovedVariable(targetPlace);
        retainAggregateStoreOrigins(ownerName);
        return;
    }

    llvm::Value* structPtr;
    std::string structTypeName;
    std::string fieldName;
    std::string ownerName;
    std::string targetPlace;
    bool targetGlobalStorage = false;

    std::function<bool(ExpressionNode*)> isGlobalBackedStructExpr =
        [&](ExpressionNode* expr) -> bool
    {
        if(!expr)
            return false;
        if(auto* id = dynamic_cast<IdentifierNode*>(expr))
        {
            auto it = namedValues.find(id->name);
            return it != namedValues.end() &&
                   llvm::isa<llvm::GlobalVariable>(it->second);
        }
        if(auto* field = dynamic_cast<FieldAccessNode*>(expr))
        {
            if(field->object)
                return isGlobalBackedStructExpr(field->object);
            auto it = namedValues.find(field->structName);
            return it != namedValues.end() &&
                   llvm::isa<llvm::GlobalVariable>(it->second);
        }
        return false;
    };

    // Handle chained assignment (a.b.c = x) vs simple assignment (a.b = x)
    if(node->target)
    {
        // Chained assignment: target is a FieldAccessNode representing the full
        // path
        auto* fieldAccess = dynamic_cast<FieldAccessNode*>(node->target);
        if(!fieldAccess)
        {
            reportError(node->line, "invalid assignment target");
            return;
        }

        fieldName = fieldAccess->fieldName;
        ownerName = resolveBorrowOwnerFromLValue(fieldAccess);
        targetPlace = resolveBorrowPlaceFromLValue(fieldAccess);

        // Get the struct pointer for the object part (everything except the
        // last field)
        if(fieldAccess->object)
        {
            auto [ptr, typeName] =
                getStructPtrAndType(fieldAccess->object, node->line);
            if(!ptr)
                return;
            structPtr = ptr;
            structTypeName = typeName;
            targetGlobalStorage = isGlobalBackedStructExpr(fieldAccess->object);
        }
        else
        {
            // Simple case within chained: the target is like "a.b", so get "a"
            structPtr = namedValues[fieldAccess->structName];
            if(!structPtr)
            {
                reportError(
                    node->line,
                    "unknown variable: " + fieldAccess->structName);
                return;
            }

            auto typeIt = structVariableTypes.find(fieldAccess->structName);
            if(typeIt == structVariableTypes.end())
            {
                reportError(
                    node->line,
                    "variable '" + fieldAccess->structName +
                        "' is not a struct");
                return;
            }
            structTypeName = typeIt->second;
            targetGlobalStorage = llvm::isa<llvm::GlobalVariable>(structPtr);

            // Handle self pointer
            if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(structPtr))
            {
                llvm::Type* allocaType = alloca->getAllocatedType();
                if(allocaType->isPointerTy())
                {
                    structPtr = builder.CreateLoad(
                        allocaType,
                        alloca,
                        fieldAccess->structName + ".ptr");
                }
            }
        }
    }
    else
    {
        // Simple assignment: a.b = x
        fieldName = node->fieldName;
        ownerName = node->structName;
        targetPlace = ownerName + "." + fieldName;

        structPtr = namedValues[node->structName];
        if(!structPtr)
        {
            reportError(node->line, "unknown variable: " + node->structName);
            return;
        }

        auto typeIt = structVariableTypes.find(node->structName);
        if(typeIt == structVariableTypes.end())
        {
            reportError(
                node->line,
                "variable '" + node->structName + "' is not a struct");
            return;
        }
        structTypeName = typeIt->second;
        targetGlobalStorage = llvm::isa<llvm::GlobalVariable>(structPtr);

        // Handle self pointer
        if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(structPtr))
        {
            llvm::Type* allocaType = alloca->getAllocatedType();
            if(allocaType->isPointerTy())
            {
                structPtr = builder.CreateLoad(
                    allocaType,
                    alloca,
                    node->structName + ".ptr");
            }
        }
    }

    if(!ownerName.empty() && immutableReferenceVariables.count(ownerName) != 0)
    {
        reportError(
            node->line,
            "cannot mutate through immutable reference '" + ownerName + "'");
        return;
    }

    if(!ownerName.empty())
    {
        std::set<std::string> allowedBorrowers;
        if(node->target)
        {
            std::function<void(ExpressionNode*)> collectAllowedBorrowers =
                [&](ExpressionNode* expr) -> void
            {
                if(!expr)
                    return;

                if(auto* unary = dynamic_cast<UnaryOpNode*>(expr))
                {
                    if(unary->op == UnaryOpNode::OP_DEREF)
                    {
                        if(auto* pid =
                               dynamic_cast<IdentifierNode*>(unary->operand))
                        {
                            auto pit = pointerBorrowTarget.find(pid->name);
                            if(pit != pointerBorrowTarget.end() &&
                               pit->second == ownerName)
                                allowedBorrowers.insert(pid->name);
                        }
                    }
                    collectAllowedBorrowers(unary->operand);
                    return;
                }

                if(auto* field = dynamic_cast<FieldAccessNode*>(expr))
                {
                    collectAllowedBorrowers(field->object);
                    return;
                }

                if(auto* index = dynamic_cast<IndexExpressionNode*>(expr))
                {
                    collectAllowedBorrowers(index->base);
                    collectAllowedBorrowers(index->index);
                    return;
                }

                if(auto* tuple = dynamic_cast<TupleAccessNode*>(expr))
                    collectAllowedBorrowers(tuple->tuple);
            };
            collectAllowedBorrowers(node->target);
        }
        auto borIt = activeBorrowers.find(ownerName);
        if(borIt != activeBorrowers.end() && !borIt->second.empty())
        {
            for(const auto& by : borIt->second)
            {
                if(allowedBorrowers.find(by) == allowedBorrowers.end() &&
                   borrowerPlaceOverlaps(by, ownerName, targetPlace))
                {
                    reportError(
                        node->line,
                        "cannot assign to field of '" + ownerName +
                            "' while borrowed by '" + by + "'");
                    return;
                }
            }
        }

        for(const auto& mutBorrow : activeMutBorrower)
        {
            if(allowedBorrowers.find(mutBorrow.second) !=
                   allowedBorrowers.end() ||
               !borrowerPlaceOverlaps(mutBorrow.second, ownerName, targetPlace))
                continue;
            reportError(
                node->line,
                "cannot assign to field of '" + ownerName +
                    "' while borrowed by '" + mutBorrow.second + "'");
            return;
        }
    }

    // Get struct member info
    auto memberIt = structMembers.find(structTypeName);
    if(memberIt == structMembers.end())
    {
        reportError(node->line, "unknown struct type: " + structTypeName);
        return;
    }

    // Find field index
    int fieldIndex = -1;
    TypeNode* fieldType = nullptr;
    const auto& members = memberIt->second;
    for(size_t i = 0; i < members.size(); ++i)
    {
        if(members[i].first == fieldName)
        {
            fieldIndex = static_cast<int>(i);
            fieldType = members[i].second;
            break;
        }
    }

    if(fieldIndex < 0)
    {
        reportError(
            node->line,
            "struct '" + structTypeName + "' has no field named '" + fieldName +
                "'");
        return;
    }
    if(!canAccessStructField(structTypeName, fieldIndex, node->line, fieldName))
        return;

    // Get struct type
    llvm::StructType* structType = getStructType(structTypeName);
    if(!structType)
        return;

    // Convert value if needed
    llvm::Type* targetType = getLLVMTypeFromNode(fieldType);
    llvm::Value* value = nullptr;
    if(auto* traitObj = dynamic_cast<TraitObjectTypeNode*>(fieldType))
    {
        TypeNode* exprType = getLValueType(node->expression, node->line);
        if(dynamic_cast<TraitObjectTypeNode*>(exprType))
        {
            value = generateExpression(node->expression);
            value = coerceTraitObjectValue(value, targetType, node->line);
        }
        else if(exprType)
        {
            value = buildTraitObjectValue(
                node->expression,
                traitObj->traitName,
                node->line,
                /*heapCopy=*/true);
        }
        else
        {
            value = generateExpression(node->expression);
            value = coerceTraitObjectValue(value, targetType, node->line);
        }
        if(!value)
            return;
    }
    else
    {
        value = generateExpression(node->expression, fieldType);
        if(!value)
            return;
    }
    consumeMoveFromExpression(
        node->expression,
        node->line,
        "assigning to field '" + fieldName + "'");

    if(targetGlobalStorage &&
       !validateNoEscapingBorrow(
           node->expression,
           node->line,
           "store in global/static field '" + fieldName + "'"))
    {
        return;
    }
    llvm::Type* valueType = value->getType();

    if(valueType != targetType)
    {
        if(valueType->isIntegerTy() && targetType->isIntegerTy())
        {
            unsigned srcBits = valueType->getIntegerBitWidth();
            unsigned dstBits = targetType->getIntegerBitWidth();
            if(srcBits > dstBits)
            {
                value = builder.CreateTrunc(value, targetType, "trunc");
            }
            else if(srcBits < dstBits)
            {
                value = builder.CreateSExt(value, targetType, "sext");
            }
        }
        else if(
            valueType->isFloatingPointTy() && targetType->isFloatingPointTy())
        {
            value = builder.CreateFPCast(value, targetType, "fpcast");
        }
        else if(valueType->isIntegerTy() && targetType->isFloatingPointTy())
        {
            value = integerToFloatingPoint(
                value,
                targetType,
                node->expression,
                node->line,
                "sitofp");
        }
        else if(valueType->isFloatingPointTy() && targetType->isIntegerTy())
        {
            value = builder.CreateFPToSI(value, targetType, "fptosi");
        }
        else
        {
            // Incompatible types
            std::string valueTypeStr, targetTypeStr;

            if(valueType->isIntegerTy())
                valueTypeStr =
                    "i" + std::to_string(valueType->getIntegerBitWidth());
            else if(valueType->isFloatTy())
                valueTypeStr = "f32";
            else if(valueType->isDoubleTy())
                valueTypeStr = "f64";
            else if(valueType->isPointerTy())
                valueTypeStr = "pointer";
            else if(valueType->isStructTy())
                valueTypeStr = valueType->getStructName().str().empty()
                                   ? "struct"
                                   : valueType->getStructName().str();
            else
                valueTypeStr = "unknown";

            if(targetType->isIntegerTy())
                targetTypeStr =
                    "i" + std::to_string(targetType->getIntegerBitWidth());
            else if(targetType->isFloatTy())
                targetTypeStr = "f32";
            else if(targetType->isDoubleTy())
                targetTypeStr = "f64";
            else if(targetType->isPointerTy())
                targetTypeStr = "pointer";
            else if(targetType->isStructTy())
                targetTypeStr = targetType->getStructName().str().empty()
                                    ? "struct"
                                    : targetType->getStructName().str();
            else
                targetTypeStr = "unknown";

            reportError(
                node->line,
                "type mismatch in assignment to field '" + fieldName +
                    "': expected '" + targetTypeStr + "', got '" +
                    valueTypeStr + "'");
            return;
        }
    }

    storeStructFieldValue(
        structTypeName,
        structPtr,
        fieldIndex,
        fieldType,
        value,
        fieldName,
        node->line);
    clearMovedVariable(targetPlace);
    retainAggregateStoreOrigins(ownerName);
}

void CodeGenerator::generateDerefAssignment(DerefAssignmentNode* node)
{
    if(!validateBorrowWriteThroughPointer(node->pointerExpr, node->line))
        return;
    if(!validatePointerDereference(node->pointerExpr, node->line))
        return;

    llvm::Value* ptrVal = generateExpression(node->pointerExpr);
    if(!ptrVal)
        return;

    if(!ptrVal->getType()->isPointerTy())
    {
        reportError(node->line, "dereference requires a pointer value");
        return;
    }
    if(!emitRuntimeNullPointerCheck(ptrVal, node->line))
        return;

    TypeNode* elemTypeNode =
        getPointerElementType(node->pointerExpr, node->line);
    if(!elemTypeNode)
        return;

    if(dynamic_cast<ReferenceTypeNode*>(elemTypeNode))
    {
        reportError(
            node->line,
            "replacing a reference through a borrowed slot is not supported");
        return;
    }
    llvm::Type* elemType = getLLVMTypeFromNode(elemTypeNode);
    if(!elemType)
        return;

    llvm::Value* value = generateExpression(node->value, elemTypeNode);
    if(!value)
        return;
    consumeMoveFromExpression(
        node->value,
        node->line,
        "assigning through dereference");

    llvm::Type* valueType = value->getType();
    if(valueType != elemType)
    {
        if(valueType->isIntegerTy() && elemType->isIntegerTy())
        {
            unsigned valueBits = valueType->getIntegerBitWidth();
            unsigned targetBits = elemType->getIntegerBitWidth();
            if(valueBits > targetBits)
            {
                value = builder.CreateTrunc(value, elemType, "trunc");
            }
            else if(valueBits < targetBits)
            {
                value = builder.CreateSExt(value, elemType, "sext");
            }
        }
        else if(valueType->isIntegerTy() && elemType->isFloatingPointTy())
        {
            value = integerToFloatingPoint(
                value,
                elemType,
                node->value,
                node->line,
                "sitofp");
        }
        else if(valueType->isFloatingPointTy() && elemType->isIntegerTy())
        {
            value = builder.CreateFPToSI(value, elemType, "fptosi");
        }
        else if(valueType->isFloatingPointTy() && elemType->isFloatingPointTy())
        {
            value = builder.CreateFPCast(value, elemType, "fpcast");
        }
        else
        {
            reportError(node->line, "type mismatch in deref assignment");
            return;
        }
    }

    builder.CreateStore(value, ptrVal);
}

// Helper to get struct pointer and type name from an expression
// Returns {pointer, typeName} or {nullptr, ""} on error
std::pair<llvm::Value*, std::string> CodeGenerator::getStructPtrAndType(
    ExpressionNode* expr,
    int line)
{
    auto resolveStructAliasName = [&](const std::string& typeName)
    {
        std::string current = typeName;
        std::set<std::string> seen;
        while(!current.empty() && seen.insert(current).second)
        {
            auto aliasIt = typeAliases.find(current);
            if(aliasIt == typeAliases.end() || !aliasIt->second.aliasedType)
                break;
            if(auto* structRef = dynamic_cast<StructTypeRefNode*>(
                   aliasIt->second.aliasedType))
            {
                current = structRef->structName;
                continue;
            }
            if(auto* genRef = dynamic_cast<GenericStructTypeRefNode*>(
                   aliasIt->second.aliasedType))
            {
                current = getOrCreateMonomorphizedStruct(
                    genRef->structName,
                    genRef->typeArgs);
                break;
            }
            break;
        }
        return current;
    };

    // Case 1: Simple identifier (e.g., "myStruct")
    if(auto* id = dynamic_cast<IdentifierNode*>(expr))
    {
        if(!validateVariableAccessible(id->name, line, id->col))
            return {nullptr, ""};

        llvm::Value* ptr = namedValues[id->name];
        if(!ptr)
        {
            reportError(line, "unknown variable: " + id->name);
            return {nullptr, ""};
        }

        auto typeIt = structVariableTypes.find(id->name);
        std::string inferredStructName;
        if(typeIt == structVariableTypes.end())
        {
            if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(ptr))
            {
                llvm::Type* at = alloca->getAllocatedType();
                if(at && at->isStructTy())
                {
                    auto* st = llvm::cast<llvm::StructType>(at);
                    inferredStructName = st->getName().str();
                }
            }
            if(inferredStructName.empty())
            {
                reportError(
                    line,
                    "variable '" + id->name + "' is not a struct");
                return {nullptr, ""};
            }
        }

        // Handle self pointer (alloca containing pointer)
        llvm::Value* actualPtr = ptr;
        if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(ptr))
        {
            llvm::Type* allocaType = alloca->getAllocatedType();
            if(allocaType->isPointerTy())
            {
                actualPtr =
                    builder.CreateLoad(allocaType, alloca, id->name + ".ptr");
            }
        }

        std::string structName = typeIt != structVariableTypes.end()
                                     ? typeIt->second
                                     : inferredStructName;
        return {actualPtr, resolveStructAliasName(structName)};
    }

    // Case 2: Field access (e.g., "a.b" in "a.b.c")
    if(auto* fieldAccess = dynamic_cast<FieldAccessNode*>(expr))
    {
        // Recursively get the struct pointer for the object
        llvm::Value* objPtr;
        std::string objTypeName;

        if(fieldAccess->object)
        {
            // Chained: get pointer from the object expression
            auto [ptr, typeName] =
                getStructPtrAndType(fieldAccess->object, line);
            if(!ptr)
                return {nullptr, ""};
            objPtr = ptr;
            objTypeName = typeName;
        }
        else
        {
            // Simple: get pointer from structName
            if(!validateVariableAccessible(
                   fieldAccess->structName,
                   line,
                   fieldAccess->col))
                return {nullptr, ""};
            objPtr = namedValues[fieldAccess->structName];
            if(!objPtr)
            {
                reportError(
                    line,
                    "unknown variable: " + fieldAccess->structName);
                return {nullptr, ""};
            }

            auto typeIt = structVariableTypes.find(fieldAccess->structName);
            if(typeIt == structVariableTypes.end())
            {
                reportError(
                    line,
                    "variable '" + fieldAccess->structName +
                        "' is not a struct");
                return {nullptr, ""};
            }
            objTypeName = resolveStructAliasName(typeIt->second);

            // Handle self pointer
            if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(objPtr))
            {
                llvm::Type* allocaType = alloca->getAllocatedType();
                if(allocaType->isPointerTy())
                {
                    objPtr = builder.CreateLoad(
                        allocaType,
                        alloca,
                        fieldAccess->structName + ".ptr");
                }
            }
        }

        // Now access the field
        auto memberIt = structMembers.find(objTypeName);
        if(memberIt == structMembers.end())
        {
            reportError(line, "unknown struct type: " + objTypeName);
            return {nullptr, ""};
        }

        // Find field index and type
        int fieldIndex = -1;
        TypeNode* fieldType = nullptr;
        const auto& members = memberIt->second;
        for(size_t i = 0; i < members.size(); ++i)
        {
            if(members[i].first == fieldAccess->fieldName)
            {
                fieldIndex = static_cast<int>(i);
                fieldType = members[i].second;
                break;
            }
        }

        if(fieldIndex < 0)
        {
            reportError(
                line,
                "struct '" + objTypeName + "' has no field named '" +
                    fieldAccess->fieldName + "'");
            return {nullptr, ""};
        }
        if(!canAccessStructField(
               objTypeName,
               fieldIndex,
               line,
               fieldAccess->fieldName))
            return {nullptr, ""};

        // Check if the field is a struct type
        if(fieldType->kind == TypeNode::TYPE_STRUCT)
        {
            auto* structTypeRef = dynamic_cast<StructTypeRefNode*>(fieldType);
            if(!structTypeRef)
            {
                reportError(line, "internal error: expected StructTypeRefNode");
                return {nullptr, ""};
            }

            llvm::StructType* structType = getStructType(objTypeName);
            if(!structType)
                return {nullptr, ""};
            const StructFieldLayout* layout =
                getStructFieldLayout(objTypeName, fieldIndex);
            if(!layout)
                return {nullptr, ""};

            // Get pointer to the nested struct field
            llvm::Value* fieldPtr = builder.CreateStructGEP(
                structType,
                objPtr,
                layout->storageIndex,
                fieldAccess->fieldName + "_ptr");

            return {fieldPtr, structTypeRef->structName};
        }
        else
        {
            reportError(
                line,
                "field '" + fieldAccess->fieldName + "' is not a struct type");
            return {nullptr, ""};
        }
    }

    // Indexing a list of structs yields an addressable struct element. This
    // lets chained field lvalues (and field borrows) retain their element
    // address instead of going through a temporary struct value.
    if(auto* index = dynamic_cast<IndexExpressionNode*>(expr))
    {
        TypeNode* elementType = nullptr;
        llvm::Value* elementPtr = generateListIndexPointer(index, elementType);
        if(!elementPtr || !elementType)
            return {nullptr, ""};

        if(auto* structRef = dynamic_cast<StructTypeRefNode*>(elementType))
            return {elementPtr, resolveStructAliasName(structRef->structName)};
        if(auto* genericRef =
               dynamic_cast<GenericStructTypeRefNode*>(elementType))
            return {
                elementPtr,
                getOrCreateMonomorphizedStruct(
                    genericRef->structName,
                    genericRef->typeArgs)};
        reportError(line, "indexed element is not a struct");
        return {nullptr, ""};
    }

    // Case 3: Dereference of a pointer to struct (e.g., "*p")
    if(auto* unary = dynamic_cast<UnaryOpNode*>(expr))
    {
        if(unary->op == UnaryOpNode::OP_DEREF)
        {
            if(!validatePointerDereference(unary->operand, line))
                return {nullptr, ""};

            llvm::Value* ptrVal = generateExpression(unary->operand);
            if(!ptrVal)
                return {nullptr, ""};
            if(!ptrVal->getType()->isPointerTy())
            {
                reportError(line, "dereference requires a pointer value");
                return {nullptr, ""};
            }

            TypeNode* elemType = getPointerElementType(unary->operand, line);
            if(!elemType)
                return {nullptr, ""};
            if(elemType->kind != TypeNode::TYPE_STRUCT)
            {
                reportError(line, "dereference does not yield a struct value");
                return {nullptr, ""};
            }

            if(auto* structRef = dynamic_cast<StructTypeRefNode*>(elemType))
            {
                return {ptrVal, structRef->structName};
            }
            if(auto* genRef = dynamic_cast<GenericStructTypeRefNode*>(elemType))
            {
                std::string mangled = getOrCreateMonomorphizedStruct(
                    genRef->structName,
                    genRef->typeArgs);
                return {ptrVal, mangled};
            }
        }
    }

    // Case 4: Temporary expression producing a struct value
    if(TypeNode* exprType = getLValueType(expr, line))
    {
        if(exprType->kind == TypeNode::TYPE_STRUCT)
        {
            llvm::Value* value = generateExpression(expr);
            if(!value)
                return {nullptr, ""};

            std::string structTypeName;
            if(auto* structRef = dynamic_cast<StructTypeRefNode*>(exprType))
            {
                structTypeName = structRef->structName;
            }
            else if(
                auto* genRef =
                    dynamic_cast<GenericStructTypeRefNode*>(exprType))
            {
                structTypeName = getOrCreateMonomorphizedStruct(
                    genRef->structName,
                    genRef->typeArgs);
            }
            if(structTypeName.empty())
            {
                reportError(
                    line,
                    "internal error: expected struct type reference");
                return {nullptr, ""};
            }

            llvm::AllocaInst* tmp =
                builder.CreateAlloca(value->getType(), nullptr, "field.tmp");
            value = applyStructCopySemantics(value);
            builder.CreateStore(value, tmp);
            return {tmp, structTypeName};
        }
    }

    reportError(line, "invalid expression for field access");
    return {nullptr, ""};
}

llvm::Value* CodeGenerator::generateFieldAccess(FieldAccessNode* node)
{
    if(!validateBorrowRead(node, node->line))
        return nullptr;

    if(node->fieldName == "name")
    {
        bool hasRealNameField = false;
        if(node->object)
        {
            TypeNode* objType = getLValueType(node->object, node->line);
            if(objType && objType->kind == TypeNode::TYPE_STRUCT)
            {
                std::string objStructTypeName;
                if(auto* structRef = dynamic_cast<StructTypeRefNode*>(objType))
                {
                    objStructTypeName = structRef->structName;
                }
                else if(
                    auto* genRef =
                        dynamic_cast<GenericStructTypeRefNode*>(objType))
                {
                    objStructTypeName = getOrCreateMonomorphizedStruct(
                        genRef->structName,
                        genRef->typeArgs);
                }
                hasRealNameField =
                    structHasFieldNamed(objStructTypeName, "name");
            }
        }
        else
        {
            auto structIt = structVariableTypes.find(node->structName);
            if(structIt != structVariableTypes.end())
            {
                hasRealNameField =
                    structHasFieldNamed(structIt->second, "name");
            }
        }

        if(!hasRealNameField)
        {
            std::string typeName;
            if(node->object)
            {
                typeName = expressionTypeNameForLog(node->object, node->line);
            }
            else
            {
                IdentifierNode tmp(node->structName);
                tmp.line = node->line;
                typeName = expressionTypeNameForLog(&tmp, node->line);
            }
            return Helpers::create_global_cstring(
                builder,
                typeName,
                "type.name");
        }
    }

    llvm::Value* structPtr;
    std::string structTypeName;

    // Handle chained access (a.b.c) vs simple access (a.b)
    if(node->object)
    {
        // Chained access: evaluate the object expression first
        auto [ptr, typeName] = getStructPtrAndType(node->object, node->line);
        if(!ptr)
            return nullptr;
        structPtr = ptr;
        structTypeName = typeName;
    }
    else
    {
        // Simple access: get from structName
        if(!validateVariableAccessible(node->structName, node->line, node->col))
            return nullptr;
        structPtr = namedValues[node->structName];
        if(!structPtr)
        {
            reportError(node->line, "unknown variable: " + node->structName);
            return nullptr;
        }

        auto typeIt = structVariableTypes.find(node->structName);
        if(typeIt == structVariableTypes.end())
        {
            if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(structPtr))
            {
                llvm::Type* at = alloca->getAllocatedType();
                if(at && at->isStructTy())
                {
                    auto* st = llvm::cast<llvm::StructType>(at);
                    structTypeName = st->getName().str();
                }
            }
            if(structTypeName.empty())
            {
                reportError(
                    node->line,
                    "variable '" + node->structName + "' is not a struct");
                return nullptr;
            }
        }
        else
        {
            structTypeName = typeIt->second;
        }

        // Handle self pointer (alloca containing pointer)
        if(auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(structPtr))
        {
            llvm::Type* allocaType = alloca->getAllocatedType();
            if(allocaType->isPointerTy())
            {
                structPtr = builder.CreateLoad(
                    allocaType,
                    alloca,
                    node->structName + ".ptr");
            }
        }
    }

    // Get struct member info
    auto memberIt = structMembers.find(structTypeName);
    if(memberIt == structMembers.end())
    {
        reportError(node->line, "unknown struct type: " + structTypeName);
        return nullptr;
    }

    // Find field index
    int fieldIndex = -1;
    TypeNode* fieldType = nullptr;
    const auto& members = memberIt->second;
    for(size_t i = 0; i < members.size(); ++i)
    {
        if(members[i].first == node->fieldName)
        {
            fieldIndex = static_cast<int>(i);
            fieldType = members[i].second;
            break;
        }
    }

    if(fieldIndex < 0)
    {
        reportError(
            node->line,
            "struct '" + structTypeName + "' has no field named '" +
                node->fieldName + "'");
        return nullptr;
    }
    if(!canAccessStructField(
           structTypeName,
           fieldIndex,
           node->line,
           node->fieldName))
        return nullptr;

    return loadStructFieldValue(
        structTypeName,
        structPtr,
        fieldIndex,
        fieldType,
        node->fieldName);
}
