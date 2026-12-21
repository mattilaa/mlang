#include "ir.h"
#include "ir/ast_analysis.h"
#include "ir/common.h"
#include "ir/expression_type_kind.h"

#include <llvm/Config/llvm-config.h>
#include <llvm/IR/Intrinsics.h>

#include <algorithm>
#include <functional>

using mlang::ir_detail::ast_analysis::collect_used_idents;
using mlang::ir_detail::common::Helpers;

bool CodeGenerator::getRuntimeClosureCaptures(
    ClosureNode* closure,
    std::vector<std::pair<std::string, TypeNode*>>& captures,
    TypeNode*& returnType)
{
    if(!closure)
        return false;

    returnType = new TypeNode(TypeNode::TYPE_VOID);

    std::set<std::string> used;
    if(closure->body)
        for(auto* statement : closure->body->statements)
            collect_used_idents(statement, used);
    if(closure->parameters)
        for(auto* parameter : closure->parameters->parameters)
            if(parameter)
                used.erase(parameter->name);
    auto savedNamedValues = namedValues;
    auto savedVariableScopeDepth = variableScopeDepth;
    auto savedVariableTypes = variableTypes;
    auto savedFunctionTypeVariables = functionTypeVariables;
    auto savedFunctionItemVariables = functionItemVariables;
    auto savedStructVariableTypes = structVariableTypes;
    auto savedEnumVariableTypes = enumVariableTypes;
    auto savedListElementTypes = listElementTypes;
    auto savedMapKeyValueTypes = mapKeyValueTypes;
    auto savedTupleElementTypes = tupleElementTypes;
    auto savedPointerElementTypes = pointerElementTypes;
    auto savedArrayCapacities = arrayCapacities;
    auto savedMultiarrayMutability = multiarrayMutability;
    bool parameterTypesValid = true;
    if(closure->parameters)
    {
        for(auto* parameter : closure->parameters->parameters)
        {
            llvm::Type* llvmType =
                parameter ? getLLVMTypeFromNode(parameter->type) : nullptr;
            if(!parameter || !parameter->type || !llvmType)
            {
                parameterTypesValid = false;
                break;
            }
            auto* slot = createEntryBlockAlloca(
                builder.GetInsertBlock()->getParent(),
                llvmType,
                parameter->name + ".infer.addr");
            namedValues[parameter->name] = slot;
            variableScopeDepth[parameter->name] = currentScopeDepth();
            TypeNode* semanticType = parameter->type;
            if(auto* reference = dynamic_cast<ReferenceTypeNode*>(semanticType))
                semanticType = reference->elementType;
            variableTypes[parameter->name] = semanticType->kind;
            if(auto* functionType =
                   dynamic_cast<FunctionTypeNode*>(semanticType))
                functionTypeVariables[parameter->name] = functionType;
            if(auto* structType =
                   dynamic_cast<StructTypeRefNode*>(semanticType))
                structVariableTypes[parameter->name] = structType->structName;
            else if(
                auto* genericStruct =
                    dynamic_cast<GenericStructTypeRefNode*>(semanticType))
                structVariableTypes[parameter->name] =
                    genericStruct->getMangledName();
            if(auto* listType =
                   dynamic_cast<GenericListTypeNode*>(semanticType))
            {
                listElementTypes[parameter->name] = listType->elementType;
                if(auto* arrayType = dynamic_cast<ArrayTypeNode*>(listType))
                    arrayCapacities[parameter->name] = arrayType->capacity;
                if(auto* multiarrayType =
                       dynamic_cast<MultiArrayTypeNode*>(listType))
                    multiarrayMutability[parameter->name] =
                        multiarrayType->elementsMutable;
            }
            if(auto* mapType = dynamic_cast<MapTypeNode*>(semanticType))
                mapKeyValueTypes[parameter->name] =
                    {mapType->keyType, mapType->valueType};
            if(auto* tupleType = dynamic_cast<TupleTypeNode*>(semanticType))
                tupleElementTypes[parameter->name] =
                    tupleType->elementTypes->types;
            if(auto* pointerType = dynamic_cast<PointerTypeNode*>(semanticType))
                pointerElementTypes[parameter->name] = pointerType->elementType;
        }
    }

    bool sawValueReturn = false;
    bool sawVoidReturn = false;
    bool returnTypesValid = parameterTypesValid;
    std::vector<std::map<std::string, TypeNode*>> inferredLocalScopes(1);
    std::function<void(StatementNode*)> inferReturns =
        [&](StatementNode* statement)
    {
        if(auto* let = dynamic_cast<LetDeclNode*>(statement))
        {
            TypeNode* localType =
                let->type
                    ? cloneTypeNode(let->type)
                    : inferExpressionTypeNode(let->expression, closure->line);
            if(localType)
                inferredLocalScopes.back()[let->name] = localType;
            return;
        }
        if(auto* variable = dynamic_cast<VarDeclNode*>(statement))
        {
            TypeNode* localType = variable->type ? cloneTypeNode(variable->type)
                                                 : inferExpressionTypeNode(
                                                       variable->initExpr,
                                                       closure->line);
            if(localType)
                inferredLocalScopes.back()[variable->name] = localType;
            return;
        }
        if(auto* ret = dynamic_cast<ReturnNode*>(statement))
        {
            if(!ret->expression)
            {
                sawVoidReturn = true;
                return;
            }
            TypeNode* inferred = nullptr;
            if(auto* identifier =
                   dynamic_cast<IdentifierNode*>(ret->expression))
            {
                for(auto scope = inferredLocalScopes.rbegin();
                    scope != inferredLocalScopes.rend();
                    ++scope)
                {
                    auto local = scope->find(identifier->name);
                    if(local != scope->end())
                    {
                        inferred = cloneTypeNode(local->second);
                        break;
                    }
                }
            }
            if(!inferred)
                inferred =
                    inferExpressionTypeNode(ret->expression, closure->line);
            if(!inferred)
            {
                returnTypesValid = false;
                return;
            }
            if(sawVoidReturn)
                returnTypesValid = false;
            if(!sawValueReturn)
            {
                returnType = inferred;
                sawValueReturn = true;
            }
            else if(typeMangle(returnType) != typeMangle(inferred))
                returnTypesValid = false;
            return;
        }
        if(auto* block = dynamic_cast<BlockStatementNode*>(statement))
        {
            if(block->statements)
            {
                inferredLocalScopes.emplace_back();
                for(auto* nested : block->statements->statements)
                    inferReturns(nested);
                inferredLocalScopes.pop_back();
            }
        }
        if(auto* branch = dynamic_cast<IfNode*>(statement))
        {
            if(branch->thenBranch)
            {
                inferredLocalScopes.emplace_back();
                for(auto* nested : branch->thenBranch->statements)
                    inferReturns(nested);
                inferredLocalScopes.pop_back();
            }
            if(branch->elseBranch)
            {
                inferredLocalScopes.emplace_back();
                for(auto* nested : branch->elseBranch->statements)
                    inferReturns(nested);
                inferredLocalScopes.pop_back();
            }
            inferReturns(branch->elseIfBranch);
        }
        if(auto* loop = dynamic_cast<ForNode*>(statement))
        {
            if(loop->body)
            {
                inferredLocalScopes.emplace_back();
                for(auto* nested : loop->body->statements)
                    inferReturns(nested);
                inferredLocalScopes.pop_back();
            }
        }
        if(auto* loop = dynamic_cast<WhileNode*>(statement))
        {
            if(loop->body)
            {
                inferredLocalScopes.emplace_back();
                for(auto* nested : loop->body->statements)
                    inferReturns(nested);
                inferredLocalScopes.pop_back();
            }
        }
    };
    if(closure->body)
        for(auto* statement : closure->body->statements)
            inferReturns(statement);

    namedValues = std::move(savedNamedValues);
    variableScopeDepth = std::move(savedVariableScopeDepth);
    variableTypes = std::move(savedVariableTypes);
    functionTypeVariables = std::move(savedFunctionTypeVariables);
    functionItemVariables = std::move(savedFunctionItemVariables);
    structVariableTypes = std::move(savedStructVariableTypes);
    enumVariableTypes = std::move(savedEnumVariableTypes);
    listElementTypes = std::move(savedListElementTypes);
    mapKeyValueTypes = std::move(savedMapKeyValueTypes);
    tupleElementTypes = std::move(savedTupleElementTypes);
    pointerElementTypes = std::move(savedPointerElementTypes);
    arrayCapacities = std::move(savedArrayCapacities);
    multiarrayMutability = std::move(savedMultiarrayMutability);
    if(!returnTypesValid || (sawValueReturn && sawVoidReturn))
    {
        reportError(
            closure->line,
            "runtime closure return expressions must have one "
            "consistent, inferable type");
        return false;
    }
    if(!sawValueReturn)
        returnType = new TypeNode(TypeNode::TYPE_VOID);

    if(closure->parameters)
        for(auto* parameter : closure->parameters->parameters)
            if(parameter)
                used.erase(parameter->name);
    for(const auto& name : used)
    {
        auto value = namedValues.find(name);
        if(value == namedValues.end() ||
           llvm::isa<llvm::GlobalVariable>(value->second))
            continue;

        for(const auto& movedPlace : movedVariables)
            if(borrowPlacesOverlap(name, movedPlace))
            {
                reportError(
                    closure->line,
                    "cannot capture moved value: '" + movedPlace + "'");
                return false;
            }

        if(closureVariables.find(name) != closureVariables.end())
            return false;
        if(!llvm::isa<llvm::AllocaInst>(value->second))
            return false;
        auto* ident = new IdentifierNode(name);
        TypeNode* type = getLValueType(ident, closure->line);
        if(!type)
            return false;
        captures.emplace_back(name, type);
    }
    return true;
}

ClosureNode* CodeGenerator::contextualizeClosure(
    ClosureNode* closure,
    FunctionTypeNode* expectedType)
{
    if(!closure || !expectedType)
        return closure;
    const size_t expectedCount =
        expectedType->parameterTypes
            ? expectedType->parameterTypes->types.size()
            : 0;
    const size_t actualCount =
        closure->parameters ? closure->parameters->parameters.size() : 0;
    if(expectedCount != actualCount)
    {
        reportError(
            closure->line,
            "inline closure parameter count does not match its "
            "callable type");
        return nullptr;
    }

    auto* parameters = new ParameterListNode();
    for(size_t i = 0; i < expectedCount; ++i)
    {
        ParameterNode* original = closure->parameters->parameters[i];
        TypeNode* expected = expectedType->parameterTypes->types[i];
        if(!original || !expected ||
           (original->type &&
            typeMangle(original->type) != typeMangle(expected)))
        {
            reportError(
                closure->line,
                "inline closure parameter type does not match its "
                "callable type");
            return nullptr;
        }
        auto* parameter = new ParameterNode(
            cloneTypeNode(original->type ? original->type : expected),
            original->name);
        parameter->isPack = original->isPack;
        parameters->parameters.push_back(parameter);
    }
    auto* result = new ClosureNode(parameters, closure->body);
    result->line = closure->line;
    result->col = closure->col;
    return result;
}

bool CodeGenerator::isClosureReturnTypeCompatible(
    TypeNode* inferredType,
    TypeNode* expectedType)
{
    if(!inferredType || !expectedType)
        return false;
    if(typeMangle(inferredType) == typeMangle(expectedType))
        return true;
    llvm::Type* inferredLLVM = getLLVMTypeFromNode(inferredType);
    llvm::Type* expectedLLVM = getLLVMTypeFromNode(expectedType);
    return inferredLLVM && expectedLLVM &&
           ((inferredLLVM->isIntegerTy() && expectedLLVM->isIntegerTy()) ||
            (inferredLLVM->isFloatingPointTy() &&
             expectedLLVM->isFloatingPointTy()) ||
            (inferredLLVM->isPointerTy() && expectedLLVM->isPointerTy()));
}

void CodeGenerator::analyzeRuntimeClosurePointerBorrowEffects(
    ClosureNode* closure,
    const std::vector<std::pair<std::string, TypeNode*>>& captures)
{
    if(!closure)
        return;
    std::set<std::string> capturedPointers;
    for(const auto& capture : captures)
        if(dynamic_cast<PointerTypeNode*>(capture.second))
            capturedPointers.insert(capture.first);
    auto& pointerBorrowEffects = runtimeClosurePointerBorrowEffects[closure];
    pointerBorrowEffects.clear();
    using ClosurePointerOrigins =
        std::map<std::string, std::vector<RuntimeClosurePointerBorrowEffect>>;

    struct ClosurePointerPath
    {
        ClosurePointerOrigins origins;
        enum class Exit
        {
            Normal,
            Return,
            Break,
            Continue,
            Throw
        } exit = Exit::Normal;
    };

    std::vector<ClosurePointerPath> possibleOrigins(1);
    std::set<std::string> assignedPointers;
    auto mergePaths = [&](std::vector<ClosurePointerPath>& paths)
    {
        std::vector<ClosurePointerPath> merged;
        auto appendUnique = [](auto& destination, const auto& effect)
        {
            auto duplicate = std::find_if(
                destination.begin(),
                destination.end(),
                [&](const auto& item)
                {
                    return item.expression == effect.expression &&
                           item.preserveIncoming == effect.preserveIncoming;
                });
            if(duplicate == destination.end())
                destination.push_back(effect);
        };
        for(const auto& path : paths)
        {
            auto existing = std::find_if(
                merged.begin(),
                merged.end(),
                [&](const auto& candidate)
                { return candidate.exit == path.exit; });
            if(existing == merged.end())
            {
                merged.push_back(path);
                continue;
            }
            std::set<std::string> pointerNames;
            for(const auto& origin : existing->origins)
                pointerNames.insert(origin.first);
            for(const auto& origin : path.origins)
                pointerNames.insert(origin.first);
            for(const auto& pointerName : pointerNames)
            {
                auto& alternatives = existing->origins[pointerName];
                auto incoming = path.origins.find(pointerName);
                if(incoming == path.origins.end())
                {
                    RuntimeClosurePointerBorrowEffect preserve{
                        pointerName,
                        nullptr,
                        closure->line,
                        false,
                        true};
                    appendUnique(alternatives, preserve);
                    continue;
                }
                if(alternatives.empty())
                {
                    RuntimeClosurePointerBorrowEffect preserve{
                        pointerName,
                        nullptr,
                        closure->line,
                        false,
                        true};
                    appendUnique(alternatives, preserve);
                }
                for(const auto& effect : incoming->second)
                    appendUnique(alternatives, effect);
            }
        }
        paths = std::move(merged);
    };
    std::function<void(StatementListNode*, std::vector<ClosurePointerPath>&)>
        analyzeList;
    std::function<void(StatementNode*, std::vector<ClosurePointerPath>&)>
        analyzeStatement;
    analyzeList = [&](StatementListNode* statements,
                      std::vector<ClosurePointerPath>& states)
    {
        if(!statements)
            return;
        for(auto* statement : statements->statements)
        {
            analyzeStatement(statement, states);
            mergePaths(states);
        }
    };
    analyzeStatement =
        [&](StatementNode* statement, std::vector<ClosurePointerPath>& states)
    {
        auto setExit = [&](ClosurePointerPath::Exit exit)
        {
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.exit = exit;
        };
        if(dynamic_cast<ReturnNode*>(statement))
        {
            setExit(ClosurePointerPath::Exit::Return);
            return;
        }
        if(dynamic_cast<BreakNode*>(statement))
        {
            setExit(ClosurePointerPath::Exit::Break);
            return;
        }
        if(dynamic_cast<ContinueNode*>(statement))
        {
            setExit(ClosurePointerPath::Exit::Continue);
            return;
        }
        if(dynamic_cast<ThrowNode*>(statement))
        {
            setExit(ClosurePointerPath::Exit::Throw);
            return;
        }
        if(auto* assignment = dynamic_cast<AssignmentNode*>(statement))
        {
            if(!capturedPointers.count(assignment->name))
                return;
            bool isMutable = false;
            if(auto* address =
                   dynamic_cast<UnaryOpNode*>(assignment->expression))
                isMutable = address->op == UnaryOpNode::OP_ADDR_MUT;
            else if(
                auto* source =
                    dynamic_cast<IdentifierNode*>(assignment->expression))
                isMutable = isMutBorrower(source->name);
            RuntimeClosurePointerBorrowEffect effect{
                assignment->name,
                assignment->expression,
                assignment->line,
                isMutable,
                false};
            assignedPointers.insert(assignment->name);
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.origins[assignment->name] = {effect};
            return;
        }
        if(auto* block = dynamic_cast<BlockStatementNode*>(statement))
        {
            analyzeList(block->statements, states);
            return;
        }
        if(auto* conditional = dynamic_cast<IfNode*>(statement))
        {
            const auto incoming = states;
            auto thenStates = incoming;
            analyzeList(conditional->thenBranch, thenStates);
            states = std::move(thenStates);
            if(conditional->elseIfBranch)
            {
                auto elseStates = incoming;
                analyzeStatement(conditional->elseIfBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else if(conditional->elseBranch)
            {
                auto elseStates = incoming;
                analyzeList(conditional->elseBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else
                states.insert(states.end(), incoming.begin(), incoming.end());
            return;
        }
        if(auto* conditional = dynamic_cast<CexprIfNode*>(statement))
        {
            const auto incoming = states;
            auto thenStates = incoming;
            analyzeList(conditional->thenBranch, thenStates);
            states = std::move(thenStates);
            if(conditional->elseIfBranch)
            {
                auto elseStates = incoming;
                analyzeStatement(conditional->elseIfBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else if(conditional->elseBranch)
            {
                auto elseStates = incoming;
                analyzeList(conditional->elseBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else
                states.insert(states.end(), incoming.begin(), incoming.end());
            return;
        }
        if(auto* loop = dynamic_cast<WhileNode*>(statement))
        {
            auto bodyStates = states;
            analyzeList(loop->body, bodyStates);
            for(auto& state : bodyStates)
                if(state.exit == ClosurePointerPath::Exit::Break ||
                   state.exit == ClosurePointerPath::Exit::Continue)
                    state.exit = ClosurePointerPath::Exit::Normal;
            states.insert(states.end(), bodyStates.begin(), bodyStates.end());
            return;
        }
        if(auto* loop = dynamic_cast<ForNode*>(statement))
        {
            auto bodyStates = states;
            analyzeList(loop->body, bodyStates);
            for(auto& state : bodyStates)
                if(state.exit == ClosurePointerPath::Exit::Break ||
                   state.exit == ClosurePointerPath::Exit::Continue)
                    state.exit = ClosurePointerPath::Exit::Normal;
            states.insert(states.end(), bodyStates.begin(), bodyStates.end());
            return;
        }
        if(auto* tryCatch = dynamic_cast<TryCatchNode*>(statement))
        {
            auto incoming = states;
            auto tryStates = incoming;
            if(tryCatch->tryBlock)
                analyzeList(tryCatch->tryBlock->statements, tryStates);
            auto catchStates = incoming;
            if(tryCatch->catchBlock)
                analyzeList(tryCatch->catchBlock->statements, catchStates);
            states = std::move(tryStates);
            states.insert(states.end(), catchStates.begin(), catchStates.end());
        }
    };
    analyzeList(closure->body, possibleOrigins);
    for(const auto& pointer : assignedPointers)
    {
        std::set<ExpressionNode*> seenExpressions;
        bool preservesIncoming = false;
        for(const auto& state : possibleOrigins)
        {
            auto origin = state.origins.find(pointer);
            if(origin == state.origins.end())
            {
                preservesIncoming = true;
                continue;
            }
            for(const auto& effect : origin->second)
            {
                if(effect.preserveIncoming)
                {
                    preservesIncoming = true;
                    continue;
                }
                if(seenExpressions.insert(effect.expression).second)
                    pointerBorrowEffects.push_back(effect);
            }
        }
        if(preservesIncoming)
            pointerBorrowEffects.push_back(
                {pointer, nullptr, closure->line, false, true});
    }
}

bool CodeGenerator::tryGenerateRuntimeClosureValue(
    const std::string& name,
    ClosureNode* closure,
    int line,
    FunctionTypeNode* expectedType)
{
    std::vector<std::pair<std::string, TypeNode*>> captures;
    TypeNode* inferredReturnType = nullptr;
    if(!getRuntimeClosureCaptures(closure, captures, inferredReturnType))
        return false;

    std::set<std::string> capturedPointers;
    for(const auto& capture : captures)
        if(dynamic_cast<PointerTypeNode*>(capture.second))
            capturedPointers.insert(capture.first);
    auto& pointerBorrowEffects = runtimeClosurePointerBorrowEffects[closure];
    pointerBorrowEffects.clear();
    using ClosurePointerOrigins =
        std::map<std::string, std::vector<RuntimeClosurePointerBorrowEffect>>;

    struct ClosurePointerPath
    {
        ClosurePointerOrigins origins;
        enum class Exit
        {
            Normal,
            Return,
            Break,
            Continue,
            Throw
        } exit = Exit::Normal;
    };

    std::vector<ClosurePointerPath> possibleOrigins(1);
    std::set<std::string> assignedPointers;
    auto mergePaths = [&](std::vector<ClosurePointerPath>& paths)
    {
        std::vector<ClosurePointerPath> merged;
        auto appendUnique = [](auto& destination, const auto& effect)
        {
            auto duplicate = std::find_if(
                destination.begin(),
                destination.end(),
                [&](const auto& item)
                {
                    return item.expression == effect.expression &&
                           item.preserveIncoming == effect.preserveIncoming;
                });
            if(duplicate == destination.end())
                destination.push_back(effect);
        };
        for(const auto& path : paths)
        {
            auto existing = std::find_if(
                merged.begin(),
                merged.end(),
                [&](const auto& candidate)
                { return candidate.exit == path.exit; });
            if(existing == merged.end())
            {
                merged.push_back(path);
                continue;
            }

            std::set<std::string> pointerNames;
            for(const auto& origin : existing->origins)
                pointerNames.insert(origin.first);
            for(const auto& origin : path.origins)
                pointerNames.insert(origin.first);
            for(const auto& pointerName : pointerNames)
            {
                auto& alternatives = existing->origins[pointerName];
                auto incoming = path.origins.find(pointerName);
                if(incoming == path.origins.end())
                {
                    RuntimeClosurePointerBorrowEffect preserve{
                        pointerName,
                        nullptr,
                        closure->line,
                        false,
                        true};
                    appendUnique(alternatives, preserve);
                    continue;
                }
                if(alternatives.empty())
                {
                    RuntimeClosurePointerBorrowEffect preserve{
                        pointerName,
                        nullptr,
                        closure->line,
                        false,
                        true};
                    appendUnique(alternatives, preserve);
                }
                for(const auto& effect : incoming->second)
                    appendUnique(alternatives, effect);
            }
        }
        paths = std::move(merged);
    };
    std::function<void(StatementListNode*, std::vector<ClosurePointerPath>&)>
        analyzeList;
    std::function<void(StatementNode*, std::vector<ClosurePointerPath>&)>
        analyzeStatement;
    analyzeList = [&](StatementListNode* statements,
                      std::vector<ClosurePointerPath>& states)
    {
        if(!statements)
            return;
        for(auto* statement : statements->statements)
        {
            analyzeStatement(statement, states);
            mergePaths(states);
        }
    };
    analyzeStatement =
        [&](StatementNode* statement, std::vector<ClosurePointerPath>& states)
    {
        if(dynamic_cast<ReturnNode*>(statement))
        {
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.exit = ClosurePointerPath::Exit::Return;
            return;
        }
        if(dynamic_cast<BreakNode*>(statement))
        {
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.exit = ClosurePointerPath::Exit::Break;
            return;
        }
        if(dynamic_cast<ContinueNode*>(statement))
        {
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.exit = ClosurePointerPath::Exit::Continue;
            return;
        }
        if(dynamic_cast<ThrowNode*>(statement))
        {
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.exit = ClosurePointerPath::Exit::Throw;
            return;
        }
        if(auto* assignment = dynamic_cast<AssignmentNode*>(statement))
        {
            if(!capturedPointers.count(assignment->name))
                return;
            bool isMutable = false;
            if(auto* address =
                   dynamic_cast<UnaryOpNode*>(assignment->expression))
                isMutable = address->op == UnaryOpNode::OP_ADDR_MUT;
            else if(
                auto* source =
                    dynamic_cast<IdentifierNode*>(assignment->expression))
                isMutable = isMutBorrower(source->name);
            RuntimeClosurePointerBorrowEffect effect{
                assignment->name,
                assignment->expression,
                assignment->line,
                isMutable,
                false};
            assignedPointers.insert(assignment->name);
            for(auto& state : states)
                if(state.exit == ClosurePointerPath::Exit::Normal)
                    state.origins[assignment->name] = {effect};
            return;
        }
        if(auto* block = dynamic_cast<BlockStatementNode*>(statement))
        {
            analyzeList(block->statements, states);
            return;
        }

        if(auto* conditional = dynamic_cast<IfNode*>(statement))
        {
            // Each arm starts from the same incoming pointer origins; an
            // absent else arm preserves those origins as a real outcome.
            auto incoming = states;
            auto branches = incoming;
            analyzeList(conditional->thenBranch, branches);
            states = std::move(branches);
            if(conditional->elseIfBranch)
            {
                auto elseStates = incoming;
                analyzeStatement(conditional->elseIfBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else if(conditional->elseBranch)
            {
                auto elseStates = incoming;
                analyzeList(conditional->elseBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else
                states.insert(states.end(), incoming.begin(), incoming.end());
            return;
        }
        if(auto* conditional = dynamic_cast<CexprIfNode*>(statement))
        {
            const auto incoming = states;
            auto thenStates = incoming;
            analyzeList(conditional->thenBranch, thenStates);
            states = std::move(thenStates);
            if(conditional->elseIfBranch)
            {
                auto elseStates = incoming;
                analyzeStatement(conditional->elseIfBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else if(conditional->elseBranch)
            {
                auto elseStates = incoming;
                analyzeList(conditional->elseBranch, elseStates);
                states
                    .insert(states.end(), elseStates.begin(), elseStates.end());
            }
            else
                states.insert(states.end(), incoming.begin(), incoming.end());
            return;
        }
        if(auto* loop = dynamic_cast<WhileNode*>(statement))
        {
            auto bodyStates = states;
            analyzeList(loop->body, bodyStates);
            for(auto& state : bodyStates)
                if(state.exit == ClosurePointerPath::Exit::Break ||
                   state.exit == ClosurePointerPath::Exit::Continue)
                    state.exit = ClosurePointerPath::Exit::Normal;
            states.insert(states.end(), bodyStates.begin(), bodyStates.end());
            return;
        }
        if(auto* loop = dynamic_cast<ForNode*>(statement))
        {
            auto bodyStates = states;
            analyzeList(loop->body, bodyStates);
            for(auto& state : bodyStates)
                if(state.exit == ClosurePointerPath::Exit::Break ||
                   state.exit == ClosurePointerPath::Exit::Continue)
                    state.exit = ClosurePointerPath::Exit::Normal;
            states.insert(states.end(), bodyStates.begin(), bodyStates.end());
            return;
        }
        if(auto* tryCatch = dynamic_cast<TryCatchNode*>(statement))
        {
            auto incoming = states;
            auto tryStates = incoming;
            if(tryCatch->tryBlock)
                analyzeList(tryCatch->tryBlock->statements, tryStates);
            auto catchStates = incoming;
            if(tryCatch->catchBlock)
                analyzeList(tryCatch->catchBlock->statements, catchStates);
            states = std::move(tryStates);
            states.insert(states.end(), catchStates.begin(), catchStates.end());
        }
    };
    analyzeList(closure->body, possibleOrigins);

    for(const auto& pointer : assignedPointers)
    {
        std::set<ExpressionNode*> seenExpressions;
        bool preservesIncoming = false;
        for(const auto& state : possibleOrigins)
        {
            auto origin = state.origins.find(pointer);
            if(origin == state.origins.end())
            {
                preservesIncoming = true;
                continue;
            }
            for(const auto& effect : origin->second)
            {
                if(effect.preserveIncoming)
                {
                    preservesIncoming = true;
                    continue;
                }
                if(seenExpressions.insert(effect.expression).second)
                    pointerBorrowEffects.push_back(effect);
            }
        }
        if(preservesIncoming)
            pointerBorrowEffects.push_back(
                {pointer, nullptr, closure->line, false, true});
    }

    TypeNode* returnType = inferredReturnType;
    if(expectedType)
    {
        TypeNode* expectedReturnType = expectedType->returnType;
        if(!isClosureReturnTypeCompatible(
               inferredReturnType,
               expectedReturnType))
        {
            reportError(
                line,
                "closure return type does not match its callable "
                "type");
            return true;
        }
        returnType = expectedReturnType;
    }

    llvm::Function* closureFn =
        generateClosureFn(closure, &captures, &constantVariables, returnType);
    if(!closureFn)
        return true; // A diagnostic has already been reported.

#if LLVM_VERSION_MAJOR >= 15
    llvm::Type* erasedPointerType = llvm::PointerType::get(context, 0);
#else
    llvm::Type* erasedPointerType =
        llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif

    llvm::Value* environmentValue = llvm::ConstantPointerNull::get(
        llvm::cast<llvm::PointerType>(erasedPointerType));
    if(!captures.empty())
    {
        std::vector<llvm::Type*> fields(captures.size(), erasedPointerType);
        llvm::StructType* environmentType =
            llvm::StructType::get(context, fields);
        llvm::Function* currentFunction = builder.GetInsertBlock()->getParent();
        llvm::AllocaInst* environment = createEntryBlockAlloca(
            currentFunction,
            environmentType,
            name + ".env");
        for(size_t i = 0; i < captures.size(); ++i)
        {
            auto captured = namedValues.find(captures[i].first);
            if(captured == namedValues.end())
            {
                reportError(
                    line,
                    "captured variable is unavailable: '" + captures[i].first +
                        "'");
                return true;
            }
            llvm::Value* address = builder.CreatePointerCast(
                captured->second,
                erasedPointerType,
                "capture.address");
            llvm::Value* field = builder.CreateStructGEP(
                environmentType,
                environment,
                static_cast<unsigned>(i),
                captures[i].first + ".capture.field");
            builder.CreateStore(address, field);
        }
        environmentValue = builder.CreatePointerCast(
            environment,
            erasedPointerType,
            name + ".env.ptr");
    }

    std::vector<llvm::Type*> closureFields =
        {erasedPointerType, erasedPointerType};
    llvm::StructType* closureType =
        llvm::StructType::get(context, closureFields);
    llvm::AllocaInst* closureSlot = createEntryBlockAlloca(
        builder.GetInsertBlock()->getParent(),
        closureType,
        name + ".closure");
    llvm::Value* codeField = builder.CreateStructGEP(
        closureType,
        closureSlot,
        0,
        name + ".closure.code.addr");
    llvm::Value* envField = builder.CreateStructGEP(
        closureType,
        closureSlot,
        1,
        name + ".closure.env.addr");
    builder.CreateStore(
        builder.CreatePointerCast(closureFn, erasedPointerType),
        codeField);
    builder.CreateStore(environmentValue, envField);

    namedValues[name] = closureSlot;
    runtimeClosureVariables[name] = closure;
    runtimeClosureReturnTypes[name] = returnType;
    if(expectedType)
        functionTypeVariables[name] = expectedType;
    else
    {
        auto* signatureParameters = new TypeListNode();
        if(closure->parameters)
            for(auto* parameter : closure->parameters->parameters)
                signatureParameters->addType(cloneTypeNode(parameter->type));
        functionTypeVariables[name] = new FunctionTypeNode(
            signatureParameters,
            cloneTypeNode(returnType));
    }
    auto& owners = runtimeClosureBorrowOwners[name];
    owners.clear();
    for(const auto& capture : captures)
        owners.insert(capture.first);
    for(const auto& owner : owners)
    {
        auto exclusive = activeMutBorrower.find(owner);
        if(exclusive != activeMutBorrower.end())
        {
            reportError(
                line,
                "cannot capture '" + owner + "' in closure '" + name +
                    "' while it is mutably borrowed by '" + exclusive->second +
                    "'");
            return true;
        }
        activeBorrowers[owner].insert(name);
    }
    return true;
}

void CodeGenerator::applyRuntimeClosurePointerBorrowEffects(
    const std::string& name,
    ClosureNode* closure,
    int line)
{
    if(!closure)
        return;
    auto effects = runtimeClosurePointerBorrowEffects.find(closure);
    if(effects == runtimeClosurePointerBorrowEffects.end() ||
       effects->second.empty())
        return;

    // Remove this environment's shared-capture markers while transferring the
    // pointer assignments made by its body into the surrounding borrow state.
    releaseRuntimeClosureBorrows(name);
    std::map<std::string, std::vector<const RuntimeClosurePointerBorrowEffect*>>
        effectsByPointer;
    for(const auto& effect : effects->second)
        effectsByPointer[effect.pointerVariable].push_back(&effect);
    for(const auto& pointerEffects : effectsByPointer)
    {
        const auto& alternatives = pointerEffects.second;
        std::vector<ExpressionNode*> sources;
        sources.reserve(alternatives.size());
        bool preservesIncoming = false;
        for(const auto* effect : alternatives)
            if(effect->preserveIncoming)
                preservesIncoming = true;
            else
                sources.push_back(effect->expression);
        registerPointerBorrowAlternatives(
            pointerEffects.first,
            sources,
            line,
            alternatives.size() == 1 ? alternatives.front()->isMutable : false,
            preservesIncoming);
    }
    auto owners = runtimeClosureBorrowOwners.find(name);
    if(owners != runtimeClosureBorrowOwners.end())
        for(const auto& owner : owners->second)
            activeBorrowers[owner].insert(name);
}

bool CodeGenerator::tryCopyRuntimeClosureValue(
    const std::string& name,
    const std::string& sourceName,
    int line)
{
    auto runtime = runtimeClosureVariables.find(sourceName);
    auto closure = closureVariables.find(sourceName);
    auto source = namedValues.find(sourceName);
    if(runtime == runtimeClosureVariables.end() ||
       closure == closureVariables.end() ||
       runtime->second != closure->second || source == namedValues.end())
        return false;

    recordVariableScopeDepth(name);

    auto* sourceSlot = llvm::dyn_cast<llvm::AllocaInst>(source->second);
    if(!sourceSlot)
    {
        reportError(line, "runtime closure source is not a local value");
        return true;
    }
    llvm::Value* value = builder.CreateLoad(
        sourceSlot->getAllocatedType(),
        sourceSlot,
        name + ".closure.copy");
    llvm::AllocaInst* slot = createEntryBlockAlloca(
        builder.GetInsertBlock()->getParent(),
        sourceSlot->getAllocatedType(),
        name + ".closure");
    builder.CreateStore(value, slot);
    namedValues[name] = slot;
    closureVariables[name] = closure->second;
    runtimeClosureVariables[name] = runtime->second;
    auto returnType = runtimeClosureReturnTypes.find(sourceName);
    if(returnType != runtimeClosureReturnTypes.end())
        runtimeClosureReturnTypes[name] = returnType->second;
    auto signature = functionTypeVariables.find(sourceName);
    if(signature != functionTypeVariables.end())
        functionTypeVariables[name] = signature->second;
    auto owners = runtimeClosureBorrowOwners.find(sourceName);
    if(owners != runtimeClosureBorrowOwners.end())
    {
        runtimeClosureBorrowOwners[name] = owners->second;
        for(const auto& owner : owners->second)
        {
            auto exclusive = activeMutBorrower.find(owner);
            if(exclusive != activeMutBorrower.end())
            {
                reportError(
                    line,
                    "cannot copy closure '" + sourceName +
                        "' while its capture '" + owner +
                        "' is mutably borrowed");
                return true;
            }
            activeBorrowers[owner].insert(name);
        }
    }
    recordVariableScopeDepth(name);
    return true;
}

bool CodeGenerator::validateBooleanBranchPrediction(
    BranchPrediction prediction,
    TypeNode* declaredType,
    ExpressionNode* initializer,
    int line,
    int col)
{
    if(prediction == BranchPrediction::None)
        return true;
    if(!initializer)
    {
        reportError(
            line,
            col,
            "type mismatch: branch prediction hint requires a "
            "boolean initializer");
        return false;
    }
    if(declaredType && Helpers::normalizeInferredKind(declaredType->kind) !=
                           TypeNode::TYPE_BOOL)
    {
        reportError(
            line,
            col,
            "type mismatch: branch prediction hint requires a bool "
            "declaration");
        return false;
    }
    TypeNode* initializerType = inferExpressionTypeNode(initializer, line);
    if(initializerType && Helpers::normalizeInferredKind(
                              initializerType->kind) != TypeNode::TYPE_BOOL)
    {
        reportError(
            line,
            col,
            "type mismatch: branch prediction hint requires a bool "
            "initializer");
        return false;
    }
    return true;
}

llvm::Value* CodeGenerator::applyBooleanBranchPrediction(
    llvm::Value* value,
    BranchPrediction prediction,
    int line,
    int col)
{
    if(!value || prediction == BranchPrediction::None)
        return value;
    if(!value->getType()->isIntegerTy(1))
    {
        reportError(
            line,
            col,
            "type mismatch: branch prediction hint requires a bool "
            "initializer");
        return nullptr;
    }

#if LLVM_VERSION_MAJOR >= 20
    llvm::Function* expect = llvm::Intrinsic::getOrInsertDeclaration(
        module.get(),
        llvm::Intrinsic::expect,
        {value->getType()});
#else
    llvm::Function* expect = llvm::Intrinsic::getDeclaration(
        module.get(),
        llvm::Intrinsic::expect,
        {value->getType()});
#endif
    llvm::Value* expected = llvm::ConstantInt::get(
        value->getType(),
        prediction == BranchPrediction::Likely ? 1 : 0);
    return builder.CreateCall(expect, {value, expected}, "expected.bool");
}

void CodeGenerator::generateLetDeclaration(LetDeclNode* node)
{
    TypeNode* declaredType = node->type;
    if(!declaredType)
        if(auto* call = dynamic_cast<FunctionCallNode*>(node->expression))
            if(isHardwareIntrinsic(call->name))
                declaredType = hardwareIntrinsicType(call);
    if(declaredType && !activeFunctionTypeBindings.empty())
    {
        std::vector<std::string> typeParams;
        std::vector<TypeNode*> typeArgs;
        for(const auto& binding : activeFunctionTypeBindings)
        {
            typeParams.push_back(binding.first);
            typeArgs.push_back(binding.second);
        }
        declaredType = substituteTypeParams(declaredType, typeParams, typeArgs);
    }
    if(auto* fixed = dynamic_cast<FixedArrayTypeNode*>(declaredType))
    {
        recordScopedPointerVariable(node->name);
        generateFixedArrayDeclaration(
            node->name,
            fixed,
            node->expression,
            true,
            node->line);
        return;
    }
    recordScopedPointerVariable(node->name);
    enumVariableTypes.erase(node->name);
    if(auto* functionType = dynamic_cast<FunctionTypeNode*>(declaredType))
        functionTypeVariables[node->name] = functionType;

    if(!validateFixedArrayInitializer(
           declaredType,
           node->expression,
           node->line))
        return;
    if(!validateBooleanBranchPrediction(
           node->branchPrediction,
           declaredType,
           node->expression,
           node->line,
           node->col))
        return;

    if(!declaredType)
    {
        if(auto* functionItem = dynamic_cast<IdentifierNode*>(node->expression))
        {
            if(functionOverloads.count(functionItem->name) &&
               !namedValues.count(functionItem->name) &&
               !globalNamedValues.count(functionItem->name))
            {
                FunctionTypeNode* inferredType =
                    inferFunctionItemType(functionItem);
                if(!inferredType)
                    return;
                llvm::Value* initValue =
                    generateFunctionItemValue(functionItem, inferredType);
                llvm::Type* storageType = getLLVMTypeFromNode(inferredType);
                if(!initValue || !storageType ||
                   initValue->getType() != storageType)
                {
                    if(initValue)
                        reportError(
                            node->line,
                            "cannot store inferred function item '" +
                                functionItem->name + "'");
                    return;
                }
                llvm::AllocaInst* alloca = createEntryBlockAlloca(
                    builder.GetInsertBlock()->getParent(),
                    storageType,
                    node->name);
                recordVariableScopeDepth(node->name);
                builder.CreateStore(initValue, alloca);
                namedValues[node->name] = alloca;
                clearMovedVariable(node->name);
                clearPointerBorrow(node->name);
                variableTypes[node->name] = TypeNode::TYPE_FUNCTION;
                functionTypeVariables[node->name] = inferredType;
                std::string target =
                    resolveFunctionItemTarget(functionItem, inferredType);
                functionItemVariables[node->name] =
                    target.empty() ? std::set<std::string>{}
                                   : std::set<std::string>{target};
                constantVariables.insert(node->name);
                return;
            }
        }
    }

    if(auto* source = dynamic_cast<IdentifierNode*>(node->expression))
    {
        auto runtime = runtimeClosureVariables.find(source->name);
        auto closure = closureVariables.find(source->name);
        if(runtime != runtimeClosureVariables.end() &&
           closure != closureVariables.end() &&
           runtime->second == closure->second)
        {
            if(tryCopyRuntimeClosureValue(node->name, source->name, node->line))
                return;
        }
    }

    // Inline closure: let inc = || { ... }
    if(auto* closureInit = dynamic_cast<ClosureNode*>(node->expression))
    {
        auto* effectiveClosure = contextualizeClosure(
            closureInit,
            dynamic_cast<FunctionTypeNode*>(declaredType));
        if(!effectiveClosure)
            return;
        recordVariableScopeDepth(node->name);
        closureVariables[node->name] = effectiveClosure;
        functionItemVariables[node->name] = {};
        if(tryGenerateRuntimeClosureValue(
               node->name,
               effectiveClosure,
               node->line,
               dynamic_cast<FunctionTypeNode*>(declaredType)))
        {
            if(auto* expected = dynamic_cast<FunctionTypeNode*>(declaredType))
            {
                auto actual = functionTypeVariables.find(node->name);
                if(actual == functionTypeVariables.end() ||
                   typeMangle(actual->second) != typeMangle(expected))
                    reportError(
                        node->line,
                        "closure initializer does not match declared "
                        "function type");
                else
                    functionTypeVariables[node->name] = expected;
            }
            return;
        }
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* ptrType =
            llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
        llvm::AllocaInst* alloca =
            builder.CreateAlloca(ptrType, nullptr, node->name + ".closure");
        builder.CreateStore(
            llvm::ConstantPointerNull::get(
                llvm::cast<llvm::PointerType>(ptrType)),
            alloca);
        namedValues[node->name] = alloca;
        return;
    }

    if(auto* traitObj = dynamic_cast<TraitObjectTypeNode*>(declaredType))
    {
        llvm::Type* traitObjType = getLLVMTypeFromNode(traitObj);
        if(!traitObjType)
        {
            reportError(
                node->line,
                "unknown trait object type: " + traitObj->traitName);
            return;
        }

        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            traitObjType,
            node->name);

        llvm::Value* storedValue = nullptr;
        if(node->expression)
        {
            TypeNode* exprType = getLValueType(node->expression, node->line);
            if(dynamic_cast<TraitObjectTypeNode*>(exprType))
            {
                storedValue = generateExpression(node->expression);
                storedValue = coerceTraitObjectValue(
                    storedValue,
                    traitObjType,
                    node->line);
            }
            else if(exprType)
                storedValue = buildTraitObjectValue(
                    node->expression,
                    traitObj->traitName,
                    node->line);
            else
            {
                storedValue = generateExpression(node->expression);
                storedValue = coerceTraitObjectValue(
                    storedValue,
                    traitObjType,
                    node->line);
            }
            if(!storedValue)
                return;
        }
        else
        {
            storedValue = llvm::Constant::getNullValue(traitObjType);
        }

        storedValue = applyStructCopySemantics(storedValue);
        recordVariableScopeDepth(node->name);
        builder.CreateStore(storedValue, alloca);
        if(node->expression)
            consumeMoveFromExpression(
                node->expression,
                node->line,
                "initializing '" + node->name + "'");
        clearMovedVariable(node->name);
        clearPointerBorrow(node->name);
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_TRAIT_OBJECT;
        traitObjectVariableTypes[node->name] = traitObj->traitName;
        constantVariables.insert(node->name);
        return;
    }

    // For list/array-fill initializers with a declared element type, pass that
    // type to the generator so integer literals (always i64) are coerced to the
    // declared size (e.g., i32), preventing stride mismatches during iteration.
    llvm::Value* initValue = nullptr;
    if(auto* genListType = dynamic_cast<GenericListTypeNode*>(declaredType))
    {
        llvm::Type* declElem = getLLVMTypeFromNode(genListType->elementType);
        if(auto* listLit = dynamic_cast<ListLiteralNode*>(node->expression))
            initValue = generateListLiteral(
                listLit,
                declElem,
                genListType->elementType);
        else if(auto* arrFill = dynamic_cast<ArrayFillNode*>(node->expression))
            initValue = generateArrayFill(arrFill, declElem);
    }
    if(!initValue)
        initValue = generateExpression(node->expression, declaredType);
    if(!initValue)
        return;
    initValue = applyBooleanBranchPrediction(
        initValue,
        node->branchPrediction,
        node->line,
        node->col);
    if(!initValue)
        return;
    // For `let r = &s` where s is a string: getLValuePointer returns the alloca
    // (char**). Load the actual char* so the borrow variable behaves like a
    // normal string value when passed to println! / strcmp / etc.
    if(auto* unary = dynamic_cast<UnaryOpNode*>(node->expression))
    {
        if(unary->op == UnaryOpNode::OP_ADDR ||
           unary->op == UnaryOpNode::OP_ADDR_MUT)
        {
            if(auto* id = dynamic_cast<IdentifierNode*>(unary->operand))
            {
                auto typeIt = variableTypes.find(id->name);
                if(typeIt != variableTypes.end() &&
                   typeIt->second == TypeNode::TYPE_STRING)
                {
                    initValue = builder.CreateLoad(
                        initValue->getType(),
                        initValue,
                        id->name + ".str_borrow");
                }
            }
        }
    }
    consumeMoveFromExpression(
        node->expression,
        node->line,
        "initializing '" + node->name + "'");
    recordVariableScopeDepth(node->name);
    clearMovedVariable(node->name);
    clearPointerBorrow(node->name);
    if(auto* callableType = dynamic_cast<FunctionTypeNode*>(declaredType))
    {
        if(auto* functionItem = dynamic_cast<IdentifierNode*>(node->expression))
        {
            auto copied = functionItemVariables.find(functionItem->name);
            if(copied != functionItemVariables.end())
                functionItemVariables[node->name] = copied->second;
            else
            {
                std::string target =
                    resolveFunctionItemTarget(functionItem, callableType);
                functionItemVariables[node->name] =
                    target.empty() ? std::set<std::string>{}
                                   : std::set<std::string>{target};
            }
        }
        else
            functionItemVariables[node->name] = {};
    }

    if(!declaredType)
    {
        llvm::Function* currentFunction = builder.GetInsertBlock()->getParent();
        llvm::AllocaInst* alloca =
            initValue->getType()->isStructTy()
                ? createEntryBlockAlloca(
                      currentFunction,
                      initValue->getType(),
                      node->name)
                : builder
                      .CreateAlloca(initValue->getType(), nullptr, node->name);
        initValue = applyStructCopySemantics(initValue);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;

        auto infer_kind_from_expr =
            [&](ExpressionNode* expr) -> TypeNode::TypeKind
        {
            if(dynamic_cast<IntLiteralNode*>(expr))
                return TypeNode::TYPE_I64; // generateIntLiteral always emits
                                           // i64
            if(dynamic_cast<BoolLiteralNode*>(expr))
                return TypeNode::TYPE_BOOL;
            if(dynamic_cast<FloatLiteralNode*>(expr))
                return TypeNode::TYPE_FLOAT;
            if(dynamic_cast<DoubleLiteralNode*>(expr))
                return TypeNode::TYPE_DOUBLE;
            if(dynamic_cast<StringLiteralNode*>(expr))
                return TypeNode::TYPE_STRING;
            if(dynamic_cast<ListLiteralNode*>(expr))
                return TypeNode::TYPE_LIST;
            if(dynamic_cast<MapLiteralNode*>(expr))
                return TypeNode::TYPE_MAP;
            if(dynamic_cast<TupleLiteralNode*>(expr))
                return TypeNode::TYPE_TUPLE;
            if(dynamic_cast<StructLiteralNode*>(expr))
                return TypeNode::TYPE_STRUCT;
            if(auto* id = dynamic_cast<IdentifierNode*>(expr))
            {
                auto it = variableTypes.find(id->name);
                if(it != variableTypes.end())
                    return it->second;
            }
            if(auto* field = dynamic_cast<FieldAccessNode*>(expr))
            {
                TypeNode* fieldType = getLValueType(field, node->line);
                if(fieldType)
                    return fieldType->kind;
            }
            if(auto* call = dynamic_cast<FunctionCallNode*>(expr))
            {
                if(auto* returnType = dynamic_cast<FunctionTypeNode*>(
                       getLValueType(call, node->line)))
                    return returnType->kind;
                if(call->name == "String::new" ||
                   call->name == "String::with_capacity" ||
                   call->name == "String::from" ||
                   call->name == "String::to_utf8")
                    return TypeNode::TYPE_STRING;
                if(call->name == "Vec::new")
                    return TypeNode::TYPE_LIST;
            }
            if(auto* bin = dynamic_cast<BinaryOpNode*>(expr))
            {
                if(bin->op == BinaryOpNode::OP_PLUS)
                {
                    TypeNode::TypeKind lhsKind =
                        getExpressionTypeKind(bin->left, variableTypes);
                    TypeNode::TypeKind rhsKind =
                        getExpressionTypeKind(bin->right, variableTypes);
                    bool lhsIsString = lhsKind == TypeNode::TYPE_STRING ||
                                       lhsKind == TypeNode::TYPE_STR8 ||
                                       lhsKind == TypeNode::TYPE_STR16;
                    bool rhsIsString = rhsKind == TypeNode::TYPE_STRING ||
                                       rhsKind == TypeNode::TYPE_STR8 ||
                                       rhsKind == TypeNode::TYPE_STR16;
                    if(lhsIsString && rhsIsString && lhsKind == rhsKind)
                        return lhsKind;
                }
            }
            if(auto* mc = dynamic_cast<MethodCallNode*>(expr))
            {
                if(mc->methodName == "clone")
                    return TypeNode::TYPE_STRING;
            }
            if(auto* unary = dynamic_cast<UnaryOpNode*>(expr))
            {
                if(unary->op == UnaryOpNode::OP_ADDR ||
                   unary->op == UnaryOpNode::OP_ADDR_MUT)
                {
                    if(auto* id = dynamic_cast<IdentifierNode*>(unary->operand))
                    {
                        auto tit = variableTypes.find(id->name);
                        if(tit != variableTypes.end() &&
                           (tit->second == TypeNode::TYPE_STRING ||
                            tit->second == TypeNode::TYPE_STR8 ||
                            tit->second == TypeNode::TYPE_STR16))
                            return tit->second;
                    }
                }
            }

            llvm::Type* t = initValue->getType();
            if(t->isIntegerTy(1))
                return TypeNode::TYPE_BOOL;
            if(t->isFloatingPointTy())
            {
                if(t->isFloatTy())
                    return TypeNode::TYPE_FLOAT;
                if(t->isDoubleTy())
                    return TypeNode::TYPE_DOUBLE;
            }
            if(t->isPointerTy())
                return TypeNode::TYPE_PTR;
            if(t->isStructTy())
                return TypeNode::TYPE_STRUCT;
            return TypeNode::TYPE_INT;
        };

        TypeNode::TypeKind inferredKind =
            infer_kind_from_expr(node->expression);
        variableTypes[node->name] = inferredKind;

        if(auto* id = dynamic_cast<IdentifierNode*>(node->expression))
        {
            auto functionType = functionTypeVariables.find(id->name);
            if(functionType != functionTypeVariables.end())
                functionTypeVariables[node->name] = functionType->second;
            auto functionItem = functionItemVariables.find(id->name);
            if(functionItem != functionItemVariables.end())
                functionItemVariables[node->name] = functionItem->second;
            auto sit = structVariableTypes.find(id->name);
            if(sit != structVariableTypes.end())
            {
                structVariableTypes[node->name] = sit->second;
                registerStructCleanupIfNeeded(node->name, sit->second);
            }
            auto eit = enumVariableTypes.find(id->name);
            if(eit != enumVariableTypes.end())
            {
                enumVariableTypes[node->name] = eit->second;
            }
            auto lit = listElementTypes.find(id->name);
            if(lit != listElementTypes.end())
                listElementTypes[node->name] = lit->second;
            auto capIt = arrayCapacities.find(id->name);
            if(capIt != arrayCapacities.end())
            {
                arrayCapacities[node->name] = capIt->second;
                auto lenIt = arrayKnownLengths.find(id->name);
                if(lenIt != arrayKnownLengths.end())
                    arrayKnownLengths[node->name] = lenIt->second;
                else
                    arrayKnownLengths.erase(node->name);
            }
            auto mit = mapKeyValueTypes.find(id->name);
            if(mit != mapKeyValueTypes.end())
                mapKeyValueTypes[node->name] = mit->second;
            auto tit = tupleElementTypes.find(id->name);
            if(tit != tupleElementTypes.end())
                tupleElementTypes[node->name] = tit->second;
            auto pit = pointerElementTypes.find(id->name);
            if(pit != pointerElementTypes.end())
                pointerElementTypes[node->name] = pit->second;
            auto pnit = pointerKnownNull.find(id->name);
            if(pnit != pointerKnownNull.end())
                pointerKnownNull[node->name] = pnit->second;
            else
                pointerKnownNull.erase(node->name);
        }

        if(TypeNode* inferredExprType =
               getLValueType(node->expression, node->line))
        {
            if(auto* structRef =
                   dynamic_cast<StructTypeRefNode*>(inferredExprType))
            {
                std::string resolvedEnumName =
                    resolveVisibleEnumName(structRef->structName);
                if(!resolvedEnumName.empty())
                {
                    TypeNode::TypeKind baseKind = TypeNode::TYPE_I32;
                    auto baseIt = enumBaseTypes.find(resolvedEnumName);
                    if(baseIt != enumBaseTypes.end())
                        baseKind = baseIt->second;
                    variableTypes[node->name] = baseKind;
                    enumVariableTypes[node->name] = resolvedEnumName;
                }
                else
                {
                    variableTypes[node->name] = TypeNode::TYPE_STRUCT;
                    structVariableTypes[node->name] = structRef->structName;
                    registerStructCleanupIfNeeded(
                        node->name,
                        structRef->structName);
                }
            }
            else if(
                auto* genStructRef =
                    dynamic_cast<GenericStructTypeRefNode*>(inferredExprType))
            {
                std::string mangledName = getOrCreateMonomorphizedStruct(
                    genStructRef->structName,
                    genStructRef->typeArgs);
                variableTypes[node->name] = TypeNode::TYPE_STRUCT;
                structVariableTypes[node->name] = mangledName;
                registerStructCleanupIfNeeded(node->name, mangledName);
            }
            else if(
                auto* genListType =
                    dynamic_cast<GenericListTypeNode*>(inferredExprType))
            {
                variableTypes[node->name] = TypeNode::TYPE_LIST;
                listElementTypes[node->name] = genListType->elementType;
                if(auto* arrayType = dynamic_cast<ArrayTypeNode*>(genListType))
                {
                    arrayCapacities[node->name] = arrayType->capacity;
                    if(auto size =
                           fixedArrayExpressionKnownLength(node->expression))
                        arrayKnownLengths[node->name] = *size;
                    else
                        arrayKnownLengths.erase(node->name);
                }
            }
            else if(
                auto* mapType = dynamic_cast<MapTypeNode*>(inferredExprType))
            {
                variableTypes[node->name] = TypeNode::TYPE_MAP;
                mapKeyValueTypes[node->name] =
                    std::make_pair(mapType->keyType, mapType->valueType);
            }
            else if(
                auto* tupleType =
                    dynamic_cast<TupleTypeNode*>(inferredExprType))
            {
                variableTypes[node->name] = TypeNode::TYPE_TUPLE;
                std::vector<TypeNode*> elemTypes;
                if(tupleType->elementTypes)
                {
                    for(auto* t : tupleType->elementTypes->types)
                        elemTypes.push_back(t);
                }
                tupleElementTypes[node->name] = elemTypes;
            }
            else if(
                auto* ptrType =
                    dynamic_cast<PointerTypeNode*>(inferredExprType))
            {
                variableTypes[node->name] = TypeNode::TYPE_PTR;
                pointerElementTypes[node->name] = ptrType->elementType;
                if(auto knownNull =
                       pointerExpressionKnownNull(node->expression))
                    pointerKnownNull[node->name] = *knownNull;
                else
                    pointerKnownNull.erase(node->name);
            }
            else if(
                auto* callableType =
                    dynamic_cast<FunctionTypeNode*>(inferredExprType))
            {
                variableTypes[node->name] = TypeNode::TYPE_FUNCTION;
                functionTypeVariables[node->name] =
                    static_cast<FunctionTypeNode*>(cloneTypeNode(callableType));
            }
        }

        if(auto* call = dynamic_cast<FunctionCallNode*>(node->expression))
        {
            if(call->name == "String::new" ||
               call->name == "String::with_capacity" ||
               call->name == "String::from" || call->name == "String::to_utf8")
            {
                variableTypes[node->name] = TypeNode::TYPE_STRING;
            }
            if(call->name == "Vec::new")
            {
                variableTypes[node->name] = TypeNode::TYPE_LIST;
            }
        }
        if(auto* mc2 = dynamic_cast<MethodCallNode*>(node->expression))
        {
            if(mc2->methodName == "clone")
                variableTypes[node->name] = TypeNode::TYPE_STRING;
        }
        if(auto* enumLit = dynamic_cast<EnumLiteralNode*>(node->expression))
        {
            enumVariableTypes[node->name] = enumLit->enumName;
            std::string resolvedEnumName =
                resolveVisibleEnumName(enumLit->enumName);
            auto baseIt = enumBaseTypes.find(resolvedEnumName);
            if(baseIt != enumBaseTypes.end())
                variableTypes[node->name] = baseIt->second;
        }

        if(auto* listLit = dynamic_cast<ListLiteralNode*>(node->expression))
        {
            variableTypes[node->name] = TypeNode::TYPE_LIST;
            TypeNode::TypeKind elemKind = TypeNode::TYPE_I64;
            if(listLit->elements && !listLit->elements->elements.empty())
                elemKind = infer_kind_from_expr(listLit->elements->elements[0]);
            listElementTypes[node->name] =
                static_cast<TypeNode*>(create_type_node(elemKind));
        }
        else if(auto* arrFill2 = dynamic_cast<ArrayFillNode*>(node->expression))
        {
            variableTypes[node->name] = TypeNode::TYPE_LIST;
            TypeNode::TypeKind elemKind = TypeNode::TYPE_I64;
            if(arrFill2->value)
                elemKind = infer_kind_from_expr(arrFill2->value);
            listElementTypes[node->name] =
                static_cast<TypeNode*>(create_type_node(elemKind));
        }
        else if(auto* mapLit = dynamic_cast<MapLiteralNode*>(node->expression))
        {
            variableTypes[node->name] = TypeNode::TYPE_MAP;
            TypeNode::TypeKind keyKind = TypeNode::TYPE_INT;
            TypeNode::TypeKind valKind = TypeNode::TYPE_INT;
            if(mapLit->entries && !mapLit->entries->entries.empty())
            {
                auto* first = mapLit->entries->entries[0];
                keyKind = infer_kind_from_expr(first->key);
                valKind = infer_kind_from_expr(first->value);
            }
            mapKeyValueTypes[node->name] = std::make_pair(
                static_cast<TypeNode*>(create_type_node(keyKind)),
                static_cast<TypeNode*>(create_type_node(valKind)));
        }
        else if(
            auto* tupleLit = dynamic_cast<TupleLiteralNode*>(node->expression))
        {
            variableTypes[node->name] = TypeNode::TYPE_TUPLE;
            std::vector<TypeNode*> elems;
            if(tupleLit->elements)
            {
                for(auto* e : tupleLit->elements->elements)
                {
                    elems.push_back(
                        static_cast<TypeNode*>(
                            create_type_node(infer_kind_from_expr(e))));
                }
            }
            tupleElementTypes[node->name] = elems;
        }
        else if(
            auto* structLit =
                dynamic_cast<StructLiteralNode*>(node->expression))
        {
            variableTypes[node->name] = TypeNode::TYPE_STRUCT;
            structVariableTypes[node->name] = structLit->structName;
            registerStructCleanupIfNeeded(node->name, structLit->structName);
        }
        else if(variableTypes[node->name] == TypeNode::TYPE_PTR)
        {
            pointerElementTypes[node->name] =
                static_cast<TypeNode*>(create_type_node(TypeNode::TYPE_I8));
            if(auto knownNull = pointerExpressionKnownNull(node->expression))
                pointerKnownNull[node->name] = *knownNull;
            else
                pointerKnownNull.erase(node->name);
        }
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

        constantVariables.insert(node->name);
        return;
    }

    // Handle generic struct type reference (e.g., Pair<i32, i64>)
    if(auto* genStructRef =
           dynamic_cast<GenericStructTypeRefNode*>(declaredType))
    {
        // Get or create the monomorphized struct type
        std::string mangledName = getOrCreateMonomorphizedStruct(
            genStructRef->structName,
            genStructRef->typeArgs);

        llvm::Type* structType = getStructType(mangledName);
        if(!structType)
        {
            reportError(
                node->line,
                "failed to monomorphize struct: " + genStructRef->structName);
            return;
        }

        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            structType,
            node->name);
        initValue = applyStructCopySemantics(initValue, genStructRef);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_STRUCT;
        structVariableTypes[node->name] = mangledName;
        registerStructCleanupIfNeeded(node->name, mangledName);
        constantVariables.insert(node->name);
        return;
    }

    // Handle generic list type
    if(auto* genListType = dynamic_cast<GenericListTypeNode*>(declaredType))
    {
        // Store element type for iteration
        listElementTypes[node->name] = genListType->elementType;
        if(auto* arrayType = dynamic_cast<ArrayTypeNode*>(genListType))
        {
            arrayCapacities[node->name] = arrayType->capacity;
            if(auto* multiarrayType =
                   dynamic_cast<MultiArrayTypeNode*>(arrayType))
                multiarrayMutability[node->name] =
                    multiarrayType->elementsMutable;
            else
                multiarrayMutability.erase(node->name);
            if(auto size = fixedArrayExpressionKnownLength(node->expression))
                arrayKnownLengths[node->name] = *size;
            else
                arrayKnownLengths.erase(node->name);
        }

        // List struct type: { i64, ptr }
        llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* ptrType = llvm::PointerType::get(
            getLLVMType(genListType->elementType->kind),
            0);
#endif
        std::vector<llvm::Type*> listStructTypes = {i64Type, ptrType};
        llvm::StructType* listStructType =
            llvm::StructType::get(context, listStructTypes);

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(listStructType, nullptr, node->name);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_LIST;
        constantVariables.insert(node->name);
        return;
    }

    // Handle map type
    if(auto* mapType = dynamic_cast<MapTypeNode*>(declaredType))
    {
        // Store key/value types
        mapKeyValueTypes[node->name] =
            std::make_pair(mapType->keyType, mapType->valueType);

        // Map struct type: { i64, ptr, ptr }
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

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(mapStructType, nullptr, node->name);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_MAP;
        constantVariables.insert(node->name);
        return;
    }

    // Stored references, like pointers, retain their pointee type and borrow.
    auto* referenceType = dynamic_cast<ReferenceTypeNode*>(declaredType);
    auto* ptrType = dynamic_cast<PointerTypeNode*>(declaredType);
    if(ptrType || referenceType)
    {
        TypeNode* elementType =
            ptrType ? ptrType->elementType : referenceType->elementType;
        ExpressionNode* initializer = node->expression;
        if(referenceType)
        {
            auto* address = dynamic_cast<UnaryOpNode*>(initializer);
            if(!address ||
               (address->op != UnaryOpNode::OP_ADDR &&
                address->op != UnaryOpNode::OP_ADDR_MUT) ||
               (referenceType->isMutable &&
                address->op != UnaryOpNode::OP_ADDR_MUT))
            {
                reportError(
                    node->line,
                    "reference binding requires a matching borrow initializer");
                return;
            }
            TypeNode* actual = getLValueType(address->operand, node->line);
            if(!actual || typeMangle(actual) != typeMangle(elementType))
            {
                reportError(
                    node->line,
                    "reference initializer has incompatible pointee type");
                return;
            }
        }
        pointerElementTypes[node->name] = elementType;

        llvm::Type* llvmPtrType = getLLVMTypeFromNode(declaredType);
        if(!llvmPtrType)
            return;

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(llvmPtrType, nullptr, node->name);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;
        variableTypes[node->name] =
            referenceType ? referenceType->kind : TypeNode::TYPE_PTR;
        if(auto knownNull = pointerExpressionKnownNull(node->expression))
            pointerKnownNull[node->name] = *knownNull;
        else
            pointerKnownNull.erase(node->name);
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
        constantVariables.insert(node->name);
        return;
    }

    // Handle tuple type
    if(auto* tupleType = dynamic_cast<TupleTypeNode*>(declaredType))
    {
        // Store element types for tuple access
        std::vector<TypeNode*> elemTypes;
        for(auto* t : tupleType->elementTypes->types)
        {
            elemTypes.push_back(t);
        }
        tupleElementTypes[node->name] = elemTypes;

        // Create LLVM struct type for tuple based on declared types
        std::vector<llvm::Type*> tupleTypes;
        for(auto* t : tupleType->elementTypes->types)
        {
            llvm::Type* elemType = getLLVMTypeFromNode(t);
            if(!elemType)
            {
                reportError(node->line, "invalid type in tuple");
                return;
            }
            tupleTypes.push_back(elemType);
        }
        llvm::StructType* tupleStructType =
            llvm::StructType::get(context, tupleTypes);

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(tupleStructType, nullptr, node->name);

        // Convert tuple literal elements to match declared types
        if(auto* tupleLit = dynamic_cast<TupleLiteralNode*>(node->expression))
        {
            // Build tuple with proper type conversions.
            // Use CreateExtractValue from the already-generated initValue so
            // each element is generated exactly once (consumeMoveFromExpression
            // has already run and marked MoveOnly sources as moved).
            llvm::Value* tupleVal = llvm::UndefValue::get(tupleStructType);

            for(size_t i = 0; i < tupleLit->elements->elements.size() &&
                              i < tupleType->elementTypes->types.size();
                ++i)
            {
                llvm::Value* elemVal = builder.CreateExtractValue(
                    initValue,
                    {static_cast<unsigned>(i)},
                    "tuple.extract");
                if(!elemVal)
                    return;

                llvm::Type* targetElemType = tupleTypes[i];
                llvm::Type* sourceElemType = elemVal->getType();

                // Convert if needed (only for primitive types)
                if(sourceElemType != targetElemType)
                {
                    if(sourceElemType->isIntegerTy() &&
                       targetElemType->isIntegerTy())
                    {
                        unsigned srcBits = sourceElemType->getIntegerBitWidth();
                        unsigned dstBits = targetElemType->getIntegerBitWidth();
                        if(srcBits > dstBits)
                        {
                            elemVal = builder.CreateTrunc(
                                elemVal,
                                targetElemType,
                                "trunc");
                        }
                        else if(srcBits < dstBits)
                        {
                            elemVal = builder.CreateSExt(
                                elemVal,
                                targetElemType,
                                "sext");
                        }
                    }
                    else if(
                        sourceElemType->isIntegerTy() &&
                        targetElemType->isFloatingPointTy())
                    {
                        elemVal = builder.CreateSIToFP(
                            elemVal,
                            targetElemType,
                            "sitofp");
                    }
                    else if(
                        sourceElemType->isFloatingPointTy() &&
                        targetElemType->isIntegerTy())
                    {
                        elemVal = builder.CreateFPToSI(
                            elemVal,
                            targetElemType,
                            "fptosi");
                    }
                    else if(
                        sourceElemType->isFloatingPointTy() &&
                        targetElemType->isFloatingPointTy())
                    {
                        elemVal = builder.CreateFPCast(
                            elemVal,
                            targetElemType,
                            "fpcast");
                    }
                    // For struct types and other complex types, no conversion
                    // needed if types match
                }

                tupleVal = builder.CreateInsertValue(
                    tupleVal,
                    elemVal,
                    static_cast<unsigned>(i),
                    "tuple.elem");
            }

            builder.CreateStore(tupleVal, alloca);
        }
        else
        {
            // Not a literal, just store (may fail if types mismatch)
            builder.CreateStore(initValue, alloca);
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_TUPLE;
        constantVariables.insert(node->name);
        return;
    }

    // Handle struct type reference
    if(auto* structRef = dynamic_cast<StructTypeRefNode*>(declaredType))
    {
        std::string resolvedEnumName =
            resolveVisibleEnumName(structRef->structName);
        if(!resolvedEnumName.empty())
        {
            TypeNode::TypeKind baseKind = TypeNode::TYPE_I32;
            auto baseIt = enumBaseTypes.find(resolvedEnumName);
            if(baseIt != enumBaseTypes.end())
                baseKind = baseIt->second;

            llvm::Type* targetType = getLLVMType(baseKind);
            llvm::AllocaInst* alloca =
                builder.CreateAlloca(targetType, nullptr, node->name);

            // The initializer was generated above; generating it again would
            // repeat its side effects (e.g. a method call running twice).
            if(!initValue)
            {
                if(Helpers::isEnumStringType(baseKind))
                {
                    initValue = llvm::ConstantPointerNull::get(
                        llvm::cast<llvm::PointerType>(targetType));
                }
                else
                {
                    initValue = llvm::ConstantInt::get(targetType, 0, true);
                }
            }

            if(initValue->getType() != targetType)
            {
                if(Helpers::isEnumStringType(baseKind) &&
                   initValue->getType()->isPointerTy())
                {
                    initValue = builder.CreateBitCast(
                        initValue,
                        targetType,
                        "enum.cast.ptr");
                }
                else if(initValue->getType()->isIntegerTy())
                {
                    initValue = builder.CreateIntCast(
                        initValue,
                        targetType,
                        !Helpers::enumIsUnsigned(baseKind),
                        Helpers::enumIsUnsigned(baseKind) ? "enum.cast.u"
                                                          : "enum.cast.s");
                }
                else
                {
                    reportError(
                        node->line,
                        Helpers::isEnumStringType(baseKind)
                            ? "enum initializer must be str8"
                            : "enum initializer must be integer");
                    return;
                }
            }

            initValue = applyStructCopySemantics(initValue, declaredType);
            builder.CreateStore(initValue, alloca);
            namedValues[node->name] = alloca;
            variableTypes[node->name] = baseKind;
            enumVariableTypes[node->name] = resolvedEnumName;
            constantVariables.insert(node->name);
            return;
        }

        std::string resolvedStructName =
            resolveVisibleStructName(structRef->structName);
        llvm::Type* structType = getStructType(resolvedStructName);
        if(!structType)
        {
            reportError(
                node->line,
                "unknown struct type: " + structRef->structName);
            return;
        }

        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            structType,
            node->name);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_STRUCT;
        structVariableTypes[node->name] = resolvedStructName;
        registerStructCleanupIfNeeded(node->name, resolvedStructName);
        constantVariables.insert(node->name);
        return;
    }

    if(auto* functionType = dynamic_cast<FunctionTypeNode*>(declaredType))
    {
        llvm::Type* callableType = getLLVMTypeFromNode(functionType);
        if(!callableType || initValue->getType() != callableType)
        {
            reportError(
                node->line,
                "initializer does not match callable type for '" + node->name +
                    "'");
            return;
        }
        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            callableType,
            node->name);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_FUNCTION;
        constantVariables.insert(node->name);
        return;
    }

    llvm::Type* targetType = getLLVMType(declaredType->kind);
    llvm::AllocaInst* alloca =
        builder.CreateAlloca(targetType, nullptr, node->name);

    // Convert init value to target type if necessary
    llvm::Type* initType = initValue->getType();
    if(initType != targetType)
    {
        if(initType->isIntegerTy() && targetType->isIntegerTy())
        {
            unsigned initBits = initType->getIntegerBitWidth();
            unsigned targetBits = targetType->getIntegerBitWidth();
            if(initBits > targetBits)
            {
                // Truncate (e.g., i64 -> i8)
                initValue = builder.CreateTrunc(initValue, targetType, "trunc");
            }
            else if(initBits < targetBits)
            {
                // Extend - use ZExt for unsigned target, SExt for signed
                if(isUnsignedType(declaredType->kind))
                {
                    initValue =
                        builder.CreateZExt(initValue, targetType, "zext");
                }
                else
                {
                    initValue =
                        builder.CreateSExt(initValue, targetType, "sext");
                }
            }
        }
        else if(initType->isIntegerTy() && targetType->isFloatingPointTy())
        {
            initValue = integerToFloatingPoint(
                initValue,
                targetType,
                node->expression,
                node->line,
                "sitofp");
        }
        else if(initType->isFloatingPointTy() && targetType->isIntegerTy())
        {
            initValue = builder.CreateFPToSI(initValue, targetType, "fptosi");
        }
        else if(
            initType->isFloatingPointTy() && targetType->isFloatingPointTy())
        {
            initValue = builder.CreateFPCast(initValue, targetType, "fpcast");
        }
    }

    builder.CreateStore(initValue, alloca);
    namedValues[node->name] = alloca;
    variableTypes[node->name] = declaredType->kind;

    // Mark this variable as constant (declared with 'let')
    constantVariables.insert(node->name);
}

void CodeGenerator::generateCexprDeclaration(
    CexprDeclNode* node,
    bool emitRuntimeBinding)
{
    if(!node)
        return;
    if(!node->type)
    {
        reportError(node->line, "cexpr declaration requires an explicit type");
        return;
    }
    if(!node->expression)
    {
        reportError(node->line, "cexpr declaration requires an initializer");
        return;
    }

    ConstexprValue value;
    std::string errorMessage;
    const std::string savedModule = currentModule;
    if(!node->sourceModule.empty())
        currentModule = node->sourceModule;
    const bool evaluated = evalConstexprExpression(
        node->expression,
        value,
        &errorMessage,
        nullptr,
        0);
    currentModule = savedModule;
    if(!evaluated)
    {
        reportError(
            node->line,
            errorMessage.empty() ? "cexpr declaration requires a compile-time "
                                   "expression"
                                 : errorMessage);
        return;
    }
    if(!coerceConstexprValueToKind(
           value,
           node->type->kind,
           &errorMessage,
           "cexpr declarations"))
    {
        reportError(node->line, errorMessage);
        return;
    }

    constexprValues[node->name] = value;
    if(!emitRuntimeBinding)
        return;

    llvm::Constant* initValue =
        buildLLVMConstantFromConstexprValue(value, node->type, node->line);
    if(!initValue)
        return;
    llvm::Function* currentFunction = builder.GetInsertBlock()->getParent();
    llvm::AllocaInst* alloca = createEntryBlockAlloca(
        currentFunction,
        initValue->getType(),
        node->name);
    builder.CreateStore(initValue, alloca);
    namedValues[node->name] = alloca;
    variableTypes[node->name] =
        Helpers::normalizeInferredKind(node->type->kind);
    constantVariables.insert(node->name);
    recordVariableScopeDepth(node->name);
}

void CodeGenerator::generateVarDeclaration(VarDeclNode* node)
{
    if(node->isCinit)
    {
        generateCinitVarDeclaration(node);
        return;
    }
    TypeNode* declaredType = node->type;
    if(!declaredType)
        if(auto* call = dynamic_cast<FunctionCallNode*>(node->initExpr))
            if(isHardwareIntrinsic(call->name))
                declaredType = hardwareIntrinsicType(call);
    if(dynamic_cast<ReferenceTypeNode*>(declaredType) &&
       (node->isGlobalStorage || node->isStaticStorage))
    {
        reportError(
            node->line,
            "reference bindings require local initialized storage");
        return;
    }
    if(declaredType && !activeFunctionTypeBindings.empty())
    {
        std::vector<std::string> typeParams;
        std::vector<TypeNode*> typeArgs;
        for(const auto& binding : activeFunctionTypeBindings)
        {
            typeParams.push_back(binding.first);
            typeArgs.push_back(binding.second);
        }
        declaredType = substituteTypeParams(declaredType, typeParams, typeArgs);
    }
    if(auto* fixed = dynamic_cast<FixedArrayTypeNode*>(declaredType))
    {
        recordScopedPointerVariable(node->name);
        generateFixedArrayDeclaration(
            node->name,
            fixed,
            node->initExpr,
            false,
            node->line);
        return;
    }
    recordScopedPointerVariable(node->name);
    enumVariableTypes.erase(node->name);
    clearPointerBorrow(node->name);
    // `var` is always mutable, including when shadowing a previous `let`.
    constantVariables.erase(node->name);
    if(auto* functionType = dynamic_cast<FunctionTypeNode*>(declaredType))
        functionTypeVariables[node->name] = functionType;

    if(!validateFixedArrayInitializer(declaredType, node->initExpr, node->line))
        return;
    if(!validateBooleanBranchPrediction(
           node->branchPrediction,
           declaredType,
           node->initExpr,
           node->line,
           node->col))
        return;

    if(!declaredType && !node->isGlobalStorage && !node->isStaticStorage)
    {
        if(auto* functionItem = dynamic_cast<IdentifierNode*>(node->initExpr))
        {
            if(functionOverloads.count(functionItem->name) &&
               !namedValues.count(functionItem->name) &&
               !globalNamedValues.count(functionItem->name))
            {
                FunctionTypeNode* inferredType =
                    inferFunctionItemType(functionItem);
                if(!inferredType)
                    return;
                llvm::Value* initValue =
                    generateFunctionItemValue(functionItem, inferredType);
                llvm::Type* storageType = getLLVMTypeFromNode(inferredType);
                if(!initValue || !storageType ||
                   initValue->getType() != storageType)
                {
                    if(initValue)
                        reportError(
                            node->line,
                            "cannot store inferred function item '" +
                                functionItem->name + "'");
                    return;
                }
                llvm::AllocaInst* alloca = createEntryBlockAlloca(
                    builder.GetInsertBlock()->getParent(),
                    storageType,
                    node->name);
                builder.CreateStore(initValue, alloca);
                namedValues[node->name] = alloca;
                clearMovedVariable(node->name);
                variableTypes[node->name] = TypeNode::TYPE_FUNCTION;
                functionTypeVariables[node->name] = inferredType;
                recordVariableScopeDepth(node->name);
                return;
            }
        }
    }

    if(auto* source = dynamic_cast<IdentifierNode*>(node->initExpr))
    {
        auto runtime = runtimeClosureVariables.find(source->name);
        auto closure = closureVariables.find(source->name);
        if(runtime != runtimeClosureVariables.end() &&
           closure != closureVariables.end() &&
           runtime->second == closure->second)
        {
            if(tryCopyRuntimeClosureValue(node->name, source->name, node->line))
                return;
        }
    }

    if((node->isStaticStorage || node->isGlobalStorage) &&
       dynamic_cast<ClosureNode*>(node->initExpr))
    {
        reportError(
            node->line,
            "a closure with a stack environment cannot be stored in "
            "global or static storage");
        return;
    }

    if(auto* traitObj = dynamic_cast<TraitObjectTypeNode*>(declaredType))
    {
        llvm::Type* traitObjType = getLLVMTypeFromNode(traitObj);
        if(!traitObjType)
        {
            reportError(
                node->line,
                "unknown trait object type: " + traitObj->traitName);
            return;
        }

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(traitObjType, nullptr, node->name);
        llvm::Value* storedValue = nullptr;
        if(node->initExpr)
        {
            TypeNode* exprType = getLValueType(node->initExpr, node->line);
            if(dynamic_cast<TraitObjectTypeNode*>(exprType))
            {
                storedValue = generateExpression(node->initExpr);
                storedValue = coerceTraitObjectValue(
                    storedValue,
                    traitObjType,
                    node->line);
            }
            else if(exprType)
                storedValue = buildTraitObjectValue(
                    node->initExpr,
                    traitObj->traitName,
                    node->line);
            else
            {
                storedValue = generateExpression(node->initExpr);
                storedValue = coerceTraitObjectValue(
                    storedValue,
                    traitObjType,
                    node->line);
            }
            if(!storedValue)
                return;
        }
        else
        {
            storedValue = llvm::Constant::getNullValue(traitObjType);
        }
        storedValue = applyStructCopySemantics(storedValue);
        builder.CreateStore(storedValue, alloca);
        if(node->initExpr)
            consumeMoveFromExpression(
                node->initExpr,
                node->line,
                "initializing '" + node->name + "'");
        clearMovedVariable(node->name);
        namedValues[node->name] = alloca;
        recordVariableScopeDepth(node->name);
        variableTypes[node->name] = TypeNode::TYPE_TRAIT_OBJECT;
        traitObjectVariableTypes[node->name] = traitObj->traitName;
        return;
    }

    if(node->initExpr)
    {
        consumeMoveFromExpression(
            node->initExpr,
            node->line,
            "initializing '" + node->name + "'");
    }
    clearMovedVariable(node->name);
    if(node->isStaticStorage || node->isGlobalStorage)
    {
        if(declaredType && !node->initExpr && !node->isExplicitZeroInit &&
           warnImplicitZeroInit)
        {
            reportWarning(
                node->line,
                node->col,
                "implicit zero-initialization for typed var '" + node->name +
                    "'; use '{}' to make zero-init explicit");
        }
        std::string storageName = node->name;
        if(node->isStaticStorage)
        {
            llvm::Function* fn = builder.GetInsertBlock()
                                     ? builder.GetInsertBlock()->getParent()
                                     : nullptr;
            const std::string owner = fn ? fn->getName().str() : "global";
            storageName = "__mlang_static_" + owner + "_" + node->name;
        }
        else
        {
            storageName = "__mlang_global_" + node->name;
        }

        TypeNode::TypeKind kind = TypeNode::TYPE_INT;
        llvm::Type* targetType = nullptr;
        std::string structTypeName;
        if(declaredType)
        {
            kind = declaredType->kind;
            targetType = getLLVMTypeFromNode(declaredType);
            if(auto* sr = dynamic_cast<StructTypeRefNode*>(declaredType))
            {
                kind = TypeNode::TYPE_STRUCT;
                structTypeName = sr->structName;
            }
            else if(
                auto* gsr =
                    dynamic_cast<GenericStructTypeRefNode*>(declaredType))
            {
                kind = TypeNode::TYPE_STRUCT;
                structTypeName = getOrCreateMonomorphizedStruct(
                    gsr->structName,
                    gsr->typeArgs);
            }
        }

        if(!targetType)
        {
            if(!node->initExpr)
            {
                reportError(
                    node->line,
                    "static/global var declaration without "
                    "type requires initializer");
                return;
            }
            llvm::Value* initValue = generateExpression(node->initExpr);
            if(!initValue)
                return;
            targetType = initValue->getType();
            if(TypeNode* inferredNode =
                   inferExpressionTypeNode(node->initExpr, node->line))
                kind = inferredNode->kind;
            else if(targetType->isIntegerTy(1))
                kind = TypeNode::TYPE_BOOL;
            else if(targetType->isFloatTy())
                kind = TypeNode::TYPE_FLOAT;
            else if(targetType->isDoubleTy())
                kind = TypeNode::TYPE_DOUBLE;
            else if(targetType->isPointerTy())
                kind = TypeNode::TYPE_PTR;
            else
                kind = TypeNode::TYPE_INT;
        }

        auto* gv = module->getGlobalVariable(storageName);
        if(!gv)
        {
            gv = new llvm::GlobalVariable(
                *module,
                targetType,
                false,
                llvm::GlobalValue::InternalLinkage,
                llvm::Constant::getNullValue(targetType),
                storageName);
        }

        if(node->initExpr)
        {
            if(!validateNoEscapingBorrow(
                   node->initExpr,
                   node->line,
                   "store in global/static '" + node->name + "'"))
            {
                return;
            }

            if(node->isStaticStorage)
            {
                std::string guardName = storageName + "__inited";
                auto* guard = module->getGlobalVariable(guardName);
                if(!guard)
                {
                    guard = new llvm::GlobalVariable(
                        *module,
                        llvm::Type::getInt1Ty(context),
                        false,
                        llvm::GlobalValue::InternalLinkage,
                        llvm::ConstantInt::getFalse(context),
                        guardName);
                }

                llvm::Function* fn = builder.GetInsertBlock()->getParent();
                auto* initBB =
                    llvm::BasicBlock::Create(context, "static.init", fn);
                auto* contBB =
                    llvm::BasicBlock::Create(context, "static.cont", fn);
                llvm::Value* isInit = builder.CreateLoad(
                    guard->getValueType(),
                    guard,
                    "static.inited");
                builder.CreateCondBr(isInit, contBB, initBB);

                builder.SetInsertPoint(initBB);
                llvm::Value* initValue = generateExpression(node->initExpr);
                if(!initValue)
                    return;
                if(initValue->getType() != targetType)
                {
                    if(initValue->getType()->isIntegerTy() &&
                       targetType->isIntegerTy())
                        initValue = builder.CreateSExtOrTrunc(
                            initValue,
                            targetType,
                            "static.cast");
                    else if(
                        initValue->getType()->isIntegerTy() &&
                        targetType->isFloatingPointTy())
                        initValue = integerToFloatingPoint(
                            initValue,
                            targetType,
                            node->initExpr,
                            node->line,
                            "static.sitofp");
                    else if(
                        initValue->getType()->isFloatingPointTy() &&
                        targetType->isIntegerTy())
                        initValue = builder.CreateFPToSI(
                            initValue,
                            targetType,
                            "static.fptosi");
                    else if(
                        initValue->getType()->isFloatingPointTy() &&
                        targetType->isFloatingPointTy())
                        initValue = builder.CreateFPCast(
                            initValue,
                            targetType,
                            "static.fpcast");
                    else
                    {
                        reportError(
                            node->line,
                            "type mismatch in static initializer for '" +
                                node->name + "'");
                        return;
                    }
                }
                builder.CreateStore(initValue, gv);
                builder.CreateStore(llvm::ConstantInt::getTrue(context), guard);
                builder.CreateBr(contBB);
                builder.SetInsertPoint(contBB);
            }
            else if(
                auto* cinit = llvm::dyn_cast<llvm::Constant>(
                    generateExpression(node->initExpr)))
            {
                gv->setInitializer(cinit);
            }
            else
            {
                llvm::Value* initValue = generateExpression(node->initExpr);
                if(!initValue)
                    return;
                if(initValue->getType() != targetType)
                {
                    if(initValue->getType()->isIntegerTy() &&
                       targetType->isIntegerTy())
                        initValue = builder.CreateSExtOrTrunc(
                            initValue,
                            targetType,
                            "global.cast");
                    else if(
                        initValue->getType()->isIntegerTy() &&
                        targetType->isFloatingPointTy())
                        initValue = integerToFloatingPoint(
                            initValue,
                            targetType,
                            node->initExpr,
                            node->line,
                            "global.sitofp");
                    else if(
                        initValue->getType()->isFloatingPointTy() &&
                        targetType->isIntegerTy())
                        initValue = builder.CreateFPToSI(
                            initValue,
                            targetType,
                            "global.fptosi");
                    else if(
                        initValue->getType()->isFloatingPointTy() &&
                        targetType->isFloatingPointTy())
                        initValue = builder.CreateFPCast(
                            initValue,
                            targetType,
                            "global.fpcast");
                    else
                    {
                        reportError(
                            node->line,
                            "type mismatch in global initializer for '" +
                                node->name + "'");
                        return;
                    }
                }
                builder.CreateStore(initValue, gv);
            }
        }

        namedValues[node->name] = gv;
        variableTypes[node->name] = kind;
        recordVariableScopeDepth(node->name);
        if(!structTypeName.empty())
            structVariableTypes[node->name] = structTypeName;
        if(node->isGlobalStorage)
        {
            globalNamedValues[node->name] = gv;
            globalVariableTypes[node->name] = kind;
            if(!structTypeName.empty())
                globalStructVariableTypes[node->name] = structTypeName;
        }
        return;
    }

    recordVariableScopeDepth(node->name);
    functionItemVariables.erase(node->name);

    // Inline closure: var inc = || { ... }
    // Store the AST and leave a null-ptr placeholder; no LLVM value generated.
    if(node->initExpr)
    {
        if(auto* closureInit = dynamic_cast<ClosureNode*>(node->initExpr))
        {
            auto* effectiveClosure = contextualizeClosure(
                closureInit,
                dynamic_cast<FunctionTypeNode*>(declaredType));
            if(!effectiveClosure)
                return;
            closureVariables[node->name] = effectiveClosure;
            if(tryGenerateRuntimeClosureValue(
                   node->name,
                   effectiveClosure,
                   node->line,
                   dynamic_cast<FunctionTypeNode*>(declaredType)))
            {
                if(auto* expected =
                       dynamic_cast<FunctionTypeNode*>(declaredType))
                {
                    auto actual = functionTypeVariables.find(node->name);
                    if(actual == functionTypeVariables.end() ||
                       typeMangle(actual->second) != typeMangle(expected))
                        reportError(
                            node->line,
                            "closure initializer does not match "
                            "declared function type");
                    else
                        functionTypeVariables[node->name] = expected;
                }
                return;
            }
#if LLVM_VERSION_MAJOR >= 15
            llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
            llvm::Type* ptrType =
                llvm::PointerType::get(llvm::Type::getInt8Ty(context), 0);
#endif
            llvm::AllocaInst* alloca =
                builder.CreateAlloca(ptrType, nullptr, node->name + ".closure");
            builder.CreateStore(
                llvm::ConstantPointerNull::get(
                    llvm::cast<llvm::PointerType>(ptrType)),
                alloca);
            namedValues[node->name] = alloca;
            return;
        }
    }

    auto storeZeroInitializedValue = [&](llvm::AllocaInst* alloca,
                                         llvm::Type* storageType) -> void
    {
        if(!alloca || !storageType || node->initExpr)
            return;
        builder.CreateStore(llvm::Constant::getNullValue(storageType), alloca);
    };
    auto emitImplicitZeroInitWarning = [&]() -> void
    {
        if(node->initExpr || node->isExplicitZeroInit ||
           !this->warnImplicitZeroInit)
            return;
        reportWarning(
            node->line,
            node->col,
            "implicit zero-initialization for typed var '" + node->name +
                "'; use '{}' to make zero-init explicit");
    };

    if(!declaredType)
    {
        if(!node->initExpr)
        {
            reportError(
                node->line,
                "var declaration without type requires initializer");
            return;
        }

        llvm::Value* initValue = generateExpression(node->initExpr);
        if(!initValue)
            return;
        initValue = applyBooleanBranchPrediction(
            initValue,
            node->branchPrediction,
            node->line,
            node->col);
        if(!initValue)
            return;

        llvm::Function* currentFunction = builder.GetInsertBlock()->getParent();
        llvm::AllocaInst* alloca =
            initValue->getType()->isStructTy()
                ? createEntryBlockAlloca(
                      currentFunction,
                      initValue->getType(),
                      node->name)
                : builder
                      .CreateAlloca(initValue->getType(), nullptr, node->name);
        initValue = applyStructCopySemantics(initValue);
        builder.CreateStore(initValue, alloca);
        namedValues[node->name] = alloca;

        auto infer_kind_from_expr =
            [&](ExpressionNode* expr) -> TypeNode::TypeKind
        {
            if(auto* cast = dynamic_cast<CastExpressionNode*>(expr))
                return cast->targetType;
            if(dynamic_cast<IntLiteralNode*>(expr))
                return TypeNode::TYPE_I64; // generateIntLiteral always emits
                                           // i64
            if(dynamic_cast<BoolLiteralNode*>(expr))
                return TypeNode::TYPE_BOOL;
            if(dynamic_cast<FloatLiteralNode*>(expr))
                return TypeNode::TYPE_FLOAT;
            if(dynamic_cast<DoubleLiteralNode*>(expr))
                return TypeNode::TYPE_DOUBLE;
            if(dynamic_cast<StringLiteralNode*>(expr))
                return TypeNode::TYPE_STRING;
            if(dynamic_cast<ListLiteralNode*>(expr))
                return TypeNode::TYPE_LIST;
            if(dynamic_cast<MapLiteralNode*>(expr))
                return TypeNode::TYPE_MAP;
            if(dynamic_cast<TupleLiteralNode*>(expr))
                return TypeNode::TYPE_TUPLE;
            if(dynamic_cast<StructLiteralNode*>(expr))
                return TypeNode::TYPE_STRUCT;
            if(auto* id = dynamic_cast<IdentifierNode*>(expr))
            {
                auto it = variableTypes.find(id->name);
                if(it != variableTypes.end())
                    return it->second;
            }
            if(auto* field = dynamic_cast<FieldAccessNode*>(expr))
            {
                TypeNode* fieldType = getLValueType(field, node->line);
                if(fieldType)
                    return fieldType->kind;
            }
            if(auto* call = dynamic_cast<FunctionCallNode*>(expr))
            {
                if(auto* returnType = dynamic_cast<FunctionTypeNode*>(
                       getLValueType(call, node->line)))
                    return returnType->kind;
                if(call->name == "String::new" ||
                   call->name == "String::with_capacity" ||
                   call->name == "String::from" ||
                   call->name == "String::to_utf8")
                    return TypeNode::TYPE_STRING;
                if(call->name == "Vec::new")
                    return TypeNode::TYPE_LIST;
            }
            if(auto* bin = dynamic_cast<BinaryOpNode*>(expr))
            {
                if(bin->op == BinaryOpNode::OP_PLUS)
                {
                    TypeNode::TypeKind lhsKind =
                        getExpressionTypeKind(bin->left, variableTypes);
                    TypeNode::TypeKind rhsKind =
                        getExpressionTypeKind(bin->right, variableTypes);
                    bool lhsIsString = lhsKind == TypeNode::TYPE_STRING ||
                                       lhsKind == TypeNode::TYPE_STR8 ||
                                       lhsKind == TypeNode::TYPE_STR16;
                    bool rhsIsString = rhsKind == TypeNode::TYPE_STRING ||
                                       rhsKind == TypeNode::TYPE_STR8 ||
                                       rhsKind == TypeNode::TYPE_STR16;
                    if(lhsIsString && rhsIsString && lhsKind == rhsKind)
                        return lhsKind;
                }
            }
            if(auto* mc = dynamic_cast<MethodCallNode*>(expr))
            {
                if(mc->methodName == "clone")
                    return TypeNode::TYPE_STRING;
            }
            if(auto* unary = dynamic_cast<UnaryOpNode*>(expr))
            {
                if(unary->op == UnaryOpNode::OP_ADDR ||
                   unary->op == UnaryOpNode::OP_ADDR_MUT)
                {
                    if(auto* id = dynamic_cast<IdentifierNode*>(unary->operand))
                    {
                        auto tit = variableTypes.find(id->name);
                        if(tit != variableTypes.end() &&
                           (tit->second == TypeNode::TYPE_STRING ||
                            tit->second == TypeNode::TYPE_STR8 ||
                            tit->second == TypeNode::TYPE_STR16))
                            return tit->second;
                    }
                }
            }

            llvm::Type* t = initValue->getType();
            if(t->isIntegerTy(1))
                return TypeNode::TYPE_BOOL;
            if(t->isFloatingPointTy())
            {
                if(t->isFloatTy())
                    return TypeNode::TYPE_FLOAT;
                if(t->isDoubleTy())
                    return TypeNode::TYPE_DOUBLE;
            }
            if(t->isPointerTy())
                return TypeNode::TYPE_PTR;
            if(t->isStructTy())
                return TypeNode::TYPE_STRUCT;
            return TypeNode::TYPE_INT;
        };

        TypeNode::TypeKind inferredKind = infer_kind_from_expr(node->initExpr);
        variableTypes[node->name] = inferredKind;
        if(TypeNode* inferredType = getLValueType(node->initExpr, node->line))
        {
            if(auto* callableType =
                   dynamic_cast<FunctionTypeNode*>(inferredType))
                functionTypeVariables[node->name] =
                    static_cast<FunctionTypeNode*>(cloneTypeNode(callableType));
        }

        if(auto* id = dynamic_cast<IdentifierNode*>(node->initExpr))
        {
            auto sit = structVariableTypes.find(id->name);
            if(sit != structVariableTypes.end())
            {
                structVariableTypes[node->name] = sit->second;
                registerStructCleanupIfNeeded(node->name, sit->second);
            }
            auto eit = enumVariableTypes.find(id->name);
            if(eit != enumVariableTypes.end())
            {
                enumVariableTypes[node->name] = eit->second;
            }
            auto lit = listElementTypes.find(id->name);
            if(lit != listElementTypes.end())
                listElementTypes[node->name] = lit->second;
            auto capIt = arrayCapacities.find(id->name);
            if(capIt != arrayCapacities.end())
            {
                arrayCapacities[node->name] = capIt->second;
                auto lenIt = arrayKnownLengths.find(id->name);
                if(lenIt != arrayKnownLengths.end())
                    arrayKnownLengths[node->name] = lenIt->second;
                else
                    arrayKnownLengths.erase(node->name);
            }
            auto mit = mapKeyValueTypes.find(id->name);
            if(mit != mapKeyValueTypes.end())
                mapKeyValueTypes[node->name] = mit->second;
            auto tit = tupleElementTypes.find(id->name);
            if(tit != tupleElementTypes.end())
                tupleElementTypes[node->name] = tit->second;
            auto pit = pointerElementTypes.find(id->name);
            if(pit != pointerElementTypes.end())
                pointerElementTypes[node->name] = pit->second;
        }

        if(auto* call = dynamic_cast<FunctionCallNode*>(node->initExpr))
        {
            if(call->name == "String::new" ||
               call->name == "String::with_capacity" ||
               call->name == "String::from" || call->name == "String::to_utf8")
            {
                variableTypes[node->name] = TypeNode::TYPE_STRING;
            }
            if(call->name == "Vec::new")
            {
                variableTypes[node->name] = TypeNode::TYPE_LIST;
            }
        }
        if(auto* mc2 = dynamic_cast<MethodCallNode*>(node->initExpr))
        {
            if(mc2->methodName == "clone")
                variableTypes[node->name] = TypeNode::TYPE_STRING;
        }
        if(auto* enumLit = dynamic_cast<EnumLiteralNode*>(node->initExpr))
        {
            enumVariableTypes[node->name] = enumLit->enumName;
            std::string resolvedEnumName =
                resolveVisibleEnumName(enumLit->enumName);
            auto baseIt = enumBaseTypes.find(resolvedEnumName);
            if(baseIt != enumBaseTypes.end())
                variableTypes[node->name] = baseIt->second;
        }

        if(auto* listLit = dynamic_cast<ListLiteralNode*>(node->initExpr))
        {
            variableTypes[node->name] = TypeNode::TYPE_LIST;
            TypeNode::TypeKind elemKind = TypeNode::TYPE_I64;
            if(listLit->elements && !listLit->elements->elements.empty())
                elemKind = infer_kind_from_expr(listLit->elements->elements[0]);
            listElementTypes[node->name] =
                static_cast<TypeNode*>(create_type_node(elemKind));
        }
        else if(auto* arrFill = dynamic_cast<ArrayFillNode*>(node->initExpr))
        {
            variableTypes[node->name] = TypeNode::TYPE_LIST;
            TypeNode::TypeKind elemKind = TypeNode::TYPE_I64;
            if(arrFill->value)
                elemKind = infer_kind_from_expr(arrFill->value);
            listElementTypes[node->name] =
                static_cast<TypeNode*>(create_type_node(elemKind));
        }
        else if(auto* mapLit = dynamic_cast<MapLiteralNode*>(node->initExpr))
        {
            variableTypes[node->name] = TypeNode::TYPE_MAP;
            TypeNode::TypeKind keyKind = TypeNode::TYPE_INT;
            TypeNode::TypeKind valKind = TypeNode::TYPE_INT;
            if(mapLit->entries && !mapLit->entries->entries.empty())
            {
                auto* first = mapLit->entries->entries[0];
                keyKind = infer_kind_from_expr(first->key);
                valKind = infer_kind_from_expr(first->value);
            }
            mapKeyValueTypes[node->name] = std::make_pair(
                static_cast<TypeNode*>(create_type_node(keyKind)),
                static_cast<TypeNode*>(create_type_node(valKind)));
        }
        else if(
            auto* tupleLit = dynamic_cast<TupleLiteralNode*>(node->initExpr))
        {
            variableTypes[node->name] = TypeNode::TYPE_TUPLE;
            std::vector<TypeNode*> elems;
            if(tupleLit->elements)
            {
                for(auto* e : tupleLit->elements->elements)
                {
                    elems.push_back(
                        static_cast<TypeNode*>(
                            create_type_node(infer_kind_from_expr(e))));
                }
            }
            tupleElementTypes[node->name] = elems;
        }
        else if(
            auto* structLit = dynamic_cast<StructLiteralNode*>(node->initExpr))
        {
            variableTypes[node->name] = TypeNode::TYPE_STRUCT;
            structVariableTypes[node->name] = structLit->structName;
            registerStructCleanupIfNeeded(node->name, structLit->structName);
        }
        else if(variableTypes[node->name] == TypeNode::TYPE_PTR)
        {
            pointerElementTypes[node->name] =
                static_cast<TypeNode*>(create_type_node(TypeNode::TYPE_I8));
            if(auto knownNull = pointerExpressionKnownNull(node->initExpr))
                pointerKnownNull[node->name] = *knownNull;
            else
                pointerKnownNull.erase(node->name);
        }
        {
            auto* _borrow_unary = dynamic_cast<UnaryOpNode*>(node->initExpr);
            bool _is_mut_borrow =
                _borrow_unary && _borrow_unary->op == UnaryOpNode::OP_ADDR_MUT;
            registerPointerBorrow(
                node->name,
                node->initExpr,
                node->line,
                _is_mut_borrow);
        }

        return;
    }

    // Handle generic struct type reference (e.g., Pair<i32, i64>)
    if(auto* genStructRef =
           dynamic_cast<GenericStructTypeRefNode*>(declaredType))
    {
        // Get or create the monomorphized struct type
        std::string mangledName = getOrCreateMonomorphizedStruct(
            genStructRef->structName,
            genStructRef->typeArgs);

        llvm::Type* structType = getStructType(mangledName);
        if(!structType)
        {
            reportError(
                node->line,
                "failed to monomorphize struct: " + genStructRef->structName);
            return;
        }

        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            structType,
            node->name);

        if(node->initExpr)
        {
            llvm::Value* initValue = generateExpression(node->initExpr);
            if(initValue)
            {
                initValue = applyStructCopySemantics(initValue, genStructRef);
                builder.CreateStore(initValue, alloca);
            }
        }
        else
        {
            storeZeroInitializedValue(alloca, structType);
            emitImplicitZeroInitWarning();
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_STRUCT;
        structVariableTypes[node->name] = mangledName;
        registerStructCleanupIfNeeded(node->name, mangledName);
        return;
    }

    // Handle generic list type
    if(auto* genListType = dynamic_cast<GenericListTypeNode*>(declaredType))
    {
        listElementTypes[node->name] = genListType->elementType;
        if(auto* arrayType = dynamic_cast<ArrayTypeNode*>(genListType))
        {
            arrayCapacities[node->name] = arrayType->capacity;
            if(auto* multiarrayType =
                   dynamic_cast<MultiArrayTypeNode*>(arrayType))
                multiarrayMutability[node->name] =
                    multiarrayType->elementsMutable;
            else
                multiarrayMutability.erase(node->name);
            if(auto size = fixedArrayExpressionKnownLength(node->initExpr))
                arrayKnownLengths[node->name] = *size;
            else
                arrayKnownLengths.erase(node->name);
        }

        llvm::Type* i64Type = llvm::Type::getInt64Ty(context);
#if LLVM_VERSION_MAJOR >= 15
        llvm::Type* ptrType = llvm::PointerType::get(context, 0);
#else
        llvm::Type* ptrType = llvm::PointerType::get(
            getLLVMType(genListType->elementType->kind),
            0);
#endif
        std::vector<llvm::Type*> listStructTypes = {i64Type, ptrType};
        llvm::StructType* listStructType =
            llvm::StructType::get(context, listStructTypes);

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(listStructType, nullptr, node->name);

        if(node->initExpr)
        {
            llvm::Type* declElem =
                getLLVMTypeFromNode(genListType->elementType);
            llvm::Value* initValue = nullptr;
            if(auto* listLit = dynamic_cast<ListLiteralNode*>(node->initExpr))
                initValue = generateListLiteral(
                    listLit,
                    declElem,
                    genListType->elementType);
            else if(
                auto* arrFill = dynamic_cast<ArrayFillNode*>(node->initExpr))
                initValue = generateArrayFill(arrFill, declElem);
            else
                initValue = generateExpression(node->initExpr, declaredType);
            if(initValue)
            {
                builder.CreateStore(initValue, alloca);
            }
        }
        else
        {
            storeZeroInitializedValue(alloca, listStructType);
            emitImplicitZeroInitWarning();
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_LIST;
        return;
    }

    // Handle map type
    if(auto* mapType = dynamic_cast<MapTypeNode*>(declaredType))
    {
        mapKeyValueTypes[node->name] =
            std::make_pair(mapType->keyType, mapType->valueType);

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

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(mapStructType, nullptr, node->name);

        if(node->initExpr)
        {
            llvm::Value* initValue =
                generateExpression(node->initExpr, declaredType);
            if(initValue)
            {
                builder.CreateStore(initValue, alloca);
            }
        }
        else
        {
            storeZeroInitializedValue(alloca, mapStructType);
            emitImplicitZeroInitWarning();
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_MAP;
        return;
    }

    // Stored references, like pointers, retain their pointee type and borrow.
    auto* referenceType = dynamic_cast<ReferenceTypeNode*>(declaredType);
    auto* ptrType = dynamic_cast<PointerTypeNode*>(declaredType);
    if(ptrType || referenceType)
    {
        TypeNode* elementType =
            ptrType ? ptrType->elementType : referenceType->elementType;
        ExpressionNode* initializer = node->initExpr;
        if(referenceType)
        {
            auto* address = dynamic_cast<UnaryOpNode*>(initializer);
            if(!address ||
               (address->op != UnaryOpNode::OP_ADDR &&
                address->op != UnaryOpNode::OP_ADDR_MUT) ||
               (referenceType->isMutable &&
                address->op != UnaryOpNode::OP_ADDR_MUT))
            {
                reportError(
                    node->line,
                    "reference binding requires a matching borrow initializer");
                return;
            }
            TypeNode* actual = getLValueType(address->operand, node->line);
            if(!actual || typeMangle(actual) != typeMangle(elementType))
            {
                reportError(
                    node->line,
                    "reference initializer has incompatible pointee type");
                return;
            }
        }
        pointerElementTypes[node->name] = elementType;

        llvm::Type* llvmPtrType = getLLVMTypeFromNode(declaredType);
        if(!llvmPtrType)
            return;

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(llvmPtrType, nullptr, node->name);

        if(node->initExpr)
        {
            llvm::Value* initValue = generateExpression(node->initExpr);
            if(initValue)
            {
                builder.CreateStore(initValue, alloca);
            }
            if(auto knownNull = pointerExpressionKnownNull(node->initExpr))
                pointerKnownNull[node->name] = *knownNull;
            else
                pointerKnownNull.erase(node->name);
        }
        else
        {
            storeZeroInitializedValue(alloca, llvmPtrType);
            emitImplicitZeroInitWarning();
            pointerKnownNull[node->name] = true;
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] =
            referenceType ? referenceType->kind : TypeNode::TYPE_PTR;
        {
            auto* _borrow_unary = dynamic_cast<UnaryOpNode*>(node->initExpr);
            bool _is_mut_borrow =
                _borrow_unary && _borrow_unary->op == UnaryOpNode::OP_ADDR_MUT;
            registerPointerBorrow(
                node->name,
                node->initExpr,
                node->line,
                _is_mut_borrow);
        }
        return;
    }

    // Handle tuple type
    if(auto* tupleType = dynamic_cast<TupleTypeNode*>(declaredType))
    {
        // Store element types for tuple access
        std::vector<TypeNode*> elemTypes;
        for(auto* t : tupleType->elementTypes->types)
        {
            elemTypes.push_back(t);
        }
        tupleElementTypes[node->name] = elemTypes;

        // Create LLVM struct type for tuple based on declared types
        std::vector<llvm::Type*> tupleTypes;
        for(auto* t : tupleType->elementTypes->types)
        {
            llvm::Type* elemType = getLLVMTypeFromNode(t);
            if(!elemType)
            {
                reportError(node->line, "invalid type in tuple");
                return;
            }
            tupleTypes.push_back(elemType);
        }
        llvm::StructType* tupleStructType =
            llvm::StructType::get(context, tupleTypes);

        llvm::AllocaInst* alloca =
            builder.CreateAlloca(tupleStructType, nullptr, node->name);

        if(node->initExpr)
        {
            // Convert tuple literal elements to match declared types
            if(auto* tupleLit = dynamic_cast<TupleLiteralNode*>(node->initExpr))
            {
                // Build tuple with proper type conversions
                llvm::Value* tupleVal = llvm::UndefValue::get(tupleStructType);

                for(size_t i = 0; i < tupleLit->elements->elements.size() &&
                                  i < tupleType->elementTypes->types.size();
                    ++i)
                {
                    llvm::Value* elemVal =
                        generateExpression(tupleLit->elements->elements[i]);
                    if(!elemVal)
                        return;

                    llvm::Type* targetElemType = tupleTypes[i];
                    llvm::Type* sourceElemType = elemVal->getType();

                    // Convert if needed (only for primitive types)
                    if(sourceElemType != targetElemType)
                    {
                        if(sourceElemType->isIntegerTy() &&
                           targetElemType->isIntegerTy())
                        {
                            unsigned srcBits =
                                sourceElemType->getIntegerBitWidth();
                            unsigned dstBits =
                                targetElemType->getIntegerBitWidth();
                            if(srcBits > dstBits)
                            {
                                elemVal = builder.CreateTrunc(
                                    elemVal,
                                    targetElemType,
                                    "trunc");
                            }
                            else if(srcBits < dstBits)
                            {
                                elemVal = builder.CreateSExt(
                                    elemVal,
                                    targetElemType,
                                    "sext");
                            }
                        }
                        else if(
                            sourceElemType->isIntegerTy() &&
                            targetElemType->isFloatingPointTy())
                        {
                            elemVal = builder.CreateSIToFP(
                                elemVal,
                                targetElemType,
                                "sitofp");
                        }
                        else if(
                            sourceElemType->isFloatingPointTy() &&
                            targetElemType->isIntegerTy())
                        {
                            elemVal = builder.CreateFPToSI(
                                elemVal,
                                targetElemType,
                                "fptosi");
                        }
                        else if(
                            sourceElemType->isFloatingPointTy() &&
                            targetElemType->isFloatingPointTy())
                        {
                            elemVal = builder.CreateFPCast(
                                elemVal,
                                targetElemType,
                                "fpcast");
                        }
                        // For struct types and other complex types, no
                        // conversion needed
                    }

                    tupleVal = builder.CreateInsertValue(
                        tupleVal,
                        elemVal,
                        static_cast<unsigned>(i),
                        "tuple.elem");
                }

                builder.CreateStore(tupleVal, alloca);
            }
            else
            {
                // Not a literal, just store
                llvm::Value* initValue = generateExpression(node->initExpr);
                if(initValue)
                {
                    builder.CreateStore(initValue, alloca);
                }
            }
        }
        else
        {
            storeZeroInitializedValue(alloca, tupleStructType);
            emitImplicitZeroInitWarning();
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_TUPLE;
        return;
    }

    // Handle struct type reference
    if(auto* structRef = dynamic_cast<StructTypeRefNode*>(declaredType))
    {
        std::string resolvedEnumName =
            resolveVisibleEnumName(structRef->structName);
        if(!resolvedEnumName.empty())
        {
            TypeNode::TypeKind baseKind = TypeNode::TYPE_I32;
            auto baseIt = enumBaseTypes.find(resolvedEnumName);
            if(baseIt != enumBaseTypes.end())
                baseKind = baseIt->second;

            llvm::Type* targetType = getLLVMType(baseKind);
            llvm::AllocaInst* alloca =
                builder.CreateAlloca(targetType, nullptr, node->name);

            if(node->initExpr)
            {
                llvm::Value* initValue = generateExpression(node->initExpr);
                if(initValue)
                {
                    if(initValue->getType() != targetType)
                    {
                        if(Helpers::isEnumStringType(baseKind) &&
                           initValue->getType()->isPointerTy())
                        {
                            initValue = builder.CreateBitCast(
                                initValue,
                                targetType,
                                "enum.cast.ptr");
                        }
                        else if(initValue->getType()->isIntegerTy())
                        {
                            initValue = builder.CreateIntCast(
                                initValue,
                                targetType,
                                !Helpers::enumIsUnsigned(baseKind),
                                Helpers::enumIsUnsigned(baseKind)
                                    ? "enum.cast.u"
                                    : "enum.cast.s");
                        }
                        else
                        {
                            reportError(
                                node->line,
                                Helpers::isEnumStringType(baseKind)
                                    ? "enum initializer must be str8"
                                    : "enum initializer must be integer");
                            return;
                        }
                    }
                    builder.CreateStore(initValue, alloca);
                }
            }
            else
            {
                storeZeroInitializedValue(alloca, targetType);
                emitImplicitZeroInitWarning();
            }

            namedValues[node->name] = alloca;
            variableTypes[node->name] = baseKind;
            enumVariableTypes[node->name] = resolvedEnumName;
            return;
        }

        std::string resolvedStructName =
            resolveVisibleStructName(structRef->structName);
        llvm::Type* structType = getStructType(resolvedStructName);
        if(!structType)
        {
            reportError(
                node->line,
                "unknown struct type: " + structRef->structName);
            return;
        }

        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            structType,
            node->name);

        if(node->initExpr)
        {
            llvm::Value* initValue = generateExpression(node->initExpr);
            if(initValue)
            {
                builder.CreateStore(initValue, alloca);
            }
        }
        else
        {
            storeZeroInitializedValue(alloca, structType);
            emitImplicitZeroInitWarning();
        }

        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_STRUCT;
        structVariableTypes[node->name] = resolvedStructName;
        registerStructCleanupIfNeeded(node->name, resolvedStructName);
        return;
    }

    if(auto* functionType = dynamic_cast<FunctionTypeNode*>(declaredType))
    {
        functionItemVariables[node->name] = {};
        llvm::Type* callableType = getLLVMTypeFromNode(functionType);
        if(!callableType)
        {
            reportError(
                node->line,
                "invalid callable type for '" + node->name + "'");
            return;
        }
        llvm::AllocaInst* alloca = createEntryBlockAlloca(
            builder.GetInsertBlock()->getParent(),
            callableType,
            node->name);
        if(node->initExpr)
        {
            llvm::Value* initValue =
                generateExpression(node->initExpr, functionType);
            if(!initValue || initValue->getType() != callableType)
            {
                reportError(
                    node->line,
                    "initializer does not match callable type for '" +
                        node->name + "'");
                return;
            }
            builder.CreateStore(initValue, alloca);
            if(auto* functionItem =
                   dynamic_cast<IdentifierNode*>(node->initExpr))
            {
                auto copied = functionItemVariables.find(functionItem->name);
                if(copied != functionItemVariables.end())
                    functionItemVariables[node->name] = copied->second;
                else
                {
                    std::string target =
                        resolveFunctionItemTarget(functionItem, functionType);
                    functionItemVariables[node->name] =
                        target.empty() ? std::set<std::string>{}
                                       : std::set<std::string>{target};
                }
            }
        }
        else
        {
            storeZeroInitializedValue(alloca, callableType);
            emitImplicitZeroInitWarning();
        }
        namedValues[node->name] = alloca;
        variableTypes[node->name] = TypeNode::TYPE_FUNCTION;
        return;
    }

    llvm::Type* targetType = getLLVMType(declaredType->kind);
    llvm::AllocaInst* alloca =
        builder.CreateAlloca(targetType, nullptr, node->name);

    if(node->initExpr)
    {
        llvm::Value* initValue = generateExpression(node->initExpr);
        if(initValue)
        {
            // Convert init value to target type if necessary
            llvm::Type* initType = initValue->getType();
            if(initType != targetType)
            {
                if(initType->isIntegerTy() && targetType->isIntegerTy())
                {
                    unsigned initBits = initType->getIntegerBitWidth();
                    unsigned targetBits = targetType->getIntegerBitWidth();
                    if(initBits > targetBits)
                    {
                        // Truncate (e.g., i64 -> i8)
                        initValue =
                            builder.CreateTrunc(initValue, targetType, "trunc");
                    }
                    else if(initBits < targetBits)
                    {
                        // Extend - use ZExt for unsigned target, SExt for
                        // signed
                        if(isUnsignedType(declaredType->kind))
                        {
                            initValue =
                                builder
                                    .CreateZExt(initValue, targetType, "zext");
                        }
                        else
                        {
                            initValue =
                                builder
                                    .CreateSExt(initValue, targetType, "sext");
                        }
                    }
                }
                else if(
                    initType->isIntegerTy() && targetType->isFloatingPointTy())
                {
                    initValue = integerToFloatingPoint(
                        initValue,
                        targetType,
                        node->initExpr,
                        node->line,
                        "sitofp");
                }
                else if(
                    initType->isFloatingPointTy() && targetType->isIntegerTy())
                {
                    initValue =
                        builder.CreateFPToSI(initValue, targetType, "fptosi");
                }
                else if(
                    initType->isFloatingPointTy() &&
                    targetType->isFloatingPointTy())
                {
                    initValue =
                        builder.CreateFPCast(initValue, targetType, "fpcast");
                }
            }
            initValue = applyBooleanBranchPrediction(
                initValue,
                node->branchPrediction,
                node->line,
                node->col);
            if(!initValue)
                return;
            builder.CreateStore(initValue, alloca);
        }
    }
    else
    {
        storeZeroInitializedValue(alloca, targetType);
        emitImplicitZeroInitWarning();
    }

    namedValues[node->name] = alloca;
    variableTypes[node->name] = declaredType->kind;
}
