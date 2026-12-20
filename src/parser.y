%{
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <cctype>
#include <unordered_set>
#include <vector>
#include <map>
#include "ast.h"
#include "literal_operators.h"
#include "ast_handle_helpers.h"
#include "diagnostics.h"

ASTNode* create_identifier_at(char* name, int line, int col);
ASTNode* mla_ast_enum_literal(char* enum_name, char* variant_name, int line);
extern int yycolumn_token;
extern const char* g_sourceFile;
extern int mlaBranchHintPending;
extern int mlaBranchHintLine;
extern int mlaBranchHintColumn;
extern int mlaDeclarationBranchPrediction;
extern "C" {
    extern bool parseHadError;
}

static ASTNode* apply_declaration_branch_prediction(ASTNode* node,
                                                    int prediction)
{
    if(prediction == 0 || !node)
        return node;
    const BranchPrediction value = prediction == 1
        ? BranchPrediction::Likely
        : BranchPrediction::Unlikely;
    if(auto* letDecl = dynamic_cast<LetDeclNode*>(node))
        letDecl->branchPrediction = value;
    else if(auto* varDecl = dynamic_cast<VarDeclNode*>(node))
        varDecl->branchPrediction = value;
    return node;
}

static char* join_module_path(char* left, char* right)
{
    size_t len = strlen(left) + 2 + strlen(right) + 1;
    char* out = (char*)malloc(len);
    if(!out)
        return left;
    snprintf(out, len, "%s::%s", left, right);
    return out;
}

static std::vector<std::map<std::string, std::string>> g_namespaceAliasScopes(1);

static void push_namespace_alias_scope()
{
    g_namespaceAliasScopes.emplace_back();
}

static void pop_namespace_alias_scope()
{
    if(g_namespaceAliasScopes.size() > 1)
        g_namespaceAliasScopes.pop_back();
}

static std::string resolve_namespace_alias(const std::string& name)
{
    for(auto it = g_namespaceAliasScopes.rbegin();
        it != g_namespaceAliasScopes.rend(); ++it)
    {
        auto found = it->find(name);
        if(found != it->end())
            return found->second;
    }
    return name;
}

static char* resolve_namespace_alias_cstr(char* name)
{
    std::string resolved = resolve_namespace_alias(name ? std::string(name)
                                                       : std::string());
    return strdup(resolved.c_str());
}

static ASTNode* create_namespace_alias(char* alias, char* target, int line)
{
    std::string aliasName = alias ? std::string(alias) : std::string();
    std::string targetPath = target ? std::string(target) : std::string();
    if(!aliasName.empty() && !targetPath.empty())
        g_namespaceAliasScopes.back()[aliasName] = targetPath;
    auto* node = new NamespaceAliasDeclNode(aliasName, targetPath);
    node->line = line;
    return node;
}

static ASTNode* create_plain_alias_or_namespace_alias(char* alias, ASTNode* type,
                                                      int line, int col)
{
    auto* aliasType = dynamic_cast<TypeNode*>(type);
    auto* structRef = dynamic_cast<StructTypeRefNode*>(type);
    if(alias && alias[0] >= 'a' && alias[0] <= 'z' && structRef &&
       structRef->structName.find("::") != std::string::npos)
    {
        return create_namespace_alias(alias,
                                      strdup(structRef->structName.c_str()),
                                      line);
    }

    auto* node = mla_ast_type_alias(alias, NULL, aliasType);
    node->line = line;
    node->col = col;
    return node;
}

static ASTNode* create_enum_or_ident_from_path(char* path, int line)
{
    const char* last = NULL;
    for(const char* p = path; p && *p; ++p)
    {
        if(p[0] == ':' && p[1] == ':')
            last = p;
    }

    if(!last)
        return create_identifier_at(path, line, 0);

    size_t enumLen = (size_t)(last - path);
    char* enumName = (char*)malloc(enumLen + 1);
    if(!enumName)
        return create_identifier_at(path, line, 0);
    memcpy(enumName, path, enumLen);
    enumName[enumLen] = '\0';

    char* variant = strdup(last + 2);
    if(!variant)
        return create_identifier_at(path, line, 0);

    return mla_ast_enum_literal(enumName, variant, line);
}

static ASTNode* prepend_argument(ASTNode* value, ASTNode* args)
{
    // Pipe lowering prepends the left-hand value as the first call argument:
    //   x |> f(a, b)  =>  f(x, a, b)
    ASTNode* list = mla_ast_argument_list_create(value);
    if(!args)
        return list;

    auto* argList = dynamic_cast<ArgumentListNode*>(args);
    if(!argList)
        return list;

    for(auto* arg : argList->args)
        list = mla_ast_argument_list_add(list, arg);
    return list;
}

static ASTNode* create_pipe_call(ASTNode* value, char* callee, ASTNode* args,
                                 int line)
{
    // Keep the pipe operator as pure parser sugar by rewriting it directly
    // into an ordinary function call AST.
    ASTNode* fullArgs = prepend_argument(value, args);
    ASTNode* call = mla_ast_function_call_from_list(callee, fullArgs, line);
    if(call)
        call->line = line;
    return call;
}

static std::vector<ASTNode*> g_hoistedNestedFunctions;
static std::vector<ASTNode*> g_hoistedInlineStructs;
static int g_anonymousObjectCounter = 0;
static ASTNode* finalize_struct_def_ast(ASTNode* node, int line);
static void bind_impl_self_types(ImplBlockNode* implBlock);
static ASTNode* qualify_namespace_block(char* namespacePath,
                                        ASTNode* topLevelList);

// Registry of declared structs for builder validation. Every top-level
// `struct` and desugared `field` definition is registered here by name so
// builder_root/builder_clause productions can validate that the types they
// reference have been declared before use.
static std::map<std::string, StructDefNode*> g_parsedStructDefs;

static StructDefNode* lookup_parsed_struct_def(const std::string& name)
{
    auto it = g_parsedStructDefs.find(name);
    return it != g_parsedStructDefs.end() ? it->second : nullptr;
}

static void register_parsed_struct_def(StructDefNode* def)
{
    if(def && !def->name.empty())
        g_parsedStructDefs[def->name] = def;
}

static std::string qualify_name(const std::string& ns, const std::string& name)
{
    if(ns.empty() || name.empty() || name.find("::") != std::string::npos)
        return name;
    return ns + "::" + name;
}

static std::unordered_set<std::string>
collect_namespace_decl_names(TopLevelListNode* list)
{
    std::unordered_set<std::string> names;
    if(!list)
        return names;

    for(ASTNode* item : list->items)
    {
        if(auto* st = dynamic_cast<StructDefNode*>(item))
            names.insert(st->name);
        else if(auto* en = dynamic_cast<EnumDefNode*>(item))
            names.insert(en->name);
        else if(auto* tr = dynamic_cast<TraitDefNode*>(item))
            names.insert(tr->name);
        else if(auto* fn = dynamic_cast<FunctionDefNode*>(item))
            names.insert(fn->name);
        else if(auto* conceptDefinition = dynamic_cast<ConceptDefNode*>(item))
            names.insert(conceptDefinition->name);
        else if(auto* alias = dynamic_cast<TypeAliasNode*>(item))
            names.insert(alias->name);
    }
    return names;
}

static void qualify_type_in_namespace(TypeNode* type, const std::string& ns,
                                      const std::unordered_set<std::string>& names)
{
    if(!type)
        return;

    if(auto* structRef = dynamic_cast<StructTypeRefNode*>(type))
    {
        if(names.count(structRef->structName) != 0)
            structRef->structName = qualify_name(ns, structRef->structName);
        return;
    }

    if(auto* genRef = dynamic_cast<GenericStructTypeRefNode*>(type))
    {
        if(names.count(genRef->structName) != 0)
            genRef->structName = qualify_name(ns, genRef->structName);
        for(TypeNode* arg : genRef->typeArgs)
            qualify_type_in_namespace(arg, ns, names);
        return;
    }

    if(auto* listType = dynamic_cast<GenericListTypeNode*>(type))
    {
        qualify_type_in_namespace(listType->elementType, ns, names);
        return;
    }

    if(auto* mapType = dynamic_cast<MapTypeNode*>(type))
    {
        qualify_type_in_namespace(mapType->keyType, ns, names);
        qualify_type_in_namespace(mapType->valueType, ns, names);
        return;
    }

    if(auto* tupleType = dynamic_cast<TupleTypeNode*>(type))
    {
        if(tupleType->elementTypes)
            for(TypeNode* elem : tupleType->elementTypes->types)
                qualify_type_in_namespace(elem, ns, names);
        return;
    }

    if(auto* functionType = dynamic_cast<FunctionTypeNode*>(type))
    {
        if(functionType->parameterTypes)
            for(TypeNode* parameter : functionType->parameterTypes->types)
                qualify_type_in_namespace(parameter, ns, names);
        qualify_type_in_namespace(functionType->returnType, ns, names);
        return;
    }

    if(auto* ptrType = dynamic_cast<PointerTypeNode*>(type))
    {
        qualify_type_in_namespace(ptrType->elementType, ns, names);
        return;
    }

    if(auto* refType = dynamic_cast<ReferenceTypeNode*>(type))
    {
        qualify_type_in_namespace(refType->elementType, ns, names);
        return;
    }

    if(auto* traitObj = dynamic_cast<TraitObjectTypeNode*>(type))
    {
        if(names.count(traitObj->traitName) != 0)
            traitObj->traitName = qualify_name(ns, traitObj->traitName);
    }
}

static void qualify_params_in_namespace(ParameterListNode* params,
                                        const std::string& ns,
                                        const std::unordered_set<std::string>& names)
{
    if(!params)
        return;
    for(ParameterNode* param : params->parameters)
        if(param)
            qualify_type_in_namespace(param->type, ns, names);
}

static void qualify_constraint_in_namespace(ExpressionNode* expression,
    const std::string& ns, const std::unordered_set<std::string>& names)
{
    if(!expression) return;
    if(auto* requirement = dynamic_cast<RequiresExpressionNode*>(expression))
    {
        qualify_params_in_namespace(requirement->parameters, ns, names);
        for(auto* item : requirement->requirements)
        {
            qualify_type_in_namespace(item->requiredType, ns, names);
            for(auto* argument : item->resultArguments) qualify_type_in_namespace(argument, ns, names);
            qualify_constraint_in_namespace(item->expression, ns, names);
        }
    }
    else if(auto* application = dynamic_cast<ConceptApplicationNode*>(expression))
        for(auto* argument : application->typeArguments) qualify_type_in_namespace(argument, ns, names);
    else if(auto* binary = dynamic_cast<BinaryOpNode*>(expression))
    {
        qualify_constraint_in_namespace(binary->left, ns, names);
        qualify_constraint_in_namespace(binary->right, ns, names);
    }
    else if(auto* unary = dynamic_cast<UnaryOpNode*>(expression))
        qualify_constraint_in_namespace(unary->operand, ns, names);
    else if(auto* call = dynamic_cast<FunctionCallNode*>(expression))
        for(auto* argument : call->arguments) qualify_constraint_in_namespace(argument, ns, names);
    else if(auto* ternary = dynamic_cast<TernaryNode*>(expression))
    {
        qualify_constraint_in_namespace(ternary->condition, ns, names);
        qualify_constraint_in_namespace(ternary->trueExpr, ns, names);
        qualify_constraint_in_namespace(ternary->falseExpr, ns, names);
    }
}

static void qualify_method_in_namespace(StructMethodNode* method,
                                        const std::string& ns,
                                        const std::unordered_set<std::string>& names)
{
    if(!method)
        return;
    qualify_type_in_namespace(method->returnType, ns, names);
    qualify_params_in_namespace(method->parameters, ns, names);
}

static void qualify_struct_members_in_namespace(StructMemberListNode* members,
                                                const std::string& ns,
                                                const std::unordered_set<std::string>& names)
{
    if(!members)
        return;
    for(StructMemberNode* member : members->members)
        if(member)
            qualify_type_in_namespace(member->type, ns, names);
    for(StructMethodNode* method : members->methods)
        qualify_method_in_namespace(method, ns, names);
    for(EnumDefNode* nestedEnum : members->enums)
        if(nestedEnum && names.count(nestedEnum->name) != 0)
            nestedEnum->name = qualify_name(ns, nestedEnum->name);
}

static ASTNode* qualify_namespace_block(char* namespacePath,
                                        ASTNode* topLevelList)
{
    auto* list = dynamic_cast<TopLevelListNode*>(topLevelList);
    if(!list || !namespacePath)
        return topLevelList;

    const std::string ns(namespacePath);
    const auto names = collect_namespace_decl_names(list);

    for(ASTNode* item : list->items)
    {
        if(auto* st = dynamic_cast<StructDefNode*>(item))
        {
            if(names.count(st->baseName) != 0)
                st->baseName = qualify_name(ns, st->baseName);
            qualify_struct_members_in_namespace(st->members, ns, names);
            st->name = qualify_name(ns, st->name);
            register_parsed_struct_def(st);
        }
        else if(auto* en = dynamic_cast<EnumDefNode*>(item))
        {
            en->name = qualify_name(ns, en->name);
        }
        else if(auto* tr = dynamic_cast<TraitDefNode*>(item))
        {
            for(std::string& superTrait : tr->superTraits)
                if(names.count(superTrait) != 0)
                    superTrait = qualify_name(ns, superTrait);
            for(StructMethodNode* method : tr->methods)
                qualify_method_in_namespace(method, ns, names);
            tr->name = qualify_name(ns, tr->name);
        }
        else if(auto* fn = dynamic_cast<FunctionDefNode*>(item))
        {
            qualify_type_in_namespace(fn->returnType, ns, names);
            qualify_params_in_namespace(fn->parameters, ns, names);
            qualify_constraint_in_namespace(fn->requiresClause, ns, names);
            fn->name = qualify_name(ns, fn->name);
        }
        else if(auto* conceptDefinition = dynamic_cast<ConceptDefNode*>(item))
        {
            qualify_constraint_in_namespace(conceptDefinition->predicate, ns, names);
            conceptDefinition->name = qualify_name(ns, conceptDefinition->name);
        }
        else if(auto* alias = dynamic_cast<TypeAliasNode*>(item))
        {
            qualify_type_in_namespace(alias->aliasedType, ns, names);
            for(auto& bound : alias->typeParamTraitBounds)
                if(names.count(bound.second) != 0)
                    bound.second = qualify_name(ns, bound.second);
            alias->name = qualify_name(ns, alias->name);
        }
        else if(auto* impl = dynamic_cast<ImplBlockNode*>(item))
        {
            if(names.count(impl->structName) != 0)
                impl->structName = qualify_name(ns, impl->structName);
            if(names.count(impl->traitName) != 0)
                impl->traitName = qualify_name(ns, impl->traitName);
            for(auto& bound : impl->typeParamTraitBounds)
                if(names.count(bound.second) != 0)
                    bound.second = qualify_name(ns, bound.second);
            for(StructMethodNode* method : impl->methods)
                qualify_method_in_namespace(method, ns, names);
            bind_impl_self_types(impl);
        }
    }
    return list;
}

class AnonymousObjectShape
{
public:
    std::map<std::string, AnonymousObjectShape*> children;
    ExpressionNode* value = nullptr;
};

static StructDefNode* find_hoisted_inline_struct_def(const std::string& name)
{
    for(ASTNode* node : g_hoistedInlineStructs)
    {
        auto* def = dynamic_cast<StructDefNode*>(node);
        if(def && def->name == name)
            return def;
    }
    return nullptr;
}

static void propagate_derive_attributes_to_inline_structs(StructDefNode* def)
{
    if(!def || (!def->deriveDebug && !def->deriveJson) || !def->members)
        return;

    std::vector<std::string> pending;
    std::unordered_set<std::string> visited;

    auto enqueue_nested = [&](TypeNode* type)
    {
        if(auto* structRef = dynamic_cast<StructTypeRefNode*>(type))
        {
            if(find_hoisted_inline_struct_def(structRef->structName))
                pending.push_back(structRef->structName);
        }
    };

    for(auto* member : def->members->members)
    {
        if(member)
            enqueue_nested(member->type);
    }

    while(!pending.empty())
    {
        std::string name = pending.back();
        pending.pop_back();
        if(!visited.insert(name).second)
            continue;

        StructDefNode* nested = find_hoisted_inline_struct_def(name);
        if(!nested)
            continue;

        if(def->deriveDebug)
            nested->deriveDebug = true;
        if(def->deriveJson)
            nested->deriveJson = true;
        if(!nested->members)
            continue;

        for(auto* member : nested->members->members)
        {
            if(member)
                enqueue_nested(member->type);
        }
    }
}

static ASTNode* append_hoisted_nested_functions(ASTNode* topLevelList)
{
    ASTNode* list = topLevelList;
    for(ASTNode* st : g_hoistedInlineStructs)
    {
        list = mla_ast_add_to_top_level_list(list, st);
    }
    g_hoistedInlineStructs.clear();
    for(ASTNode* fn : g_hoistedNestedFunctions)
    {
        list = mla_ast_add_to_top_level_list(list, fn);
    }
    g_hoistedNestedFunctions.clear();
    return list;
}

static ASTNode* create_inline_struct_type(char* name, ASTNode* members, int line)
{
    ASTNode* def = mla_ast_struct_def(name, NULL, members, 0, 0, 0);
    if(def)
        def->line = line;
    g_hoistedInlineStructs.push_back(def);
    return mla_ast_struct_type_ref(strdup(name));
}

static char* make_anonymous_object_name(int line)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "__AnonObject_%d_%d", line,
             g_anonymousObjectCounter++);
    return strdup(buf);
}

static TypeNode* infer_anonymous_object_field_type(ExpressionNode* expr, int line);

static TypeNode* type_node_from_simple_name(const std::string& name)
{
    if(name == "void")
        return new TypeNode(TypeNode::TYPE_VOID);
    if(name == "bool")
        return new TypeNode(TypeNode::TYPE_BOOL);
    if(name == "bit")
        return new TypeNode(TypeNode::TYPE_BIT);
    if(name == "f32")
        return new TypeNode(TypeNode::TYPE_FLOAT);
    if(name == "f64")
        return new TypeNode(TypeNode::TYPE_DOUBLE);
    if(name == "str8")
        return new TypeNode(TypeNode::TYPE_STR8);
    if(name == "str16")
        return new TypeNode(TypeNode::TYPE_STR16);
    if(name == "i8")
        return new TypeNode(TypeNode::TYPE_I8);
    if(name == "i16")
        return new TypeNode(TypeNode::TYPE_I16);
    if(name == "i32")
        return new TypeNode(TypeNode::TYPE_I32);
    if(name == "i64")
        return new TypeNode(TypeNode::TYPE_I64);
    if(name == "u8")
        return new TypeNode(TypeNode::TYPE_U8);
    if(name == "u16")
        return new TypeNode(TypeNode::TYPE_U16);
    if(name == "u32")
        return new TypeNode(TypeNode::TYPE_U32);
    if(name == "u64")
        return new TypeNode(TypeNode::TYPE_U64);
    return new StructTypeRefNode(name);
}

static TypeNode* infer_type_node_from_type_arg_text(const std::string& text)
{
    return type_node_from_simple_name(text);
}

static std::vector<std::string> split_field_path_parts(const std::string& path)
{
    std::vector<std::string> parts;
    size_t start = 0;
    while(start <= path.size())
    {
        size_t dot = path.find('.', start);
        if(dot == std::string::npos)
        {
            parts.push_back(path.substr(start));
            break;
        }
        parts.push_back(path.substr(start, dot - start));
        start = dot + 1;
    }
    return parts;
}

static bool insert_anonymous_object_shape(AnonymousObjectShape* root,
                                          const std::string& fieldPath,
                                          ExpressionNode* value, int line)
{
    if(!root)
        return false;

    std::vector<std::string> parts = split_field_path_parts(fieldPath);
    if(parts.empty())
        return false;

    AnonymousObjectShape* cur = root;
    for(size_t i = 0; i < parts.size(); ++i)
    {
        const std::string& part = parts[i];
        if(part.empty())
            return false;

        AnonymousObjectShape*& slot = cur->children[part];
        if(!slot)
            slot = new AnonymousObjectShape();

        cur = slot;
        if(i + 1 == parts.size())
        {
            if(!cur->children.empty() || cur->value)
            {
                parseHadError = true;
                const std::string msg =
                    "duplicate or conflicting field path '" + fieldPath +
                    "' in anonymous object literal";
                fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                        yycolumn_token > 0 ? yycolumn_token : 1,
                        mlang::diag::format_message_with_code("MLANG-E1010", msg)
                            .c_str());
                return false;
            }
            cur->value = value;
        }
        else if(cur->value)
        {
            parseHadError = true;
            const std::string msg =
                "field path '" + fieldPath +
                "' conflicts with an existing leaf field in anonymous object "
                "literal";
            fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                    yycolumn_token > 0 ? yycolumn_token : 1,
                    mlang::diag::format_message_with_code("MLANG-E1010", msg)
                        .c_str());
            return false;
        }
    }

    return true;
}

static TypeNode* hoist_anonymous_object_shape(AnonymousObjectShape* shape,
                                              int line,
                                              const std::string& displayName = "");

static StructMemberListNode* build_anonymous_object_members(
    AnonymousObjectShape* shape, int line)
{
    auto* members = new StructMemberListNode();
    if(!shape)
        return members;

    for(auto& entry : shape->children)
    {
        TypeNode* fieldType = nullptr;
        AnonymousObjectShape* child = entry.second;
        if(child && !child->children.empty())
        {
            fieldType = hoist_anonymous_object_shape(child, line);
        }
        else if(child)
        {
            fieldType = infer_anonymous_object_field_type(child->value, line);
        }

        if(!fieldType)
        {
            parseHadError = true;
            const std::string msg =
                "cannot infer type for field '" + entry.first +
                "' in anonymous object literal; use a typed struct "
                "initializer here";
            fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                    yycolumn_token > 0 ? yycolumn_token : 1,
                    mlang::diag::format_message_with_code("MLANG-E1011", msg)
                        .c_str());
            fieldType = new TypeNode(TypeNode::TYPE_INT);
        }

        members->addMember(new StructMemberNode(
            /*isVar=*/0, fieldType, entry.first, /*initExpr=*/nullptr));
    }

    return members;
}

static TypeNode* hoist_anonymous_object_shape(AnonymousObjectShape* shape,
                                              int line,
                                              const std::string& displayName)
{
    char* name = make_anonymous_object_name(line);
    StructMemberListNode* members = build_anonymous_object_members(shape, line);
    ASTNode* def = mla_ast_struct_def(name, NULL, members, 0, 0, 0);
    if(auto* structDef = dynamic_cast<StructDefNode*>(def))
    {
        structDef->deriveDebug = true;
        structDef->debugDisplayName = displayName;
    }
    g_hoistedInlineStructs.push_back(finalize_struct_def_ast(def, line));
    return new StructTypeRefNode(name);
}

static StructLiteralNode* materialize_anonymous_object_literal(
    StructLiteralNode* lit, int line)
{
    if(!lit || !lit->structName.empty())
        return lit;

    AnonymousObjectShape root;
    for(auto& field : lit->fields)
    {
        if(!insert_anonymous_object_shape(&root, field.first, field.second, line))
            return lit;
    }

    TypeNode* rootType = hoist_anonymous_object_shape(&root, line,
                                                      lit->displayTypeName);
    if(auto* rootStruct = dynamic_cast<StructTypeRefNode*>(rootType))
        lit->structName = rootStruct->structName;
    return lit;
}

static TypeNode* infer_anonymous_object_field_type(ExpressionNode* expr, int line)
{
    if(!expr)
        return nullptr;

    if(dynamic_cast<IntLiteralNode*>(expr))
        return new TypeNode(TypeNode::TYPE_I64);
    if(dynamic_cast<BoolLiteralNode*>(expr))
        return new TypeNode(TypeNode::TYPE_BOOL);
    if(dynamic_cast<FloatLiteralNode*>(expr))
        return new TypeNode(TypeNode::TYPE_FLOAT);
    if(dynamic_cast<DoubleLiteralNode*>(expr))
        return new TypeNode(TypeNode::TYPE_DOUBLE);
    if(dynamic_cast<StringLiteralNode*>(expr))
        return new TypeNode(TypeNode::TYPE_STR8);

    if(auto* list = dynamic_cast<ListLiteralNode*>(expr))
    {
        TypeNode* elemType = new TypeNode(TypeNode::TYPE_I64);
        if(list->elements && !list->elements->elements.empty())
        {
            TypeNode* inferred =
                infer_anonymous_object_field_type(list->elements->elements[0],
                                                  line);
            if(inferred)
                elemType = inferred;
        }
        return new GenericListTypeNode(elemType);
    }

    if(auto* map = dynamic_cast<MapLiteralNode*>(expr))
    {
        TypeNode* keyType = new TypeNode(TypeNode::TYPE_STR8);
        TypeNode* valueType = new TypeNode(TypeNode::TYPE_I64);
        if(map->entries && !map->entries->entries.empty())
        {
            auto* first = map->entries->entries[0];
            if(TypeNode* inferredKey =
                   infer_anonymous_object_field_type(first->key, line))
                keyType = inferredKey;
            if(TypeNode* inferredValue =
                   infer_anonymous_object_field_type(first->value, line))
                valueType = inferredValue;
        }
        return new MapTypeNode(keyType, valueType);
    }

    if(auto* tuple = dynamic_cast<TupleLiteralNode*>(expr))
    {
        auto* types = new TypeListNode();
        if(tuple->elements)
        {
            for(auto* element : tuple->elements->elements)
            {
                TypeNode* inferred =
                    infer_anonymous_object_field_type(element, line);
                if(!inferred)
                    return nullptr;
                types->addType(inferred);
            }
        }
        return new TupleTypeNode(types);
    }

    if(auto* lit = dynamic_cast<StructLiteralNode*>(expr))
    {
        if(lit->structName.empty())
            lit = materialize_anonymous_object_literal(lit, line);

        if(lit->structName.empty())
            return nullptr;

        if(lit->typeArgs.empty())
            return new StructTypeRefNode(lit->structName);

        auto* generic = new GenericStructTypeRefNode(lit->structName);
        for(const auto& arg : lit->typeArgs)
            generic->typeArgs.push_back(infer_type_node_from_type_arg_text(arg));
        return generic;
    }

    return nullptr;
}

static ASTNode* finalize_struct_def_ast(ASTNode* node, int line)
{
    if(!node)
        return nullptr;
    node->line = line;
    if(auto* def = dynamic_cast<StructDefNode*>(node))
    {
        propagate_derive_attributes_to_inline_structs(def);
        register_parsed_struct_def(def);
    }
    return node;
}

static char* join_field_path(char* left, char* right)
{
    size_t len = strlen(left) + 1 + strlen(right) + 1;
    char* out = (char*)malloc(len);
    if(!out)
        return left;
    snprintf(out, len, "%s.%s", left, right);
    return out;
}

static ASTNode* make_nested_fn_noop_statement()
{
    return mla_ast_expression_statement(mla_ast_literal_int(0));
}

extern "C" {
    extern bool parseHadError;
}

static void report_brace_list_initializer_suggestion(TypeNode* type, int line,
                                                     int col)
{
    if(dynamic_cast<ArrayTypeNode*>(type) != nullptr)
        return;

    const std::string typeStr = type ? type->toString() : "unknown";
    std::string msg;
    if(dynamic_cast<GenericListTypeNode*>(type) != nullptr ||
       (type && type->kind == TypeNode::TYPE_LIST))
    {
        msg = "list initializer for type '" + typeStr +
              "' uses braces; use '[' and ']' instead of '{' and '}'";
    }
    else
    {
        msg = "braced comma initializer is not valid for type '" + typeStr +
              "'";
    }
    fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
            col > 0 ? col : 1,
            mlang::diag::format_message_with_code("MLANG-E1016", msg).c_str());
    parseHadError = true;
}

static TypeNode* make_type_from_module_path(char* path)
{
    return static_cast<TypeNode*>(mla_ast_struct_type_ref(path));
}

static TypeNode* make_array_type(ASTNode* elementType, long long capacity,
                                 int line, int col)
{
    if(capacity < 0)
    {
        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                col > 0 ? col : 1,
                mlang::diag::format_message_with_code(
                    "MLANG-E1016",
                    "array capacity must be non-negative")
                    .c_str());
        parseHadError = true;
    }

    return new ArrayTypeNode(static_cast<TypeNode*>(elementType),
                             capacity < 0 ? 0 : capacity);
}

static ASTNode* make_multiarray_dimensions(long long dimension)
{
    auto* dimensions = new ListElementsNode();
    dimensions->addElement(new IntLiteralNode(dimension));
    return dimensions;
}

static ASTNode* add_multiarray_dimension(ASTNode* dimensions,
                                         long long dimension)
{
    static_cast<ListElementsNode*>(dimensions)->addElement(
        new IntLiteralNode(dimension));
    return dimensions;
}

static TypeNode* make_multiarray_type(ASTNode* elementType,
                                      ASTNode* dimensionList, int line,
                                      int col, bool elementsMutable)
{
    auto* dimensions = static_cast<ListElementsNode*>(dimensionList);
    TypeNode* result = static_cast<TypeNode*>(elementType);

    for(auto it = dimensions->elements.rbegin();
        it != dimensions->elements.rend(); ++it)
    {
        auto* literal = dynamic_cast<IntLiteralNode*>(*it);
        const int64_t extent = literal ? literal->value : -1;
        if(extent < 0)
        {
            fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                    col > 0 ? col : 1,
                    mlang::diag::format_message_with_code(
                        "MLANG-E1016",
                        "multiarray dimensions must be non-negative")
                        .c_str());
            parseHadError = true;
        }
        const bool isOuterDimension =
            std::next(it) == dimensions->elements.rend();
        if(isOuterDimension)
            result = new MultiArrayTypeNode(result, extent < 0 ? 0 : extent,
                                            elementsMutable);
        else
            result = new ArrayTypeNode(result, extent < 0 ? 0 : extent);
    }
    return result;
}

static void report_colon_semicolon_typo(int line, int col)
{
    const std::string msg =
        "expected ';' to terminate statement, found ':'; use ';' instead of ':'";
    const int column = col > 0 ? col : 1;
    const std::string formatted =
        mlang::diag::format_message_with_code("MLANG-E1017", msg);
    if(!mlang::diag::capture_parser_diagnostic(line, column, formatted))
        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                column, formatted.c_str());
    parseHadError = true;
}

extern int yylex();
extern int yylineno;
extern int yycolumn_token;

// Locations (@n) for rules. An empty rule (optional_branch_prediction before
// `let`/`var`, say) gets the position of the lookahead token after it, which
// the parser has already read, instead of the end of the token before it: a
// rule starting with an empty part then starts at its first real token.
#define YYLLOC_DEFAULT(Current, Rhs, N)                                       \
    do                                                                        \
    {                                                                         \
        if(N)                                                                 \
        {                                                                     \
            (Current).first_line = YYRHSLOC(Rhs, 1).first_line;               \
            (Current).first_column = YYRHSLOC(Rhs, 1).first_column;           \
            (Current).last_line = YYRHSLOC(Rhs, N).last_line;                 \
            (Current).last_column = YYRHSLOC(Rhs, N).last_column;             \
        }                                                                     \
        else if(yychar != YYEMPTY)                                            \
        {                                                                     \
            (Current).first_line = (Current).last_line = yylloc.first_line;   \
            (Current).first_column = (Current).last_column =                  \
                yylloc.first_column;                                          \
        }                                                                     \
        else                                                                  \
        {                                                                     \
            (Current).first_line = (Current).last_line =                      \
                YYRHSLOC(Rhs, 0).last_line;                                   \
            (Current).first_column = (Current).last_column =                  \
                YYRHSLOC(Rhs, 0).last_column;                                 \
        }                                                                     \
    } while(0)

// Record where a statement or top-level item starts (its first token's @n);
// `line` may already point past it when the parser read ahead.
static void mark_start(ASTNode* node, int line, int column)
{
    if(node && line > 0 && node->startLine == 0)
    {
        node->startLine = line;
        node->startCol = column;
    }
}
extern char* yytext;
void yyerror(const char* s);
extern const char* g_targetArchForParse;

class SwitchCaseParseNode : public ASTNode
{
public:
    ExpressionNode* value;
    StatementListNode* body;
    bool isDefault;

    SwitchCaseParseNode(ExpressionNode* v, StatementListNode* b, bool d)
        : value(v), body(b), isDefault(d)
    {
    }

    std::string toString() const override
    {
        return isDefault ? "default" : "case";
    }
};

class SwitchCaseListParseNode : public ASTNode
{
public:
    std::vector<SwitchCaseParseNode*> cases;

    void addCase(SwitchCaseParseNode* c)
    {
        if(c)
            cases.push_back(c);
    }

    std::string toString() const override
    {
        return "switch-case-list";
    }
};

class BuilderSpecNode : public ExpressionNode
{
public:
    std::string typeHint;
    bool isBuilderRoot = false;
    std::vector<std::pair<std::string, ExpressionNode*>> fields;

    BuilderSpecNode(const std::string& hint = "", bool root = false)
        : typeHint(hint), isBuilderRoot(root)
    {
    }

    void addField(const std::string& name, ExpressionNode* value)
    {
        fields.push_back({name, value});
    }

    ExpressionNode* getFieldValue(const std::string& name) const
    {
        for(const auto& field : fields)
        {
            if(field.first == name)
                return field.second;
        }
        return nullptr;
    }

    std::string toString() const override
    {
        return "builder-spec";
    }
};

class BuilderArgListParseNode : public ASTNode
{
public:
    std::vector<ASTNode*> items;

    void addItem(ASTNode* item)
    {
        if(item)
            items.push_back(item);
    }

    std::string toString() const override
    {
        return "builder-arg-list";
    }
};

static std::string builder_lower_camel_name(const std::string& text)
{
    std::string out;
    bool upperNext = false;
    for(char ch : text)
    {
        unsigned char uch = static_cast<unsigned char>(ch);
        if(std::isalnum(uch))
        {
            if(out.empty())
                out.push_back(static_cast<char>(std::tolower(uch)));
            else if(upperNext)
                out.push_back(static_cast<char>(std::toupper(uch)));
            else
                out.push_back(ch);
            upperNext = false;
        }
        else
        {
            upperNext = !out.empty();
        }
    }
    return out;
}

static char* builder_type_hint_from_type_args(ASTNode* typeArgs)
{
    auto* typeList = dynamic_cast<TypeListNode*>(typeArgs);
    if(!typeList || typeList->types.empty() || !typeList->types[0])
        return strdup("");
    return strdup(typeList->types[0]->toString().c_str());
}

static ExpressionNode* materialize_builder_expression(ExpressionNode* expr,
                                                      int line);

static StructLiteralNode* materialize_builder_spec(BuilderSpecNode* spec,
                                                   int line)
{
    if(!spec)
        return nullptr;

    auto* lit = new StructLiteralNode("");
    lit->line = line;
    lit->displayTypeName = spec->typeHint;
    for(const auto& field : spec->fields)
    {
        ExpressionNode* value = materialize_builder_expression(field.second, line);
        lit->addField(field.first, value);
    }
    return materialize_anonymous_object_literal(lit, line);
}

static ExpressionNode* materialize_builder_expression(ExpressionNode* expr,
                                                      int line)
{
    if(!expr)
        return nullptr;

    if(auto* builder = dynamic_cast<BuilderSpecNode*>(expr))
        return materialize_builder_spec(builder, line);

    if(auto* lit = dynamic_cast<StructLiteralNode*>(expr))
    {
        if(lit->structName.empty())
            return materialize_anonymous_object_literal(lit, line);
    }

    return expr;
}

static void emit_builder_error(const std::string& code,
                               const std::string& msg, int line)
{
    parseHadError = true;
    fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
            yycolumn_token > 0 ? yycolumn_token : 1,
            mlang::diag::format_message_with_code(code, msg).c_str());
}

static bool is_integer_type_kind(TypeNode::TypeKind k)
{
    switch(k)
    {
    case TypeNode::TYPE_I8:
    case TypeNode::TYPE_I16:
    case TypeNode::TYPE_I32:
    case TypeNode::TYPE_I64:
    case TypeNode::TYPE_U8:
    case TypeNode::TYPE_U16:
    case TypeNode::TYPE_U32:
    case TypeNode::TYPE_U64:
    case TypeNode::TYPE_INT:
        return true;
    default:
        return false;
    }
}

static bool is_string_type_kind(TypeNode::TypeKind k)
{
    return k == TypeNode::TYPE_STRING || k == TypeNode::TYPE_STR8 ||
           k == TypeNode::TYPE_STR16;
}

static bool is_float_type_kind(TypeNode::TypeKind k)
{
    return k == TypeNode::TYPE_FLOAT || k == TypeNode::TYPE_DOUBLE;
}

static std::string builder_type_description(TypeNode* type)
{
    if(!type)
        return "<unknown>";
    if(auto* sref = dynamic_cast<StructTypeRefNode*>(type))
        return sref->structName;
    if(auto* gref = dynamic_cast<GenericStructTypeRefNode*>(type))
        return gref->structName;
    switch(type->kind)
    {
    case TypeNode::TYPE_BOOL:   return "bool";
    case TypeNode::TYPE_I8:     return "i8";
    case TypeNode::TYPE_I16:    return "i16";
    case TypeNode::TYPE_I32:    return "i32";
    case TypeNode::TYPE_I64:    return "i64";
    case TypeNode::TYPE_U8:     return "u8";
    case TypeNode::TYPE_U16:    return "u16";
    case TypeNode::TYPE_U32:    return "u32";
    case TypeNode::TYPE_U64:    return "u64";
    case TypeNode::TYPE_INT:    return "i32";
    case TypeNode::TYPE_FLOAT:  return "f32";
    case TypeNode::TYPE_DOUBLE: return "f64";
    case TypeNode::TYPE_STRING: return "str8";
    case TypeNode::TYPE_STR8:   return "str8";
    case TypeNode::TYPE_STR16:  return "str16";
    case TypeNode::TYPE_LIST:   return "list";
    case TypeNode::TYPE_MAP:    return "map";
    case TypeNode::TYPE_TUPLE:  return "tuple";
    default:                    return "<type>";
    }
}

static std::string builder_expr_value_description(ExpressionNode* expr, int line)
{
    TypeNode* t = infer_anonymous_object_field_type(expr, line);
    if(!t)
        return "<expression>";
    return builder_type_description(t);
}

static bool builder_value_matches_declared_type(ExpressionNode* value,
                                                TypeNode* declared, int line)
{
    if(!declared)
        return true; // nothing to check
    if(!value)
        return false;

    // Declared is a struct — accept a struct literal (named or anonymous) or
    // a builder spec targeting the same type.
    if(declared->kind == TypeNode::TYPE_STRUCT)
    {
        std::string declaredName;
        if(auto* sref = dynamic_cast<StructTypeRefNode*>(declared))
            declaredName = sref->structName;
        else if(auto* gref = dynamic_cast<GenericStructTypeRefNode*>(declared))
            declaredName = gref->structName;

        if(auto* builder = dynamic_cast<BuilderSpecNode*>(value))
            return builder->typeHint.empty() || builder->typeHint == declaredName;

        if(auto* lit = dynamic_cast<StructLiteralNode*>(value))
        {
            if(lit->displayTypeName == declaredName)
                return true;
            if(!lit->structName.empty() && lit->structName == declaredName)
                return true;
            // An unnamed anonymous struct literal is acceptable — field-level
            // checks happen in IR, not here.
            return lit->structName.empty() && lit->displayTypeName.empty();
        }
        // Allow plain identifier expressions (forward reference to typed values).
        return true;
    }

    TypeNode* inferred = infer_anonymous_object_field_type(value, line);
    if(!inferred)
        return true; // can't verify — trust

    if(declared->kind == inferred->kind)
        return true;

    if(is_integer_type_kind(declared->kind) &&
       is_integer_type_kind(inferred->kind))
        return true;

    if(is_string_type_kind(declared->kind) &&
       is_string_type_kind(inferred->kind))
        return true;

    if(is_float_type_kind(declared->kind) && is_float_type_kind(inferred->kind))
        return true;

    return false;
}

static ASTNode* create_builder_clause(char* name, ASTNode* value, int line)
{
    auto* spec = new BuilderSpecNode();
    spec->line = line;

    const std::string rawName = name ? name : "";
    ExpressionNode* valueExpr =
        materialize_builder_expression(static_cast<ExpressionNode*>(value), line);

    if(rawName.empty())
    {
        emit_builder_error("MLANG-E1015",
                           "builder clause is missing its type name", line);
    }
    else
    {
        StructDefNode* def = lookup_parsed_struct_def(rawName);
        if(!def)
        {
            std::string msg =
                "builder clause '" + rawName +
                "' refers to a type that has not been declared; declare it "
                "with `struct " + rawName + " { value: <type> }` or `field " +
                rawName + ": <type>;` before use";
            emit_builder_error("MLANG-E1014", msg, line);
        }
        else if(!def->members || def->members->members.size() != 1)
        {
            size_t n = def->members ? def->members->members.size() : 0;
            std::string msg =
                "builder clause '" + rawName +
                "' must reference a single-field struct, but '" + rawName +
                "' has " + std::to_string(n) + " fields";
            emit_builder_error("MLANG-E1014", msg, line);
        }
        else
        {
            StructMemberNode* field = def->members->members[0];
            if(field && field->type &&
               !builder_value_matches_declared_type(valueExpr, field->type,
                                                    line))
            {
                std::string msg =
                    "builder clause '" + rawName + "' expects value of type '" +
                    builder_type_description(field->type) + "' but got '" +
                    builder_expr_value_description(valueExpr, line) + "'";
                emit_builder_error("MLANG-E1014", msg, line);
            }
        }
    }

    spec->addField(builder_lower_camel_name(rawName), valueExpr);
    return spec;
}

static std::string derive_builder_child_field_name(BuilderSpecNode* child)
{
    if(!child)
        return "";

    if(auto* nameExpr = dynamic_cast<StringLiteralNode*>(child->getFieldValue("name")))
    {
        std::string derived = builder_lower_camel_name(nameExpr->value);
        if(!derived.empty())
            return derived;
    }

    return builder_lower_camel_name(child->typeHint);
}

static BuilderSpecNode* merge_builder_specs(BuilderSpecNode* lhs,
                                            BuilderSpecNode* rhs, int line)
{
    if(!lhs || !rhs)
        return lhs ? lhs : rhs;

    if(rhs->isBuilderRoot)
    {
        std::string childName = derive_builder_child_field_name(rhs);
        if(childName.empty())
        {
            parseHadError = true;
            const std::string msg =
                "builder child must provide a Name{...} clause or a type hint";
            fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                    yycolumn_token > 0 ? yycolumn_token : 1,
                    mlang::diag::format_message_with_code("MLANG-E1012", msg)
                        .c_str());
            return lhs;
        }

        lhs->addField(childName, rhs);
        return lhs;
    }

    for(const auto& field : rhs->fields)
        lhs->addField(field.first, field.second);
    return lhs;
}

static std::string derive_struct_literal_name_field(StructLiteralNode* lit)
{
    if(!lit)
        return "";

    for(const auto& field : lit->fields)
    {
        if(field.first != "name")
            continue;
        if(auto* nameExpr = dynamic_cast<StringLiteralNode*>(field.second))
            return builder_lower_camel_name(nameExpr->value);
    }

    return "";
}

static ASTNode* create_builder_root(char* typeHint, ASTNode* args, int line)
{
    auto* spec = new BuilderSpecNode(typeHint ? typeHint : "", true);
    spec->line = line;

    if(typeHint && *typeHint)
    {
        if(!lookup_parsed_struct_def(typeHint))
        {
            std::string msg = std::string("builder root 'add<") + typeHint +
                              ">' refers to a type that has not been declared; "
                              "declare `struct " + typeHint +
                              " { ... }` before use";
            emit_builder_error("MLANG-E1014", msg, line);
        }
    }
    else
    {
        emit_builder_error("MLANG-E1015",
                           "builder root `add<...>` requires an explicit type "
                           "argument",
                           line);
    }

    if(!args)
        return spec;

    std::vector<ASTNode*> items;
    if(auto* builderArgs = dynamic_cast<BuilderArgListParseNode*>(args))
        items = builderArgs->items;
    else if(auto* exprArgs = dynamic_cast<ArgumentListNode*>(args))
    {
        for(auto* arg : exprArgs->args)
            items.push_back(arg);
    }
    else
    {
        parseHadError = true;
        const std::string msg = "invalid builder argument list";
        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                yycolumn_token > 0 ? yycolumn_token : 1,
                mlang::diag::format_message_with_code("MLANG-E1013", msg)
                    .c_str());
        return spec;
    }

    for(ASTNode* item : items)
    {
        if(auto* child = dynamic_cast<BuilderSpecNode*>(item))
        {
            merge_builder_specs(spec, child, line);
            continue;
        }

        if(auto* lit = dynamic_cast<StructLiteralNode*>(item))
        {
            if(lit->fields.size() <= 1)
            {
                for(const auto& field : lit->fields)
                    spec->addField(field.first, field.second);
            }
            else
            {
                std::string childName = derive_struct_literal_name_field(lit);
                if(childName.empty())
                    childName = builder_lower_camel_name(spec->typeHint);
                spec->addField(childName, lit);
            }
            continue;
        }

        parseHadError = true;
        const std::string msg =
            "builder arguments must be builder clauses or nested add<...>(...) "
            "expressions";
        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                yycolumn_token > 0 ? yycolumn_token : 1,
                mlang::diag::format_message_with_code("MLANG-E1013", msg)
                    .c_str());
        break;
    }

    return spec;
}

static ASTNode* create_builder_arg_list(ASTNode* item)
{
    auto* list = new BuilderArgListParseNode();
    list->addItem(item);
    return list;
}

static ASTNode* add_builder_arg(ASTNode* listNode, ASTNode* item)
{
    auto* list = dynamic_cast<BuilderArgListParseNode*>(listNode);
    if(list)
        list->addItem(item);
    return listNode;
}

static ASTNode* make_builder_clause_tuple_value(ASTNode* elements)
{
    auto* list = dynamic_cast<ListElementsNode*>(elements);
    if(list && list->elements.size() == 1)
        return list->elements[0];
    return mla_ast_tuple_literal(elements);
}

static int g_switchTempCounter = 0;

static char* make_switch_temp_name()
{
    char buf[64];
    snprintf(buf, sizeof(buf), "__switch_tmp_%d", g_switchTempCounter++);
    return strdup(buf);
}

static ASTNode* create_switch_case_node(ASTNode* value, ASTNode* body,
                                        int isDefault, int line, int col)
{
    auto* blockBody = dynamic_cast<BlockStatementNode*>(body);
    StatementListNode* stmtList =
        blockBody ? blockBody->statements
                  : dynamic_cast<StatementListNode*>(body);
    auto* node = new SwitchCaseParseNode(static_cast<ExpressionNode*>(value),
                                         stmtList, isDefault != 0);
    node->line = line;
    node->col = col;
    return node;
}

static ASTNode* create_switch_case_list_node(ASTNode* firstCase)
{
    auto* list = new SwitchCaseListParseNode();
    list->addCase(dynamic_cast<SwitchCaseParseNode*>(firstCase));
    return list;
}

static ASTNode* add_switch_case_node(ASTNode* listNode, ASTNode* caseNode)
{
    auto* list = dynamic_cast<SwitchCaseListParseNode*>(listNode);
    if(list)
        list->addCase(dynamic_cast<SwitchCaseParseNode*>(caseNode));
    return listNode;
}

static ASTNode* create_switch_statement_desugared(ASTNode* subject,
                                                  ASTNode* caseListNode,
                                                  int line, int col)
{
    auto* cases = dynamic_cast<SwitchCaseListParseNode*>(caseListNode);
    char* tempName = make_switch_temp_name();
    ASTNode* letStmt = create_let_declaration(NULL, tempName, subject);
    if(letStmt)
    {
        letStmt->line = line;
        letStmt->col = col;
    }

    ASTNode* blockList = create_statement_list(letStmt);
    StatementListNode* defaultBody = nullptr;
    std::vector<SwitchCaseParseNode*> normalCases;

    if(cases)
    {
        for(auto* caseNode : cases->cases)
        {
            if(!caseNode)
                continue;
            if(caseNode->isDefault)
            {
                if(defaultBody)
                {
                    parseHadError = true;
                    yyerror("duplicate default case in switch");
                    continue;
                }
                defaultBody = caseNode->body;
                continue;
            }
            normalCases.push_back(caseNode);
        }
    }

    StatementListNode* currentElse = defaultBody;
    for(auto it = normalCases.rbegin(); it != normalCases.rend(); ++it)
    {
        SwitchCaseParseNode* caseNode = *it;
        ASTNode* lhs = create_identifier_line(strdup(tempName), line);
        auto* cmp = new BinaryOpNode(
            BinaryOpNode::OP_EQ, static_cast<ExpressionNode*>(lhs),
            caseNode->value);
        cmp->line = line;
        cmp->col = col;
        ASTNode* ifStmt =
            create_if_statement(cmp, caseNode->body, NULL, currentElse);
        if(ifStmt)
        {
            ifStmt->line = line;
            ifStmt->col = col;
        }
        currentElse = static_cast<StatementListNode*>(
            create_statement_list(ifStmt));
    }

    if(currentElse)
    {
        for(auto* stmt : currentElse->statements)
            blockList = add_statement(blockList, stmt);
    }

    auto* block = dynamic_cast<BlockStatementNode*>(
        create_block_statement(blockList));
    if(block)
    {
        block->line = line;
        block->col = col;
    }
    return block;
}

static int parser_host_is_windows()
{
#if defined(_WIN32)
    return 1;
#else
    return 0;
#endif
}

static std::string parser_normalize_target_arch_name(const std::string& arch)
{
    if(arch == "x86_64" || arch == "amd64" || arch == "x64")
        return "x64";
    if(arch == "aarch64" || arch == "arm64")
        return "aarch64";
    if(arch == "x86" || arch == "i386" || arch == "i686")
        return "x86";
    return arch;
}

static int parser_host_is_linux()
{
#if defined(__linux__)
    return 1;
#else
    return 0;
#endif
}

static int parser_host_is_macos()
{
#if defined(__APPLE__) && defined(__MACH__)
    return 1;
#else
    return 0;
#endif
}

static int parser_host_is_posix()
{
#if defined(_WIN32)
    return 0;
#elif defined(__unix__) || defined(__unix) || defined(__APPLE__) || \
    defined(__MACH__) || defined(__linux__)
    return 1;
#else
    return 0;
#endif
}

static int parser_host_is_x64()
{
#if defined(__x86_64__) || defined(_M_X64)
    return 1;
#else
    return 0;
#endif
}

static int parser_host_is_aarch64()
{
#if defined(__aarch64__) || defined(_M_ARM64)
    return 1;
#else
    return 0;
#endif
}

static int parser_arch_attr_matches(long long mask)
{
    const long long ARCH_X86_64 = 1LL << 0;
    const long long ARCH_AARCH64 = 1LL << 1;
    std::string target = parser_normalize_target_arch_name(
        g_targetArchForParse ? g_targetArchForParse : "");
    if(target.empty())
    {
        if(parser_host_is_aarch64())
            target = "aarch64";
        else if(parser_host_is_x64())
            target = "x64";
    }
    if(mask == 0)
        return 1;
    if((mask & ARCH_X86_64) && target == "x64")
        return 1;
    if((mask & ARCH_AARCH64) && target == "aarch64")
        return 1;
    return 0;
}

static int validate_property_flags(int flags)
{
    if((flags & PROPERTY_FLAG_RECURSIVE) &&
       !(flags & PROPERTY_FLAG_MUTEX))
    {
        parseHadError = true;
        yyerror("@property(recursive) requires mutex");
        return PROPERTY_FLAG_NONE;
    }
    if((flags & PROPERTY_FLAG_ATOMIC) && (flags & PROPERTY_FLAG_MUTEX))
    {
        parseHadError = true;
        yyerror("@property(atomic) cannot be combined with mutex");
        return PROPERTY_FLAG_NONE;
    }
    if((flags & PROPERTY_FLAG_HIDDEN) &&
       (flags & PROPERTY_FLAG_PROTECTED))
    {
        parseHadError = true;
        yyerror("@property(hidden) cannot be combined with protected");
        return PROPERTY_FLAG_NONE;
    }
    return flags;
}

// Source file name used in error messages (set by main before yyparse())
const char* g_sourceFile = "<input>";
const char* g_targetArchForParse = "";

// External reference to programRoot defined in globals.cpp
extern "C" {
    extern ASTNode* programRoot;
    extern bool parseHadError;
}

// Function prototypes for AST node creation
ASTNode* mla_ast_program(ASTNode* top_level_list);
ASTNode* mla_ast_top_level_list(ASTNode* item);
ASTNode* mla_ast_add_to_top_level_list(ASTNode* list, ASTNode* item);
ASTNode* create_struct_list(ASTNode* struct_def);
ASTNode* add_struct_to_list(ASTNode* list, ASTNode* struct_def);
ASTNode* create_function_list(ASTNode* function);
ASTNode* add_function_to_list(ASTNode* list, ASTNode* function);
ASTNode* mla_ast_function_def(ASTNode* type, char* name, ASTNode* params, ASTNode* body, int is_public, int is_extern);
ASTNode* mla_ast_type_node(int type);
ASTNode* mla_ast_parameter_list(ASTNode* param);
ASTNode* mla_ast_empty_parameter_list();
ASTNode* set_parameter_list_vararg(ASTNode* list);
ASTNode* mla_ast_parameter(ASTNode* type, char* name);
ASTNode* add_parameter(ASTNode* list, ASTNode* param);
ASTNode* mla_ast_statement_list_create(ASTNode* stmt);
ASTNode* create_empty_statement_list();
ASTNode* add_statement(ASTNode* list, ASTNode* stmt);
ASTNode* mla_ast_statement_list_add(ASTNode* list, ASTNode* stmt);
ASTNode* mla_ast_assignment(char* name, ASTNode* expr, int line);
ASTNode* create_field_access(char* struct_name, char* field_name, int line);
ASTNode* mla_ast_field_assignment(char* struct_name, char* field_name, ASTNode* expr, int line);
ASTNode* mla_ast_chained_field_assignment(ASTNode* target, ASTNode* expr, int line);
ASTNode* mla_ast_return_stmt(ASTNode* expr);
ASTNode* mla_ast_literal_int(int64_t value);
ASTNode* mla_ast_literal_bool(int value);
ASTNode* mla_ast_literal_float(float value);
ASTNode* mla_ast_literal_double(double value);
ASTNode* mla_ast_literal_string(char* value);
ASTNode* mla_ast_inline_asm(ASTNode* type, char* asm_text, char* arch_name,
                            ASTNode* args, int is_volatile, int line);
ASTNode* mla_ast_module_asm(char* asm_text, char* arch_name, int line);
ASTNode* create_identifier(char* name);
ASTNode* create_identifier_line(char* name, int line);
ASTNode* create_identifier_at(char* name, int line, int col);
ASTNode* mla_ast_binary_op(int op, ASTNode* left, ASTNode* right);
ASTNode* mla_ast_fold_expression(int op, ASTNode* pack_expr, int is_right_fold);
ASTNode* mla_ast_ternary_expression(ASTNode* cond, ASTNode* t, ASTNode* f, int line);
ASTNode* mla_ast_try_expression(ASTNode* expr, int line);
ASTNode* mla_ast_sizeof_type_expression(ASTNode* type, int line);
ASTNode* mla_ast_sizeof_value_expression(ASTNode* expr, int line);
ASTNode* mla_ast_cexpr_expression(ASTNode* expr, int line);
ASTNode* create_function_call(char* name, ASTNode* arg1, ASTNode* arg2, int line);
ASTNode* create_function_call_multi(char* name, ASTNode* args, int line);
ASTNode* mla_argument_list_create(ASTNode* arg);
ASTNode* mla_argument_list_add(ASTNode* list, ASTNode* arg);
ASTNode* mla_function_call_simple(char* name, ASTNode* arg1, ASTNode* arg2, int line);
ASTNode* mla_function_call_from_list(char* name, ASTNode* args, int line);
ASTNode* mla_ast_result_constructor(char* variant, ASTNode* type_args, ASTNode* args, int line);
ASTNode* mla_ast_list_literal(ASTNode* elements);
ASTNode* mla_ast_list_element_list(ASTNode* element);
ASTNode* mla_ast_list_element_list_add(ASTNode* list, ASTNode* element);
ASTNode* mla_ast_array_fill(ASTNode* value, ASTNode* count);
ASTNode* create_if_statement(ASTNode* condition, ASTNode* then_branch, ASTNode* else_if_branch, ASTNode* else_branch);
ASTNode* mla_ast_if_statement(ASTNode* condition, ASTNode* then_branch, ASTNode* else_if_branch, ASTNode* else_branch);
ASTNode* mla_ast_if_statement_with_init(ASTNode* condition_init, ASTNode* condition, ASTNode* then_branch, ASTNode* else_if_branch, ASTNode* else_branch);
ASTNode* mla_ast_cexpr_if_statement(ASTNode* condition, ASTNode* then_branch, ASTNode* else_if_branch, ASTNode* else_branch);
ASTNode* create_let_declaration(ASTNode* type, char* name, ASTNode* expr);
ASTNode* create_cexpr_declaration(ASTNode* type, char* name, ASTNode* expr);
ASTNode* mla_ast_var_declaration(ASTNode* type, char* name, ASTNode* expr);
ASTNode* mla_ast_cast_expression(int type, ASTNode* expr);
ASTNode* mla_ast_narrow_cast_expression(ASTNode* type, ASTNode* expr, int line);
ASTNode* mla_ast_field_access_expr(ASTNode* object, char* field_name, int line);
ASTNode* mla_ast_struct_def(char* name, char* base_name, ASTNode* members,
                            int is_public, int derive_debug,
                            int derive_json);
ASTNode* mla_ast_struct_member_list(ASTNode* member);
ASTNode* mla_ast_struct_member_list_add(ASTNode* list, ASTNode* member);
ASTNode* mla_ast_struct_member(int is_var, ASTNode* type, char* name, ASTNode* init_expr);
ASTNode* mla_ast_struct_member_with_property(int is_var, ASTNode* type, char* name, ASTNode* init_expr, int is_property, int is_readonly, int property_flags);
ASTNode* mla_ast_struct_method(ASTNode* type, char* name, ASTNode* params, ASTNode* body, int is_public, int is_static);
ASTNode* mla_ast_struct_member_add_method(ASTNode* list, ASTNode* method);
ASTNode* mla_ast_trait_def(char* name, int line);
ASTNode* mla_ast_impl_block(char* struct_name, ASTNode* type_params, char* trait_name);
ASTNode* mla_ast_impl_add_method(ASTNode* impl, ASTNode* method);

ASTNode* mla_ast_struct_member_list(ASTNode* member);
ASTNode* mla_ast_struct_member_list_add(ASTNode* list, ASTNode* member);
ASTNode* mla_ast_struct_member(int is_var, ASTNode* type, char* name, ASTNode* init_expr);
ASTNode* mla_ast_struct_member_with_property(int is_var, ASTNode* type, char* name, ASTNode* init_expr, int is_property, int is_readonly, int property_flags);
ASTNode* mla_ast_struct_method(ASTNode* type, char* name, ASTNode* params, ASTNode* body, int is_public, int is_static);
ASTNode* mla_ast_struct_member_add_method(ASTNode* list, ASTNode* method);
ASTNode* mla_ast_struct_init(char* type_name, char* var_name);
ASTNode* mla_ast_method_call_expr(ASTNode* object, char* method_name, ASTNode* args, int line);
ASTNode* mla_ast_list_type();
ASTNode* mla_ast_list_literal(ASTNode* elements);
ASTNode* mla_ast_list_element_list(ASTNode* element);
ASTNode* mla_ast_list_element_list_add(ASTNode* list, ASTNode* element);
ASTNode* mla_ast_for_range(char* var_name, ASTNode* range, ASTNode* body, int line);
ASTNode* mla_ast_for_iterator(char* var_name, ASTNode* iterable, ASTNode* body, int line);
ASTNode* mla_ast_while_statement(ASTNode* condition, ASTNode* body, int line,
                                int uses_colon_without_guard);
ASTNode* mla_ast_range_expression(ASTNode* start, ASTNode* end, int inclusive);
ASTNode* mla_ast_mod_declaration(char* name, int line);
ASTNode* mla_ast_use_declaration(char* module_name, char* item_name, int line);
ASTNode* mla_ast_use_declaration_alias(char* module_name, char* item_name, char* alias_name, int line);
ASTNode* mla_ast_use_module_alias_declaration(char* module_name, char* alias_name, int line);
ASTNode* mla_ast_use_all_declaration(char* module_name, int line);
ASTNode* mla_ast_type_alias(char* name, ASTNode* type_params,
                           ASTNode* aliased_type);
ASTNode* mla_ast_print_stmt(int kind, char* format_str, ASTNode* args, int line);
ASTNode* mla_ast_debug_print_stmt(char* format_str, ASTNode* args, int line);
ASTNode* mla_ast_print_expr_stmt(int kind, ASTNode* expr, int line);
ASTNode* mla_ast_argument_list(ASTNode* arg);
ASTNode* mla_ast_format_argument(char* name, ASTNode* value);
ASTNode* mla_ast_format_argument_list_create(ASTNode* arg);
ASTNode* mla_ast_format_argument_list_add(ASTNode* list, ASTNode* arg);

ASTNode* mla_ast_enum_variant(char* name, int has_explicit_value, long long explicit_value);
ASTNode* mla_ast_enum_variant_string(char* name, char* explicit_string_value);
ASTNode* mla_ast_enum_variant_list(ASTNode* variant);
ASTNode* mla_ast_enum_variant_list_add(ASTNode* list, ASTNode* variant);
ASTNode* mla_ast_enum_variant_ref(char* name, char* ref_enum_name, char* ref_variant_name);
ASTNode* mla_ast_enum_literal(char* enum_name, char* variant_name, int line);

ASTNode* add_argument(ASTNode* list, ASTNode* arg);
ASTNode* mla_ast_format_expr(char* format_str, ASTNode* args, int line);
ASTNode* mla_ast_assert_eq(ASTNode* left, ASTNode* right, int line);
ASTNode* mla_ast_assert(ASTNode* condition, int line);
ASTNode* mla_ast_static_assert(ASTNode* condition, int line);
ASTNode* mla_ast_expression_statement(ASTNode* expr);
ASTNode* create_statement_list(ASTNode* stmt);
ASTNode* add_statement(ASTNode* list, ASTNode* stmt);
ASTNode* create_block_statement(ASTNode* stmt_list);
ASTNode* mla_ast_unsafe_block(ASTNode* block, int line);
ASTNode* mla_ast_break_stmt(int line);
ASTNode* mla_ast_continue_stmt(int line);
ASTNode* mla_ast_generic_list_type(ASTNode* element_type);
ASTNode* mla_ast_map_type(ASTNode* key_type, ASTNode* value_type);
ASTNode* mla_ast_map_literal(ASTNode* entries);
ASTNode* mla_ast_map_entry_list(ASTNode* entry);
ASTNode* add_map_entry(ASTNode* list, ASTNode* entry);
ASTNode* mla_ast_map_entry(ASTNode* key, ASTNode* value);
ASTNode* mla_ast_map_entry(ASTNode* key, ASTNode* value);
ASTNode* mla_ast_map_entry_list_create(ASTNode* entry);
ASTNode* mla_ast_map_entry_list_add(ASTNode* list, ASTNode* entry);
ASTNode* mla_ast_map_literal(ASTNode* entries);
ASTNode* mla_ast_index_expression(ASTNode* base, ASTNode* index, int line);
ASTNode* mla_ast_tuple_type(ASTNode* type_list);
ASTNode* mla_ast_type_list(ASTNode* type);
ASTNode* add_type_to_list(ASTNode* list, ASTNode* type);
ASTNode* mla_ast_tuple_literal(ASTNode* elements);
ASTNode* mla_ast_tuple_access(ASTNode* tuple, int index, int line);
ASTNode* create_map_keys_iterator(ASTNode* map_expr, int line);
ASTNode* create_map_values_iterator(ASTNode* map_expr, int line);
ASTNode* create_map_entries_iterator(ASTNode* map_expr, int line);
ASTNode* mla_ast_struct_type_ref(char* name);
ASTNode* mla_ast_generic_struct_type_ref(char* name, ASTNode* type_args);
ASTNode* create_len_expression(ASTNode* expr, int line);
ASTNode* mla_ast_method_call(ASTNode* object, char* method, ASTNode* args, int line);
// Generic structs and impl blocks
ASTNode* create_type_param_list(char* param);
ASTNode* add_type_param(ASTNode* list, char* param);
ASTNode* create_bounded_type_param_list(char* param, char* trait_name);
ASTNode* add_bounded_type_param(ASTNode* list, char* param, char* trait_name);
ASTNode* mla_ast_generic_struct_def(char* name, char* base_name,
                                    ASTNode* type_params, ASTNode* members,
                                    int is_public, int derive_debug,
                                    int derive_json);
ASTNode* mla_ast_trait_def(char* name, int line);
ASTNode* mla_ast_impl_block(char* struct_name, ASTNode* type_params, char* trait_name);
ASTNode* mla_ast_impl_add_method(ASTNode* impl, ASTNode* method);
ASTNode* mla_ast_struct_literal(char* struct_name, ASTNode* type_args, ASTNode* fields, int line);
ASTNode* mla_ast_struct_field_init_list(char* field_name, ASTNode* value);
ASTNode* mla_ast_struct_field_init_list_add(ASTNode* list, char* field_name, ASTNode* value);
ASTNode* create_match_pattern(char* name, char* binding, int line);
ASTNode* create_match_literal_pattern(ASTNode* literal, int line);
ASTNode* create_match_arm(ASTNode* pattern, ASTNode* expr, int line);
ASTNode* create_match_arm_list(ASTNode* arm);
ASTNode* add_match_arm(ASTNode* list, ASTNode* arm);
ASTNode* create_match_expression(ASTNode* target, ASTNode* arms, int line);
ASTNode* mla_ast_enum_variant_list(ASTNode* variant);
ASTNode* mla_ast_enum_variant_list_add(ASTNode* list, ASTNode* variant);
ASTNode* mla_ast_enum_literal(char* enum_name, char* variant_name, int line);
ASTNode* mla_ast_pointer_type(ASTNode* element_type);
ASTNode* mla_ast_reference_type(ASTNode* element_type, int is_mutable);
ASTNode* create_trait_object_type(char* trait_name);
ASTNode* create_closure(ASTNode* body);
ASTNode* create_closure_with_params(ASTNode* params, ASTNode* body);
ASTNode* mla_ast_for_enumerate(char* index_var, char* val_var, ASTNode* iterable,
                            ASTNode* body, int line);
ASTNode* mla_ast_array_fill(ASTNode* value, ASTNode* count);
ASTNode* mla_ast_update_expression(int kind, int is_prefix, ASTNode* operand,
                                   int line);

// Desugar `lhs op= rhs` into `lhs = lhs op rhs`.
// Only simple identifier LHS is supported; for other LHS forms an error is
// set and a dummy node is returned.
static ASTNode* make_compound_assign(ASTNode* lhs, int op, ASTNode* rhs,
                                     int line)
{
    if(auto* id = dynamic_cast<IdentifierNode*>(lhs))
    {
        // Fresh IdentifierNode for the read side — must not reuse lhs pointer.
        auto* readExpr = new IdentifierNode(id->name);
        readExpr->line = line;
        return mla_ast_assignment(const_cast<char*>(id->name.c_str()),
                                 mla_ast_binary_op(op, readExpr, rhs), line);
    }
    // Compound assignment on field/index LHS: build a chained assignment where
    // the lhs node serves as the write target and a clone serves as the read.
    // For now we reuse lhs in the read position (DAG), which is safe as long as
    // the AST is read-only after construction and nodes are never freed.
    return create_chained_field_assignment(
        lhs, mla_ast_binary_op(op, lhs, rhs), line);
}
ASTNode* create_deref_assignment(ASTNode* pointer_expr, ASTNode* expr, int line);

// Concatenate two trait-name C-strings into a fresh "lhs+rhs" buffer used by
// the `T: A + B` bound grammar. Both inputs are expected to be heap-allocated
// (lexer-strdup'd or returned from a previous join), and they are freed
// here. The caller owns the returned pointer.
static char* trait_bound_concat(const char* lhs, const char* rhs)
{
    if(!lhs || !*lhs)
        return rhs ? strdup(rhs) : strdup("");
    if(!rhs || !*rhs)
        return strdup(lhs);
    const size_t lhsLen = strlen(lhs);
    const size_t rhsLen = strlen(rhs);
    char* joined = static_cast<char*>(malloc(lhsLen + rhsLen + 2));
    if(!joined)
        return nullptr;
    memcpy(joined, lhs, lhsLen);
    joined[lhsLen] = '+';
    memcpy(joined + lhsLen + 1, rhs, rhsLen);
    joined[lhsLen + 1 + rhsLen] = '\0';
    return joined;
}

static void bind_impl_self_types(ImplBlockNode* implBlock)
{
    if(!implBlock)
    {
        return;
    }
    for(auto* method : implBlock->methods)
    {
        if(!method || !method->parameters)
        {
            continue;
        }
        for(auto* param : method->parameters->parameters)
        {
            if(!param || param->name != "self")
            {
                continue;
            }
            auto* selfType = dynamic_cast<StructTypeRefNode*>(param->type);
            if(selfType && selfType->structName == "Self")
            {
                param->type = new StructTypeRefNode(implBlock->structName);
            }
        }
    }
}
static ASTNode* make_literal_operator(char* suffix, ASTNode* parameters,
                                      ASTNode* result, ASTNode* body,
                                      int line, int column)
{
    auto report = [&](const std::string& message) {
        parseHadError = true;
        const auto formatted = mlang::diag::format_message_with_code("MLANG-E1019", message);
        if(!mlang::diag::capture_parser_diagnostic(line, column, formatted))
            fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line, column, formatted.c_str());
    };
    const std::string name = suffix ? suffix : "";
    if(name.size() < 2 || name.front() != '_')
        report("user-defined literal suffix must begin with '_' and contain a name");
    auto* params = static_cast<ParameterListNode*>(parameters);
    auto* returnType = static_cast<TypeNode*>(result);
    TypeNode::TypeKind input = TypeNode::TYPE_VOID;
    if(params && !params->isVarArg && params->parameters.size() == 1)
        input = params->parameters.front()->type->kind;
    if(!mlang::literals::inputName(input))
        report("literal operator requires exactly one builtin u64, f64, or str8 value parameter");
    if(!returnType || !mlang::literals::isBuiltinResult(returnType->kind))
        report("literal operator must return a builtin scalar or string type");
    const std::string internalName = mlang::literals::operatorName(name, input);
    auto* fn = mla_ast_function_def(result, const_cast<char*>(internalName.c_str()), parameters, body, 0, 0);
    fn->line = line;
    fn->col = column;
    return fn;
}

enum UpdateKind
{
    UPDATE_INCREMENT = 0,
    UPDATE_DECREMENT = 1
};

enum UpdatePosition
{
    UPDATE_PREFIX = 1,
    UPDATE_POSTFIX = 0
};
%}

%union {
    long long ival;
    float fval;
    double dval;
    char* sval;
    struct ASTNode* ast;
}

%token <sval> IDENTIFIER STRING_LITERAL LITERAL_OPERATOR_NAME
%token <ival> INT_LITERAL ALIGN_ATTR
%token <ast> TYPED_INT_LITERAL USER_DEFINED_LITERAL
%token <fval> FLOAT_LITERAL
%token <dval> DOUBLE_LITERAL
%token FUNCTION RETURN IF ELSE LIKELY UNLIKELY VOID BOOL BIT FLOAT DOUBLE STR8 STR16 ARRAY FIXEDARRAY MULTIARRAY MUTMULTIARRAY LIST MAP TUPLE PTR STRUCT ENUM FIELD
%token QUESTION TRY_QUESTION
%token ELLIPSIS
%token MATCH TRY CATCH THROW SWITCH CASE DEFAULT
%token PUB IMPL TRAIT DYN
%token EXTERN
%token STATIC CEXPR CEVAL CINIT GENERIC CONCEPT REQ WHERE TYPENAME NOEXCEPT
%token ASM VOLATILE SIZEOF
%token TRUE_LIT FALSE_LIT
%token I8 I16 I32 I64 U8 U16 U32 U64
%token LET VAR OBJECT
%token FOR WHILE IN DOTDOT DOTDOTEQ BREAK CONTINUE
%token MOD NAMESPACE USE AS ALIAS TYPE_KW COLONCOLON
%token PRINTLN PRINT EPRINTLN EPRINT DEBUGPRINT DEBUGJSONPRINT FORMAT ASSERT_EQ ASSERT STATIC_ASSERT IS_CONSTRUCTIBLE UNSAFE
%token WINDOWS_MACRO POSIX_MACRO LINUX_MACRO MACOS_MACRO
%token X64_MACRO AARCH64_MACRO
%token PLUS_PLUS MINUS_MINUS
%token PLUS MINUS MULTIPLY DIVIDE MODULO ASSIGN AMP AMP_MUT AMP_AMP PIPE PIPE_PIPE PIPE_GT CARET NOT TILDE SHL SHR
%token PLUS_ELLIPSIS MULTIPLY_ELLIPSIS AMP_AMP_ELLIPSIS PIPE_PIPE_ELLIPSIS COMMA_ELLIPSIS
%token PLUS_ASSIGN MINUS_ASSIGN MULTIPLY_ASSIGN DIVIDE_ASSIGN MODULO_ASSIGN AMP_ASSIGN PIPE_ASSIGN CARET_ASSIGN SHL_ASSIGN SHR_ASSIGN
%token <sval> DEREF_ASSIGN_IDENT
%token LT GT LE GE EQ NE SPACESHIP
%token LBRACE RBRACE LPAREN RPAREN LBRACKET RBRACKET SEMICOLON COMMA ARROW COLON DOT COLON_BLOCK
%token FAT_ARROW
%token GENERIC_LT
%token KEYS_METHOD VALUES_METHOD ENTRIES_METHOD
%token ITER_METHOD INTO_ITER_METHOD ENUMERATE_METHOD
%token ITER_ENUMERATE_METHOD INTO_ITER_ENUMERATE_METHOD
%token CAST_INT CAST_FLOAT CAST_DOUBLE
%token NARROW_CAST
%token VEC_MACRO
%token DERIVE_DEBUG DERIVE_JSON
%token TEST_ATTR
%token FIXTURE_ATTR
%token PROPERTY_ATTR
%token X86_64_ATTR
%token AARCH64_ATTR
%token INLINE_ATTR
%token INLINE_ALWAYS_ATTR
%token INLINE_NEVER_ATTR

%type <ast> program top_level_list top_level_item test_function_def
%type <ast> module_asm_declaration literal_function_def concept_def optional_constraint
%type <ast> requires_expression requirement_body requirement_list requirement compound_requirement
%type <ast> requirement_parameters requirement_parameter_list requirement_parameter
%type <ast> inline_function_def
%type <ast> arch_gated_function_def arch_gated_test_function_def arch_gated_inline_function_def
%type <ast> type_alias_def namespace_block namespace_alias_def
%type <ast> struct_def field_def enum_def enum_variant_list enum_variant
%type <ast> function_def type function_type_parameters parameter_list parameters parameter closure_parameters closure_parameter
%type <ast> statement_list statement expression ternary_expression cast_expression
%type <ast> switch_subject_expression switch_case_value
%type <ast> block_condition_expression block_condition_logical_or block_condition_logical_and
%type <ast> block_condition_bitor block_condition_bitxor block_condition_bitand
%type <ast> block_condition_equality block_condition_relational block_condition_shift
%type <ast> condition_additive
%type <ast> condition_multiplicative condition_unary condition_postfix
%type <ast> condition_primary
%type <ast> if_statement raw_if_statement cexpr_if_statement cexpr_else_if_list cexpr_else_if else_if_list else_if raw_else_if optional_else cexpr_optional_else
%type <ast> struct_member_list struct_member struct_method struct_init
%type <ast> list_literal list_elements
%type <ast> let_statement cexpr_declaration var_statement assignment_statement expression_statement nested_function_statement
%type <ival> optional_branch_prediction
%type <ast> return_statement block_statement colon_block_statement colon_statement for_statement while_statement range_expression
%type <ast> throw_statement try_catch_statement switch_statement switch_case_list switch_case switch_default_case
%type <ast> break_statement continue_statement
%type <ast> primary_expression postfix_expression function_call fold_expression asm_expression pipe_expression
%type <ast> mod_declaration use_declaration
%type <sval> module_path mod_module_path trait_bound_chain
%type <ast> print_statement argument_list format_argument format_argument_list assert_eq_statement assert_statement static_assert_statement
%type <ast> global_var_statement static_var_statement
%type <sval> asm_constraints
%type <ast> map_literal map_entries map_entry index_expression
%type <ast> tuple_type type_list tuple_literal tuple_elements
%type <ast> multiarray_dimensions brace_array_initializer brace_array_elements brace_array_element
%type <ast> map_iterator
%type <ast> type_param_list impl_block impl_method_list struct_literal struct_field_init_list trait_def trait_method_decl_list trait_method_decl
%type <ast> match_expression match_arm_list match_arm match_pattern match_target match_atom match_binary_expression
%type <ast> builder_arg_list builder_arg builder_clause builder_clause_value builder_clause_value_list
%type <ival> compile_time_specifier
%type <ival> enum_base_type_opt enum_backing_type enum_int_type
%type <ival> arch_attr arch_attr_list
%type <ival> property_options_opt property_option_list property_option
%type <sval> field_path builtin_type_name

%left PIPE_PIPE
%left PIPE_GT
%left AMP_AMP
%left PIPE
%left CARET
%left AMP
%left LT GT LE GE EQ NE SPACESHIP
%left SHL SHR
%left PLUS MINUS
%left MULTIPLY DIVIDE MODULO

%start program

%%

program
    : top_level_list {
        $$ = mla_ast_program(append_hoisted_nested_functions($1));
        programRoot = $$;  /* Store the result in the global variable */
    }
    ;

top_level_list
    : top_level_item { mark_start($1, @1.first_line, @1.first_column); $$ = mla_ast_top_level_list($1); }
    | top_level_list top_level_item { mark_start($2, @2.first_line, @2.first_column); $$ = mla_ast_add_to_top_level_list($1, $2); }
    ;

top_level_item
    : struct_def
    | field_def
    | enum_def
    | trait_def
    | function_def
    | literal_function_def
    | concept_def
    | test_function_def
    | inline_function_def
    | arch_gated_function_def
    | arch_gated_test_function_def
    | arch_gated_inline_function_def
    | mod_declaration
    | use_declaration
    | namespace_alias_def
    | type_alias_def
    | namespace_block
    | impl_block
    | cexpr_declaration
    | global_var_statement
    | ALIGN_ATTR global_var_statement
        { if($1 == 0 || ($1 & ($1 - 1))) yyerror("storage alignment must be a nonzero power of two, at most 2^29"); static_cast<VarDeclNode*>($2)->storageAlignment = $1; $$ = $2; }
    | module_asm_declaration
    ;

module_asm_declaration
    : ASM IDENTIFIER LPAREN STRING_LITERAL RPAREN SEMICOLON
        { $$ = mla_ast_module_asm($4, $2, yylineno); }
    ;

module_path
    : IDENTIFIER
        { $$ = resolve_namespace_alias_cstr($1); }
    | module_path COLONCOLON IDENTIFIER
        { $$ = join_module_path($1, $3); }
    ;

mod_module_path
    : IDENTIFIER
        { $$ = resolve_namespace_alias_cstr($1); }
    | ARRAY
        { $$ = strdup("array"); }
    | MULTIARRAY
        { $$ = strdup("multiarray"); }
    | MUTMULTIARRAY
        { $$ = strdup("mutmultiarray"); }
    | mod_module_path COLONCOLON IDENTIFIER
        { $$ = join_module_path($1, $3); }
    | mod_module_path COLONCOLON ARRAY
        { $$ = join_module_path($1, strdup("array")); }
    | mod_module_path COLONCOLON MULTIARRAY
        { $$ = join_module_path($1, strdup("multiarray")); }
    | mod_module_path COLONCOLON MUTMULTIARRAY
        { $$ = join_module_path($1, strdup("mutmultiarray")); }
    ;

mod_declaration
    : MOD mod_module_path SEMICOLON
        { $$ = mla_ast_mod_declaration($2, yylineno); }
    ;

namespace_block
    : NAMESPACE module_path LBRACE top_level_list RBRACE
        { $$ = qualify_namespace_block($2, $4); }
    ;

namespace_alias_def
    : NAMESPACE IDENTIFIER ASSIGN module_path SEMICOLON
        { $$ = create_namespace_alias($2, $4, yylineno); }
    ;

use_declaration
    : USE module_path COLONCOLON IDENTIFIER SEMICOLON
        { $$ = mla_ast_use_declaration($2, $4, yylineno); }
    | USE module_path AS IDENTIFIER SEMICOLON
        { $$ = mla_ast_use_module_alias_declaration($2, $4, yylineno); }
    | USE module_path COLONCOLON IDENTIFIER AS IDENTIFIER SEMICOLON
        { $$ = mla_ast_use_declaration_alias($2, $4, $6, yylineno); }
    | USE module_path COLONCOLON MULTIPLY SEMICOLON
        { $$ = mla_ast_use_all_declaration($2, yylineno); }
    ;

type_alias_def
    : USE TYPE_KW IDENTIFIER ASSIGN type SEMICOLON
        { auto* node = mla_ast_type_alias($3, NULL, $5); node->line = yylineno; node->col = yycolumn_token; $$ = node; }
    | USE TYPE_KW IDENTIFIER GENERIC_LT type_param_list GT ASSIGN type SEMICOLON
        { auto* node = mla_ast_type_alias($3, $5, $8); node->line = yylineno; node->col = yycolumn_token; $$ = node; }
    | ALIAS IDENTIFIER ASSIGN type SEMICOLON
        { $$ = create_plain_alias_or_namespace_alias($2, $4, yylineno, yycolumn_token); }
    | ALIAS IDENTIFIER GENERIC_LT type_param_list GT ASSIGN type SEMICOLON
        { auto* node = mla_ast_type_alias($2, $4, $7); node->line = yylineno; node->col = yycolumn_token; $$ = node; }
    ;

field_def
    : FIELD IDENTIFIER COLON type SEMICOLON
        {
            ASTNode* member = mla_ast_struct_member(1, $4, strdup("value"), NULL);
            ASTNode* memberList = mla_ast_struct_member_list(member);
            $$ = finalize_struct_def_ast(
                mla_ast_struct_def($2, NULL, memberList, 0, 1, 0), yylineno);
        }
    | PUB FIELD IDENTIFIER COLON type SEMICOLON
        {
            ASTNode* member = mla_ast_struct_member(1, $5, strdup("value"), NULL);
            ASTNode* memberList = mla_ast_struct_member_list(member);
            $$ = finalize_struct_def_ast(
                mla_ast_struct_def($3, NULL, memberList, 1, 1, 0), yylineno);
        }
    ;

struct_def
    : STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($2, NULL, $4, 0, 0, 0), yylineno); }
    | STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($2, $4, $6, 0, 0, 0), yylineno); }
    | PUB STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($3, NULL, $5, 1, 0, 0), yylineno); }
    | PUB STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($3, $5, $7, 1, 0, 0), yylineno); }
    | DERIVE_DEBUG STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($3, NULL, $5, 0, 1, 0), yylineno); }
    | DERIVE_DEBUG STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($3, $5, $7, 0, 1, 0), yylineno); }
    | DERIVE_DEBUG PUB STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, NULL, $6, 1, 1, 0), yylineno); }
    | DERIVE_DEBUG PUB STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, $6, $8, 1, 1, 0), yylineno); }
    | DERIVE_JSON STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($3, NULL, $5, 0, 0, 1), yylineno); }
    | DERIVE_JSON STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($3, $5, $7, 0, 0, 1), yylineno); }
    | DERIVE_JSON PUB STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, NULL, $6, 1, 0, 1), yylineno); }
    | DERIVE_JSON PUB STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, $6, $8, 1, 0, 1), yylineno); }
    | DERIVE_DEBUG DERIVE_JSON STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, NULL, $6, 0, 1, 1), yylineno); }
    | DERIVE_DEBUG DERIVE_JSON STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, $6, $8, 0, 1, 1), yylineno); }
    | DERIVE_DEBUG DERIVE_JSON PUB STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($5, NULL, $7, 1, 1, 1), yylineno); }
    | DERIVE_DEBUG DERIVE_JSON PUB STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($5, $7, $9, 1, 1, 1), yylineno); }
    | DERIVE_JSON DERIVE_DEBUG STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, NULL, $6, 0, 1, 1), yylineno); }
    | DERIVE_JSON DERIVE_DEBUG STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($4, $6, $8, 0, 1, 1), yylineno); }
    | DERIVE_JSON DERIVE_DEBUG PUB STRUCT IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($5, NULL, $7, 1, 1, 1), yylineno); }
    | DERIVE_JSON DERIVE_DEBUG PUB STRUCT IDENTIFIER COLON IDENTIFIER LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_struct_def($5, $7, $9, 1, 1, 1), yylineno); }
    /* Generic struct definitions */
    | STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($2, NULL, $4, $7, 0, 0, 0), yylineno); }
    | PUB STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($3, NULL, $5, $8, 1, 0, 0), yylineno); }
    | DERIVE_DEBUG STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($3, NULL, $5, $8, 0, 1, 0), yylineno); }
    | DERIVE_DEBUG PUB STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($4, NULL, $6, $9, 1, 1, 0), yylineno); }
    | DERIVE_JSON STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($3, NULL, $5, $8, 0, 0, 1), yylineno); }
    | DERIVE_JSON PUB STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($4, NULL, $6, $9, 1, 0, 1), yylineno); }
    | DERIVE_DEBUG DERIVE_JSON STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($4, NULL, $6, $9, 0, 1, 1), yylineno); }
    | DERIVE_DEBUG DERIVE_JSON PUB STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($5, NULL, $7, $10, 1, 1, 1), yylineno); }
    | DERIVE_JSON DERIVE_DEBUG STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($4, NULL, $6, $9, 0, 1, 1), yylineno); }
    | DERIVE_JSON DERIVE_DEBUG PUB STRUCT IDENTIFIER GENERIC_LT type_param_list GT LBRACE struct_member_list RBRACE SEMICOLON
        { $$ = finalize_struct_def_ast(mla_ast_generic_struct_def($5, NULL, $7, $10, 1, 1, 1), yylineno); }
    ;

enum_def
    : ENUM IDENTIFIER enum_base_type_opt LBRACE enum_variant_list RBRACE SEMICOLON
        { auto* node = mla_ast_enum_def($2, $5, 0, static_cast<int>($3)); node->line = yylineno; $$ = node; }
    | PUB ENUM IDENTIFIER enum_base_type_opt LBRACE enum_variant_list RBRACE SEMICOLON
        { auto* node = mla_ast_enum_def($3, $6, 1, static_cast<int>($4)); node->line = yylineno; $$ = node; }
    ;

enum_base_type_opt
    : /* empty */ { $$ = TypeNode::TYPE_I32; }
    | COLON enum_backing_type { $$ = $2; }
    ;

enum_backing_type
    : enum_int_type { $$ = $1; }
    | STR8 { $$ = TypeNode::TYPE_STR8; }
    ;

enum_int_type
    : I8  { $$ = TypeNode::TYPE_I8; }
    | I16 { $$ = TypeNode::TYPE_I16; }
    | I32 { $$ = TypeNode::TYPE_I32; }
    | I64 { $$ = TypeNode::TYPE_I64; }
    | U8  { $$ = TypeNode::TYPE_U8; }
    | U16 { $$ = TypeNode::TYPE_U16; }
    | U32 { $$ = TypeNode::TYPE_U32; }
    | U64 { $$ = TypeNode::TYPE_U64; }
    ;

enum_variant_list
    : enum_variant { $$ = mla_ast_enum_variant_list($1); }
    | enum_variant_list COMMA enum_variant { $$ = mla_ast_enum_variant_list_add($1, $3); }
    ;

enum_variant
    : IDENTIFIER { $$ = mla_ast_enum_variant($1, 0, 0); }
    | IDENTIFIER ASSIGN INT_LITERAL { $$ = mla_ast_enum_variant($1, 1, $3); }
    | IDENTIFIER ASSIGN MINUS INT_LITERAL { $$ = mla_ast_enum_variant($1, 1, -$4); }
    | IDENTIFIER ASSIGN STRING_LITERAL { $$ = mla_ast_enum_variant_string($1, $3); }
    | IDENTIFIER ASSIGN module_path COLONCOLON IDENTIFIER
        { $$ = mla_ast_enum_variant_ref($1, $3, $5); }
    ;

trait_def
    : TRAIT IDENTIFIER LBRACE trait_method_decl_list RBRACE
        {
            ASTNode* trait = mla_ast_trait_def($2, yylineno);
            auto* traitDef = static_cast<TraitDefNode*>(trait);
            auto* methodList = static_cast<TraitDefNode*>($4);
            if(methodList) {
                traitDef->methods = methodList->methods;
            }
            $$ = trait;
        }
    | TRAIT IDENTIFIER COLON trait_bound_chain LBRACE trait_method_decl_list RBRACE
        {
            ASTNode* trait = mla_ast_trait_def($2, yylineno);
            auto* traitDef = static_cast<TraitDefNode*>(trait);
            // Split the `+`-joined chain into individual super-trait names.
            const char* chain = $4 ? $4 : "";
            std::string buffer(chain);
            size_t start = 0;
            while(start < buffer.size()) {
                size_t plus = buffer.find('+', start);
                if(plus == std::string::npos) plus = buffer.size();
                std::string single = buffer.substr(start, plus - start);
                if(!single.empty())
                    traitDef->superTraits.push_back(single);
                start = plus + 1;
            }
            auto* methodList = static_cast<TraitDefNode*>($6);
            if(methodList) {
                traitDef->methods = methodList->methods;
            }
            $$ = trait;
        }
    ;

trait_method_decl_list
    : /* empty */ { $$ = mla_ast_trait_def(strdup(""), yylineno); }
    | trait_method_decl_list trait_method_decl
        {
            $$ = mla_ast_trait_add_method($1, $2);
        }
    ;

trait_method_decl
    : FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type SEMICOLON
        { $$ = mla_ast_struct_method($7, $2, $4, NULL, 0, 0); }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type SEMICOLON
        { $$ = mla_ast_struct_method($8, $3, $5, NULL, 1, 0); }
    | FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { $$ = mla_ast_struct_method($7, $2, $4, $9, 0, 0); }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { $$ = mla_ast_struct_method($8, $3, $5, $10, 1, 0); }
    ;

type_param_list
    : IDENTIFIER { $$ = create_type_param_list($1); }
    | IDENTIFIER COLON trait_bound_chain { $$ = create_bounded_type_param_list($1, $3); }
    | IDENTIFIER ELLIPSIS
        {
            auto* params = static_cast<TypeParamListNode*>(create_type_param_list($1));
            params->packParam = $1;
            $$ = params;
        }
    | type_param_list COMMA IDENTIFIER { $$ = add_type_param($1, $3); }
    | type_param_list COMMA IDENTIFIER COLON trait_bound_chain
        { $$ = add_bounded_type_param($1, $3, $5); }
    | type_param_list COMMA IDENTIFIER ELLIPSIS
        {
            auto* params = static_cast<TypeParamListNode*>(add_type_param($1, $3));
            params->packParam = $3;
            $$ = params;
        }
    ;

trait_bound_chain
    : module_path { $$ = $1; }
    | trait_bound_chain PLUS module_path
        { $$ = trait_bound_concat($1, $3); }
    ;

impl_block
    : IMPL IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($2, NULL, NULL);
            // Copy methods from temp list
            $$ = impl;
            // Methods are added via impl_method_list
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($4);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            bind_impl_self_types(implBlock);
        }
    | FIXTURE_ATTR IMPL IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($3, NULL, NULL);
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($5);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            implBlock->isFixture = true;
            bind_impl_self_types(implBlock);
            $$ = impl;
        }
    | IMPL IDENTIFIER FOR IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($4, NULL, $2);
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($6);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            bind_impl_self_types(implBlock);
            $$ = impl;
        }
    | IMPL LT type_param_list GT IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($5, $3, NULL);
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($7);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            bind_impl_self_types(implBlock);
            $$ = impl;
        }
    | IMPL GENERIC_LT type_param_list GT IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($5, $3, NULL);
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($7);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            bind_impl_self_types(implBlock);
            $$ = impl;
        }
    | IMPL LT type_param_list GT IDENTIFIER FOR IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($7, $3, $5);
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($9);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            bind_impl_self_types(implBlock);
            $$ = impl;
        }
    | IMPL GENERIC_LT type_param_list GT IDENTIFIER FOR IDENTIFIER LBRACE impl_method_list RBRACE
        {
            ASTNode* impl = mla_ast_impl_block($7, $3, $5);
            auto* implBlock = static_cast<ImplBlockNode*>(impl);
            auto* methodList = static_cast<ImplBlockNode*>($9);
            if(methodList) {
                implBlock->methods = methodList->methods;
            }
            bind_impl_self_types(implBlock);
            $$ = impl;
        }
    ;

impl_method_list
    : /* empty */ { $$ = mla_ast_impl_block(strdup(""), NULL, NULL); }
    | impl_method_list struct_method
        {
            mark_start($2, @2.first_line, @2.first_column);
            $$ = mla_ast_impl_add_method($1, $2);
        }
    ;
    ;

struct_member_list
    : struct_member { $$ = mla_ast_struct_member_list($1); }
    | struct_member_list struct_member { $$ = mla_ast_struct_member_list_add($1, $2); }
    | struct_method { $$ = mla_ast_struct_member_list($1); }
    | struct_member_list struct_method { $$ = mla_ast_struct_member_add_method($1, $2); }
    ;

struct_member
    : LET IDENTIFIER COLON type ASSIGN expression SEMICOLON
        { $$ = mla_ast_struct_member(0, $4, $2, $6); }
    | LET IDENTIFIER COLON type LBRACE expression RBRACE SEMICOLON
        { $$ = mla_ast_struct_member(0, $4, $2, $6); }
    | LET IDENTIFIER COLON IDENTIFIER LBRACE struct_field_init_list RBRACE SEMICOLON
        {
            ASTNode* lit = mla_ast_struct_literal($4, NULL, $6, yylineno);
            ASTNode* typeRef = mla_ast_struct_type_ref($4);
            $$ = mla_ast_struct_member(0, typeRef, $2, lit);
        }
    | LET IDENTIFIER COLON type SEMICOLON
        {
            parseHadError = true;
            const std::string typeStr = $4->toString();
            const bool isStructType =
                dynamic_cast<StructTypeRefNode*>($4) != nullptr ||
                dynamic_cast<GenericStructTypeRefNode*>($4) != nullptr;
            const std::string suggestion = isStructType
                ? ("'let " + std::string($2) + ": " + typeStr + "{...};'")
                : ("'let " + std::string($2) + ": " + typeStr +
                   " = 0;' or 'let " + std::string($2) + ": " + typeStr +
                   "{0};'");
            const std::string msg =
                "'let' struct field '" + std::string($2) +
                "' must be initialized (use 'var' for a default-initialized "
                "mutable field, or provide an initializer like " +
                suggestion + ")";
            fprintf(stderr, "%s:%d:%d: error: %s\n",
                    g_sourceFile, yylineno,
                    yycolumn_token > 0 ? yycolumn_token : 1,
                    mlang::diag::format_message_with_code("MLANG-E1008", msg).c_str());
            $$ = mla_ast_struct_member(0, $4, $2, NULL);
        }
    | VAR IDENTIFIER COLON type SEMICOLON
        { $$ = mla_ast_struct_member(1, $4, $2, NULL); }
    | VAR IDENTIFIER COLON type LBRACE expression RBRACE SEMICOLON
        { $$ = mla_ast_struct_member(1, $4, $2, $6); }
    | VAR IDENTIFIER COLON IDENTIFIER LBRACE struct_field_init_list RBRACE SEMICOLON
        {
            ASTNode* lit = mla_ast_struct_literal($4, NULL, $6, yylineno);
            ASTNode* typeRef = mla_ast_struct_type_ref($4);
            $$ = mla_ast_struct_member(1, typeRef, $2, lit);
        }
    | VAR IDENTIFIER COLON type ASSIGN expression SEMICOLON
        {
            parseHadError = true;
            const std::string msg =
                "'var' struct field '" + std::string($2) +
                "' cannot use '=' for declaration-site defaults; write '" +
                std::string($2) + ": " + $4->toString() +
                "{EXPR};' instead (brace-init reads as 'construct in place')";
            fprintf(stderr, "%s:%d:%d: error: %s\n",
                    g_sourceFile, yylineno,
                    yycolumn_token > 0 ? yycolumn_token : 1,
                    mlang::diag::format_message_with_code("MLANG-E1009", msg).c_str());
            $$ = mla_ast_struct_member(1, $4, $2, $6);
        }
    | PROPERTY_ATTR property_options_opt VAR IDENTIFIER COLON type SEMICOLON
        { $$ = mla_ast_struct_member_with_property(1, $6, $4, NULL, 1, 0, validate_property_flags($2)); }
    | PROPERTY_ATTR property_options_opt LET IDENTIFIER COLON type ASSIGN expression SEMICOLON
        { $$ = mla_ast_struct_member_with_property(0, $6, $4, $8, 1, 1, validate_property_flags($2)); }
    | enum_def
        { $$ = $1; }
    ;

property_options_opt
    : /* empty */ { $$ = PROPERTY_FLAG_NONE; }
    | LPAREN property_option_list RPAREN { $$ = validate_property_flags($2); }
    ;

property_option_list
    : property_option { $$ = $1; }
    | property_option_list COMMA property_option { $$ = $1 | $3; }
    ;

property_option
    : IDENTIFIER
        {
            if(strcmp($1, "atomic") == 0)
                $$ = PROPERTY_FLAG_ATOMIC;
            else if(strcmp($1, "mutex") == 0)
                $$ = PROPERTY_FLAG_MUTEX;
            else if(strcmp($1, "recursive") == 0)
                $$ = PROPERTY_FLAG_RECURSIVE;
            else if(strcmp($1, "hidden") == 0)
                $$ = PROPERTY_FLAG_HIDDEN;
            else if(strcmp($1, "protected") == 0)
                $$ = PROPERTY_FLAG_PROTECTED;
            else
            {
                parseHadError = true;
                yyerror("unknown @property option");
                $$ = PROPERTY_FLAG_NONE;
            }
        }
    ;

struct_method
    : FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { $$ = mla_ast_struct_method($7, $2, $4, $9, 0, 0); }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { $$ = mla_ast_struct_method($8, $3, $5, $10, 1, 0); }
    | TEST_ATTR FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        {
            ASTNode* m = mla_ast_struct_method($8, $3, $5, $10, 0, 0);
            static_cast<StructMethodNode*>(m)->isTest = true;
            $$ = m;
        }
    | TEST_ATTR PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        {
            ASTNode* m = mla_ast_struct_method($9, $4, $6, $11, 1, 0);
            static_cast<StructMethodNode*>(m)->isTest = true;
            $$ = m;
        }
    ;

compile_time_specifier
    : CEXPR { $$ = 1; }
    | CEVAL { $$ = 2; }
    ;

function_def
    : GENERIC LT type_param_list GT optional_constraint function_def
        {
            auto* fn = static_cast<FunctionDefNode*>($6);
            fn->requiresClause = static_cast<ExpressionNode*>($5);
            auto* params = static_cast<TypeParamListNode*>($3);
            fn->typeParams = params->params;
            fn->typeParamTraitBounds = params->traitBounds;
            fn->typePackParam = params->packParam;
            $$ = fn;
        }
    | FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { auto* node = mla_ast_function_def($7, $2, $4, $9, 0, 0); node->line = @1.first_line; node->col = @1.first_column; $$ = node; }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { auto* node = mla_ast_function_def($8, $3, $5, $10, 1, 0); node->line = @2.first_line; node->col = @2.first_column; $$ = node; }
    | FUNCTION IDENTIFIER LPAREN parameter_list RPAREN compile_time_specifier ARROW type LBRACE statement_list RBRACE
        {
            auto* node = mla_ast_function_def($8, $2, $4, $10, 0, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $6 == 2;
            $$ = node;
        }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN compile_time_specifier ARROW type LBRACE statement_list RBRACE
        {
            auto* node = mla_ast_function_def($9, $3, $5, $11, 1, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $7 == 2;
            $$ = node;
        }
    | compile_time_specifier FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        {
            auto* node = mla_ast_function_def($8, $3, $5, $10, 0, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $1 == 2;
            $$ = node;
        }
    | PUB compile_time_specifier FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        {
            auto* node = mla_ast_function_def($9, $4, $6, $11, 1, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $2 == 2;
            $$ = node;
        }
    | FUNCTION IDENTIFIER LPAREN parameter_list RPAREN LBRACE statement_list RBRACE
        {
            TypeNode* inferred = nullptr;
            if(strcmp($2, "main") == 0)
                inferred = static_cast<TypeNode*>(mla_ast_type_node(TypeNode::TYPE_I32));
            auto* node = mla_ast_function_def(inferred, $2, $4, $7, 0, 0);
            node->line = @1.first_line;
            node->col = @1.first_column;
            $$ = node;
        }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN LBRACE statement_list RBRACE
        {
            TypeNode* inferred = nullptr;
            if(strcmp($3, "main") == 0)
                inferred = static_cast<TypeNode*>(mla_ast_type_node(TypeNode::TYPE_I32));
            auto* node = mla_ast_function_def(inferred, $3, $5, $8, 1, 0);
            node->line = @2.first_line;
            node->col = @2.first_column;
            $$ = node;
        }
    | FUNCTION IDENTIFIER LPAREN parameter_list RPAREN compile_time_specifier LBRACE statement_list RBRACE
        {
            TypeNode* inferred = nullptr;
            if(strcmp($2, "main") == 0)
                inferred = static_cast<TypeNode*>(mla_ast_type_node(TypeNode::TYPE_I32));
            auto* node = mla_ast_function_def(inferred, $2, $4, $8, 0, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $6 == 2;
            $$ = node;
        }
    | PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN compile_time_specifier LBRACE statement_list RBRACE
        {
            TypeNode* inferred = nullptr;
            if(strcmp($3, "main") == 0)
                inferred = static_cast<TypeNode*>(mla_ast_type_node(TypeNode::TYPE_I32));
            auto* node = mla_ast_function_def(inferred, $3, $5, $9, 1, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $7 == 2;
            $$ = node;
        }
    | compile_time_specifier FUNCTION IDENTIFIER LPAREN parameter_list RPAREN LBRACE statement_list RBRACE
        {
            TypeNode* inferred = nullptr;
            if(strcmp($3, "main") == 0)
                inferred = static_cast<TypeNode*>(mla_ast_type_node(TypeNode::TYPE_I32));
            auto* node = mla_ast_function_def(inferred, $3, $5, $8, 0, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $1 == 2;
            $$ = node;
        }
    | PUB compile_time_specifier FUNCTION IDENTIFIER LPAREN parameter_list RPAREN LBRACE statement_list RBRACE
        {
            TypeNode* inferred = nullptr;
            if(strcmp($4, "main") == 0)
                inferred = static_cast<TypeNode*>(mla_ast_type_node(TypeNode::TYPE_I32));
            auto* node = mla_ast_function_def(inferred, $4, $6, $9, 1, 0);
            node->line = yylineno;
            static_cast<FunctionDefNode*>(node)->isCexpr = true;
            static_cast<FunctionDefNode*>(node)->isCeval = $2 == 2;
            $$ = node;
        }
    | EXTERN FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type SEMICOLON
        { auto* node = mla_ast_function_def($8, $3, $5, NULL, 0, 1); node->line = yylineno; $$ = node; }
    | EXTERN PUB FUNCTION IDENTIFIER LPAREN parameter_list RPAREN ARROW type SEMICOLON
        { auto* node = mla_ast_function_def($9, $4, $6, NULL, 1, 1); node->line = yylineno; $$ = node; }
    ;

builtin_type_name
    : VOID { $$ = strdup("void"); }
    | BOOL { $$ = strdup("bool"); }
    | BIT { $$ = strdup("bit"); }
    | FLOAT { $$ = strdup("f32"); }
    | DOUBLE { $$ = strdup("f64"); }
    | STR8 { $$ = strdup("str8"); }
    | STR16 { $$ = strdup("str16"); }
    | I8 { $$ = strdup("i8"); }
    | I16 { $$ = strdup("i16"); }
    | I32 { $$ = strdup("i32"); }
    | I64 { $$ = strdup("i64"); }
    | U8 { $$ = strdup("u8"); }
    | U16 { $$ = strdup("u16"); }
    | U32 { $$ = strdup("u32"); }
    | U64 { $$ = strdup("u64"); }
    ;

concept_def
    : CONCEPT IDENTIFIER GENERIC_LT type_param_list GT ASSIGN expression SEMICOLON
        {
            auto* params = static_cast<TypeParamListNode*>($4);
            auto* node = new ConceptDefNode($2, params->params, static_cast<ExpressionNode*>($7));
            node->line = @1.first_line; node->col = @1.first_column;
            if(!params->packParam.empty() || !params->traitBounds.empty())
                yyerror("concept parameters must be plain type parameters");
            $$ = node;
        }
    | PUB concept_def { static_cast<ConceptDefNode*>($2)->isPublic = true; $$ = $2; }
    ;

optional_constraint
    : /* empty */ { $$ = nullptr; }
    | WHERE expression { $$ = $2; }
    ;

requires_expression
    : REQ LPAREN requirement_parameters RPAREN requirement_body
        {
            auto* node = static_cast<RequiresExpressionNode*>($5);
            node->parameters = static_cast<ParameterListNode*>($3);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | REQ requirement_body { $$ = $2; $$->line = @1.first_line; $$->col = @1.first_column; }
    ;

requirement_parameters
    : /* empty */ { $$ = new ParameterListNode(); }
    | requirement_parameter_list { $$ = $1; }
    ;

requirement_parameter_list
    : requirement_parameter { auto* list = new ParameterListNode(); list->parameters.push_back(static_cast<ParameterNode*>($1)); $$ = list; }
    | requirement_parameter_list COMMA requirement_parameter
        { static_cast<ParameterListNode*>($1)->parameters.push_back(static_cast<ParameterNode*>($3)); $$ = $1; }
    ;

requirement_parameter
    : IDENTIFIER COLON type { $$ = new ParameterNode(static_cast<TypeNode*>($3), $1); }
    | type IDENTIFIER { $$ = new ParameterNode(static_cast<TypeNode*>($1), $2); }
    ;

requirement_body
    : LBRACE requirement_list RBRACE { $$ = $2; }
    ;

requirement_list
    : requirement { auto* node = new RequiresExpressionNode(); node->requirements.push_back(static_cast<RequirementNode*>($1)); $$ = node; }
    | requirement_list requirement { static_cast<RequiresExpressionNode*>($1)->requirements.push_back(static_cast<RequirementNode*>($2)); $$ = $1; }
    ;

requirement
    : expression SEMICOLON
        { auto* node = new RequirementNode(RequirementNode::Simple); node->expression = static_cast<ExpressionNode*>($1); node->line = @1.first_line; $$ = node; }
    | TYPENAME type SEMICOLON
        { auto* node = new RequirementNode(RequirementNode::Type); node->requiredType = static_cast<TypeNode*>($2); node->line = @1.first_line; $$ = node; }
    | TYPE_KW type SEMICOLON
        { auto* node = new RequirementNode(RequirementNode::Type); node->requiredType = static_cast<TypeNode*>($2); node->line = @1.first_line; $$ = node; }
    | WHERE expression SEMICOLON
        { auto* node = new RequirementNode(RequirementNode::Nested); node->expression = static_cast<ExpressionNode*>($2); node->line = @1.first_line; $$ = node; }
    | compound_requirement SEMICOLON { $$ = $1; }
    ;

compound_requirement
    : LBRACE expression RBRACE
        { auto* node = new RequirementNode(RequirementNode::Compound); node->expression = static_cast<ExpressionNode*>($2); node->line = @1.first_line; $$ = node; }
    | compound_requirement NOEXCEPT { static_cast<RequirementNode*>($1)->noThrow = true; $$ = $1; }
    | compound_requirement ARROW module_path
        { static_cast<RequirementNode*>($1)->resultConcept = $3; $$ = $1; }
    | compound_requirement ARROW module_path GENERIC_LT type_list GT
        { auto* node = static_cast<RequirementNode*>($1); node->resultConcept = $3; node->resultArguments = static_cast<TypeListNode*>($5)->types; $$ = node; }
    ;

literal_function_def
    : FUNCTION LITERAL_OPERATOR_NAME LPAREN parameter_list RPAREN ARROW type LBRACE statement_list RBRACE
        { $$ = make_literal_operator($2, $4, $7, $9, @1.first_line, @1.first_column); }
    | PUB literal_function_def
        { static_cast<FunctionDefNode*>($2)->isPublic = true; $$ = $2; }
    | compile_time_specifier literal_function_def
        { auto* fn = static_cast<FunctionDefNode*>($2); fn->isCexpr = true; fn->isCeval = $1 == 2; $$ = $2; }
    ;

test_function_def
    : TEST_ATTR function_def
        { static_cast<FunctionDefNode*>($2)->isTest = true; $$ = $2; }
    ;

arch_attr
    : X86_64_ATTR { $$ = 1; }
    | AARCH64_ATTR { $$ = 2; }
    ;

arch_attr_list
    : arch_attr { $$ = $1; }
    | arch_attr_list arch_attr { $$ = $1 | $2; }
    ;

arch_gated_function_def
    : arch_attr_list function_def
        { $$ = parser_arch_attr_matches($1) ? $2 : NULL; }
    ;

arch_gated_test_function_def
    : arch_attr_list TEST_ATTR function_def
        {
            if(parser_arch_attr_matches($1) && $3)
            {
                static_cast<FunctionDefNode*>($3)->isTest = true;
                $$ = $3;
            }
            else
            {
                $$ = NULL;
            }
        }
    ;

arch_gated_inline_function_def
    : arch_attr_list INLINE_ATTR function_def
        {
            if(parser_arch_attr_matches($1) && $3)
            {
                static_cast<FunctionDefNode*>($3)->isInline = true;
                $$ = $3;
            }
            else
            {
                $$ = NULL;
            }
        }
    | arch_attr_list INLINE_ALWAYS_ATTR function_def
        {
            if(parser_arch_attr_matches($1) && $3)
            {
                static_cast<FunctionDefNode*>($3)->isInlineAlways = true;
                $$ = $3;
            }
            else
            {
                $$ = NULL;
            }
        }
    | arch_attr_list INLINE_NEVER_ATTR function_def
        {
            if(parser_arch_attr_matches($1) && $3)
            {
                static_cast<FunctionDefNode*>($3)->isInlineNever = true;
                $$ = $3;
            }
            else
            {
                $$ = NULL;
            }
        }
    ;

inline_function_def
    : INLINE_ATTR function_def
        { static_cast<FunctionDefNode*>($2)->isInline = true; $$ = $2; }
    | INLINE_ALWAYS_ATTR function_def
        { static_cast<FunctionDefNode*>($2)->isInlineAlways = true; $$ = $2; }
    | INLINE_NEVER_ATTR function_def
        { static_cast<FunctionDefNode*>($2)->isInlineNever = true; $$ = $2; }
    ;

parameter_list
    : /* empty */ { $$ = mla_ast_empty_parameter_list(); }
    | parameters
    | parameters COMMA ELLIPSIS { $$ = set_parameter_list_vararg($1); }
    | parameters COMMA_ELLIPSIS { $$ = set_parameter_list_vararg($1); }
    | ELLIPSIS { $$ = set_parameter_list_vararg(mla_ast_empty_parameter_list()); }
    ;

parameters
    : parameter { $$ = mla_ast_parameter_list($1); }
    | parameters COMMA parameter { $$ = add_parameter($1, $3); }
    ;

parameter
    : IDENTIFIER COLON type { $$ = mla_ast_parameter($3, $1); $$->line = @1.first_line; $$->col = @1.first_column; }
    | IDENTIFIER COLON type ELLIPSIS
        {
            auto* param = static_cast<ParameterNode*>(mla_ast_parameter($3, $1));
            param->isPack = true;
            $$ = param;
        }
    | AMP IDENTIFIER
        {
            auto* param = static_cast<ParameterNode*>(mla_ast_parameter(
                mla_ast_struct_type_ref(strdup("Self")), $2));
            param->isSharedSelf = true;
            $$ = param;
        }
    ;

closure_parameters
    : closure_parameter { $$ = mla_ast_parameter_list($1); }
    | closure_parameters COMMA closure_parameter
        { $$ = add_parameter($1, $3); }
    ;

closure_parameter
    : IDENTIFIER
        {
            $$ = mla_ast_parameter(NULL, $1);
            $$->line = @1.first_line;
            $$->col = @1.first_column;
        }
    | IDENTIFIER COLON type
        {
            $$ = mla_ast_parameter($3, $1);
            $$->line = @1.first_line;
            $$->col = @1.first_column;
        }
    ;

type
    : builtin_type_name { $$ = type_node_from_simple_name($1); }
    | FIXEDARRAY GENERIC_LT type COMMA INT_LITERAL GT
        { auto* shape = static_cast<ArrayTypeNode*>(make_array_type($3, $5, yylineno, yycolumn_token));
          $$ = new FixedArrayTypeNode(shape->elementType, shape->capacity); }
    | ARRAY GENERIC_LT type COMMA INT_LITERAL GT
        { $$ = make_array_type($3, $5, yylineno, yycolumn_token); }
    | MULTIARRAY GENERIC_LT type COMMA multiarray_dimensions GT
        { $$ = make_multiarray_type($3, $5, yylineno, yycolumn_token, false); }
    | MUTMULTIARRAY GENERIC_LT type COMMA multiarray_dimensions GT
        { $$ = make_multiarray_type($3, $5, yylineno, yycolumn_token, true); }
    | LIST   { $$ = mla_ast_list_type(); }
    | LIST GENERIC_LT type GT { $$ = mla_ast_generic_list_type($3); }
    | MAP GENERIC_LT type COMMA type GT { $$ = mla_ast_map_type($3, $5); }
    | tuple_type
    | FUNCTION LPAREN function_type_parameters RPAREN ARROW type
        { $$ = new FunctionTypeNode(static_cast<TypeListNode*>($3),
                                    static_cast<TypeNode*>($6)); }
    | PTR GENERIC_LT type GT { $$ = mla_ast_pointer_type($3); }
    | AMP type               { $$ = mla_ast_reference_type($2, 0); }
    | AMP_MUT type           { $$ = mla_ast_reference_type($2, 1); }
    | DYN module_path        { $$ = create_trait_object_type($2); }
    | LBRACKET type SEMICOLON expression RBRACKET
        { $$ = mla_ast_generic_list_type($2); /* [T; N] is list<T>, N ignored */ }
    | STRUCT IDENTIFIER LBRACE struct_member_list RBRACE
        { $$ = create_inline_struct_type($2, $4, yylineno); }
    | module_path { $$ = make_type_from_module_path($1); }
    | module_path GENERIC_LT type_list GT
        {
            auto* list = static_cast<TypeListNode*>($3);
            // Vec<T> / Span<T> / span<T> are built-in aliases for list<T>;
            // for other arities fall back to a normal generic struct type.
            if((strcmp($1, "Vec") == 0 || strcmp($1, "Span") == 0 ||
                strcmp($1, "span") == 0) &&
               list && list->types.size() == 1)
                $$ = mla_ast_generic_list_type(list->types[0]);
            else
                $$ = mla_ast_generic_struct_type_ref($1, $3);
        }
    ;

function_type_parameters
    : { $$ = new TypeListNode(); }
    | type_list { $$ = $1; }
    ;

multiarray_dimensions
    : INT_LITERAL { $$ = make_multiarray_dimensions($1); }
    | multiarray_dimensions COMMA INT_LITERAL
        { $$ = add_multiarray_dimension($1, $3); }
    ;

tuple_type
    : TUPLE GENERIC_LT type_list GT { $$ = mla_ast_tuple_type($3); }
    ;

type_list
    : type { $$ = mla_ast_type_list($1); }
    | type_list COMMA type { $$ = add_type_to_list($1, $3); }
    ;

statement_list
    : statement { mark_start($1, @1.first_line, @1.first_column); $$ = mla_ast_statement_list_create($1); }
    | statement_list statement { mark_start($2, @2.first_line, @2.first_column); $$ = mla_ast_statement_list_add($1, $2); }
    ;

statement
    : ALIGN_ATTR statement
        {
            if($1 == 0 || ($1 & ($1 - 1))) yyerror("storage alignment must be a nonzero power of two, at most 2^29");
            if(auto* var = dynamic_cast<VarDeclNode*>($2)) var->storageAlignment = $1;
            else if(dynamic_cast<CexprDeclNode*>($2)) yyerror("align requires runtime storage");
            else if(auto* let = dynamic_cast<LetDeclNode*>($2)) let->storageAlignment = $1;
            else yyerror("align requires a storage declaration");
            $$ = $2;
        }
    | let_statement
    | cexpr_declaration
    | var_statement
    | type_alias_def
    | namespace_alias_def
    | static_var_statement
    | assignment_statement
    | expression_statement
    | return_statement { $$ = $1; $$->line = @1.first_line; $$->col = @1.first_column; }
    | if_statement
    | cexpr_if_statement
    | for_statement
    | while_statement
    | block_statement
    | struct_init
    | print_statement
    | assert_eq_statement
    | assert_statement
    | static_assert_statement
    | break_statement
    | continue_statement
    | throw_statement
    | try_catch_statement
    | switch_statement
    | nested_function_statement
    ;

colon_statement
    : let_statement
    | cexpr_declaration
    | var_statement
    | type_alias_def
    | namespace_alias_def
    | static_var_statement
    | assignment_statement
    | expression_statement
    | return_statement { $$ = $1; $$->line = @1.first_line; $$->col = @1.first_column; }
    | struct_init
    | print_statement
    | assert_eq_statement
    | assert_statement
    | static_assert_statement
    | break_statement
    | continue_statement
    ;

nested_function_statement
    : function_def
        {
            g_hoistedNestedFunctions.push_back($1);
            $$ = make_nested_fn_noop_statement();
        }
    | inline_function_def
        {
            g_hoistedNestedFunctions.push_back($1);
            $$ = make_nested_fn_noop_statement();
        }
    ;

let_statement
    : optional_branch_prediction LET IDENTIFIER COLON type ASSIGN expression SEMICOLON
        { $$ = apply_declaration_branch_prediction(create_let_declaration($5, $3, $7), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction LET IDENTIFIER COLON type ASSIGN brace_array_initializer SEMICOLON
        {
            report_brace_list_initializer_suggestion(
                static_cast<TypeNode*>($5), yylineno, yycolumn_token);
            $$ = create_let_declaration($5, $3, $7);
            $$ = apply_declaration_branch_prediction($$, $1);
            $$->line = @2.first_line; $$->col = @2.first_column;
        }
    | optional_branch_prediction LET IDENTIFIER ASSIGN expression SEMICOLON
        { $$ = apply_declaration_branch_prediction(create_let_declaration(NULL, $3, $5), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction LET IDENTIFIER COLON type LBRACE expression RBRACE SEMICOLON
        { $$ = apply_declaration_branch_prediction(create_let_declaration($5, $3, $7), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction LET IDENTIFIER COLON IDENTIFIER LBRACE struct_field_init_list RBRACE SEMICOLON
        {
            ASTNode* lit = mla_ast_struct_literal($5, NULL, $7, yylineno);
            ASTNode* typeRef = mla_ast_struct_type_ref($5);
            $$ = create_let_declaration(typeRef, $3, lit);
            $$ = apply_declaration_branch_prediction($$, $1);
            $$->line = @2.first_line; $$->col = @2.first_column;
        }
    ;

cexpr_declaration
    : CEXPR IDENTIFIER COLON type ASSIGN expression SEMICOLON
        { auto* node = create_cexpr_declaration($4, $2, $6); node->line = yylineno; $$ = node; }
    ;

var_statement
    : CINIT var_statement
        { auto* n = static_cast<VarDeclNode*>($2); n->isCinit = true; n->line = @1.first_line; n->col = @1.first_column; $$ = n; }
    | optional_branch_prediction VAR IDENTIFIER COLON type ASSIGN expression SEMICOLON
        { $$ = apply_declaration_branch_prediction(mla_ast_var_declaration($5, $3, $7), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction VAR IDENTIFIER COLON type ASSIGN brace_array_initializer SEMICOLON
        {
            report_brace_list_initializer_suggestion(
                static_cast<TypeNode*>($5), yylineno, yycolumn_token);
            $$ = mla_ast_var_declaration($5, $3, $7);
            $$ = apply_declaration_branch_prediction($$, $1);
            $$->line = @2.first_line; $$->col = @2.first_column;
        }
    | optional_branch_prediction VAR IDENTIFIER ASSIGN expression SEMICOLON
        { $$ = apply_declaration_branch_prediction(mla_ast_var_declaration(NULL, $3, $5), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction VAR IDENTIFIER COLON type SEMICOLON
        { $$ = apply_declaration_branch_prediction(mla_ast_var_declaration($5, $3, NULL), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction VAR IDENTIFIER COLON type LBRACE RBRACE SEMICOLON
        {
            $$ = mla_ast_var_declaration($5, $3, NULL);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
            {
                n->isExplicitZeroInit = true;
            }
            $$ = apply_declaration_branch_prediction($$, $1);
            $$->line = @2.first_line; $$->col = @2.first_column;
        }
    | optional_branch_prediction VAR IDENTIFIER COLON type LBRACE expression RBRACE SEMICOLON
        { $$ = apply_declaration_branch_prediction(mla_ast_var_declaration($5, $3, $7), $1); $$->line = @2.first_line; $$->col = @2.first_column; }
    | optional_branch_prediction VAR IDENTIFIER COLON IDENTIFIER LBRACE struct_field_init_list RBRACE SEMICOLON
        {
            ASTNode* lit = mla_ast_struct_literal($5, NULL, $7, yylineno);
            ASTNode* typeRef = mla_ast_struct_type_ref($5);
            $$ = mla_ast_var_declaration(typeRef, $3, lit);
            $$ = apply_declaration_branch_prediction($$, $1);
            $$->line = @2.first_line; $$->col = @2.first_column;
        }
    ;

optional_branch_prediction
    :
        {
            $$ = mlaDeclarationBranchPrediction;
            mlaDeclarationBranchPrediction = 0;
        }
    ;

global_var_statement
    : CINIT global_var_statement
        { auto* n = static_cast<VarDeclNode*>($2); n->isCinit = true; n->line = @1.first_line; n->col = @1.first_column; $$ = n; }
    | VAR IDENTIFIER COLON type ASSIGN expression SEMICOLON
        {
            $$ = mla_ast_var_declaration($4, $2, $6);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isGlobalStorage = true;
        }
    | VAR IDENTIFIER COLON type ASSIGN brace_array_initializer SEMICOLON
        {
            report_brace_list_initializer_suggestion(
                static_cast<TypeNode*>($4), yylineno, yycolumn_token);
            $$ = mla_ast_var_declaration($4, $2, $6);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isGlobalStorage = true;
        }
    | VAR IDENTIFIER ASSIGN expression SEMICOLON
        {
            $$ = mla_ast_var_declaration(NULL, $2, $4);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isGlobalStorage = true;
        }
    | VAR IDENTIFIER COLON type SEMICOLON
        {
            $$ = mla_ast_var_declaration($4, $2, NULL);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isGlobalStorage = true;
        }
    | VAR IDENTIFIER COLON type LBRACE RBRACE SEMICOLON
        {
            $$ = mla_ast_var_declaration($4, $2, NULL);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
            {
                n->isGlobalStorage = true;
                n->isExplicitZeroInit = true;
            }
        }
    ;

static_var_statement
    : CINIT static_var_statement
        { auto* n = static_cast<VarDeclNode*>($2); n->isCinit = true; n->line = @1.first_line; n->col = @1.first_column; $$ = n; }
    | STATIC CINIT var_statement
        { auto* n = static_cast<VarDeclNode*>($3); n->isCinit = true; n->isStaticStorage = true; n->line = @1.first_line; n->col = @1.first_column; $$ = n; }
    | STATIC VAR IDENTIFIER COLON type ASSIGN expression SEMICOLON
        {
            $$ = mla_ast_var_declaration($5, $3, $7);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isStaticStorage = true;
        }
    | STATIC VAR IDENTIFIER COLON type ASSIGN brace_array_initializer SEMICOLON
        {
            report_brace_list_initializer_suggestion(
                static_cast<TypeNode*>($5), yylineno, yycolumn_token);
            $$ = mla_ast_var_declaration($5, $3, $7);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isStaticStorage = true;
        }
    | STATIC VAR IDENTIFIER ASSIGN expression SEMICOLON
        {
            $$ = mla_ast_var_declaration(NULL, $3, $5);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isStaticStorage = true;
        }
    | STATIC VAR IDENTIFIER COLON type SEMICOLON
        {
            $$ = mla_ast_var_declaration($5, $3, NULL);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
                n->isStaticStorage = true;
        }
    | STATIC VAR IDENTIFIER COLON type LBRACE RBRACE SEMICOLON
        {
            $$ = mla_ast_var_declaration($5, $3, NULL);
            if(auto* n = dynamic_cast<VarDeclNode*>($$))
            {
                n->isStaticStorage = true;
                n->isExplicitZeroInit = true;
            }
        }
    ;

assignment_statement
    : postfix_expression ASSIGN expression SEMICOLON
        {
            if(auto* id = dynamic_cast<IdentifierNode*>($1))
                $$ = mla_ast_assignment(const_cast<char*>(id->name.c_str()), $3, yylineno);
            else
                $$ = mla_ast_chained_field_assignment($1, $3, yylineno);
        }
    | condition_postfix ASSIGN expression SEMICOLON
        {
            if(auto* id = dynamic_cast<IdentifierNode*>($1))
                $$ = mla_ast_assignment(const_cast<char*>(id->name.c_str()), $3, yylineno);
            else
                $$ = mla_ast_chained_field_assignment($1, $3, yylineno);
        }
    | postfix_expression PLUS_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, PLUS, $3, yylineno); }
    | condition_postfix PLUS_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, PLUS, $3, yylineno); }
    | postfix_expression MINUS_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, MINUS, $3, yylineno); }
    | condition_postfix MINUS_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, MINUS, $3, yylineno); }
    | postfix_expression MULTIPLY_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, MULTIPLY, $3, yylineno); }
    | condition_postfix MULTIPLY_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, MULTIPLY, $3, yylineno); }
    | postfix_expression DIVIDE_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, DIVIDE, $3, yylineno); }
    | condition_postfix DIVIDE_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, DIVIDE, $3, yylineno); }
    | postfix_expression MODULO_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, MODULO, $3, yylineno); }
    | condition_postfix MODULO_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, MODULO, $3, yylineno); }
    | postfix_expression AMP_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, AMP, $3, yylineno); }
    | condition_postfix AMP_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, AMP, $3, yylineno); }
    | postfix_expression PIPE_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, PIPE, $3, yylineno); }
    | condition_postfix PIPE_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, PIPE, $3, yylineno); }
    | postfix_expression CARET_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, CARET, $3, yylineno); }
    | condition_postfix CARET_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, CARET, $3, yylineno); }
    | postfix_expression SHL_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, SHL, $3, yylineno); }
    | condition_postfix SHL_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, SHL, $3, yylineno); }
    | postfix_expression SHR_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, SHR, $3, yylineno); }
    | condition_postfix SHR_ASSIGN expression SEMICOLON
        { $$ = make_compound_assign($1, SHR, $3, yylineno); }
    | DEREF_ASSIGN_IDENT expression SEMICOLON
        {
            ASTNode* ptr = create_identifier_at($1, yylineno, yycolumn_token);
            $$ = mla_ast_deref_assignment(ptr, $2, yylineno);
        }
    | MULTIPLY condition_postfix ASSIGN expression SEMICOLON
        { $$ = mla_ast_deref_assignment($2, $4, yylineno); }
    ;

expression_statement
    : expression SEMICOLON { $$ = mla_ast_expression_statement($1); }
    ;

return_statement
    : RETURN expression SEMICOLON { $$ = mla_ast_return_stmt($2); }
    | RETURN SEMICOLON { $$ = mla_ast_return_stmt(NULL); }
    ;

break_statement
    : BREAK SEMICOLON { $$ = mla_ast_break_stmt(yylineno); }
    ;

continue_statement
    : CONTINUE SEMICOLON { $$ = mla_ast_continue_stmt(yylineno); }
    ;

throw_statement
    : THROW expression SEMICOLON { $$ = create_throw_stmt($2, yylineno); }
    ;

try_catch_statement
    : TRY block_statement CATCH IDENTIFIER COLON type block_statement
        { $$ = create_try_catch_stmt($2, $4, $6, $7, yylineno); }
    ;

switch_statement
    : SWITCH switch_subject_expression LBRACE switch_case_list RBRACE
        { $$ = create_switch_statement_desugared($2, $4, yylineno, yycolumn_token); }
    ;

switch_subject_expression
    : block_condition_expression
    ;

switch_case_list
    : switch_case
        { $$ = create_switch_case_list_node($1); }
    | switch_default_case
        { $$ = create_switch_case_list_node($1); }
    | switch_case_list switch_case
        { $$ = add_switch_case_node($1, $2); }
    | switch_case_list switch_default_case
        { $$ = add_switch_case_node($1, $2); }
    ;

switch_case
    : CASE switch_case_value COLON block_statement
        { $$ = create_switch_case_node($2, $4, 0, yylineno, yycolumn_token); }
    ;

switch_case_value
    : block_condition_expression
    ;

switch_default_case
    : DEFAULT COLON block_statement
        { $$ = create_switch_case_node(NULL, $3, 1, yylineno, yycolumn_token); }
    ;

block_statement
    : LBRACE { push_namespace_alias_scope(); } statement_list RBRACE { $$ = mla_ast_block_statement($3); static_cast<BlockStatementNode*>($$)->line = yylineno; static_cast<BlockStatementNode*>($$)->col = yycolumn_token; pop_namespace_alias_scope(); }
    | LBRACE { push_namespace_alias_scope(); } RBRACE { $$ = mla_ast_block_statement(create_empty_statement_list()); static_cast<BlockStatementNode*>($$)->line = yylineno; static_cast<BlockStatementNode*>($$)->col = yycolumn_token; pop_namespace_alias_scope(); }
    | UNSAFE block_statement
        { $$ = mla_ast_unsafe_block($2, yylineno); }
    ;

colon_block_statement
    : COLON_BLOCK { push_namespace_alias_scope(); } statement_list RBRACE { $$ = mla_ast_block_statement($3); static_cast<BlockStatementNode*>($$)->line = yylineno; static_cast<BlockStatementNode*>($$)->col = yycolumn_token; pop_namespace_alias_scope(); }
    | COLON_BLOCK { push_namespace_alias_scope(); } RBRACE { $$ = mla_ast_block_statement(create_empty_statement_list()); static_cast<BlockStatementNode*>($$)->line = yylineno; static_cast<BlockStatementNode*>($$)->col = yycolumn_token; pop_namespace_alias_scope(); }
    ;

for_statement
    : FOR IDENTIFIER IN range_expression block_statement
        { $$ = mla_ast_for_range($2, $4, $5, yylineno); }
    | FOR IDENTIFIER IN primary_expression block_statement
        { $$ = mla_ast_for_iterator($2, $4, $5, yylineno); }
    | FOR IDENTIFIER IN primary_expression KEYS_METHOD block_statement
        { $$ = mla_ast_for_iterator($2, mla_ast_map_keys_iterator($4, yylineno), $6, yylineno); }
    | FOR IDENTIFIER IN primary_expression VALUES_METHOD block_statement
        { $$ = mla_ast_for_iterator($2, mla_ast_map_values_iterator($4, yylineno), $6, yylineno); }
    | FOR IDENTIFIER IN primary_expression ENTRIES_METHOD block_statement
        { $$ = mla_ast_for_iterator($2, mla_ast_map_entries_iterator($4, yylineno), $6, yylineno); }
    /* for x in coll.iter() / .into_iter() — strip the no-op method */
    | FOR IDENTIFIER IN primary_expression ITER_METHOD block_statement
        { $$ = mla_ast_for_iterator($2, $4, $6, yylineno); }
    | FOR IDENTIFIER IN primary_expression INTO_ITER_METHOD block_statement
        { $$ = mla_ast_for_iterator($2, $4, $6, yylineno); }
    /* for (i, x) in coll  — enumerate style (index var, value var) */
    | FOR LPAREN IDENTIFIER COMMA IDENTIFIER RPAREN IN primary_expression block_statement
        { $$ = mla_ast_for_enumerate($3, $5, $8, $9, yylineno); }
    | FOR LPAREN IDENTIFIER COMMA IDENTIFIER RPAREN IN range_expression block_statement
        { $$ = mla_ast_for_enumerate($3, $5, $8, $9, yylineno); }
    /* for (i, x) in coll.enumerate() / .iter().enumerate() / .into_iter().enumerate() */
    | FOR LPAREN IDENTIFIER COMMA IDENTIFIER RPAREN IN primary_expression ENUMERATE_METHOD block_statement
        { $$ = mla_ast_for_enumerate($3, $5, $8, $10, yylineno); }
    | FOR LPAREN IDENTIFIER COMMA IDENTIFIER RPAREN IN primary_expression ITER_ENUMERATE_METHOD block_statement
        { $$ = mla_ast_for_enumerate($3, $5, $8, $10, yylineno); }
    | FOR LPAREN IDENTIFIER COMMA IDENTIFIER RPAREN IN primary_expression INTO_ITER_ENUMERATE_METHOD block_statement
        { $$ = mla_ast_for_enumerate($3, $5, $8, $10, yylineno); }
    ;

while_statement
    : WHILE block_condition_expression colon_block_statement
        { $$ = mla_ast_while_statement($2, $3, yylineno, 1); static_cast<WhileNode*>($$)->col = yycolumn_token; }
    | WHILE block_condition_expression COLON block_condition_expression colon_statement
        { $$ = mla_ast_while_statement(mla_ast_binary_op(AMP_AMP, $2, $4), mla_ast_statement_list_create($5), yylineno, 0); static_cast<WhileNode*>($$)->col = yycolumn_token; }
    | WHILE block_condition_expression COLON block_condition_expression block_statement
        { $$ = mla_ast_while_statement(mla_ast_binary_op(AMP_AMP, $2, $4), $5, yylineno, 0); static_cast<WhileNode*>($$)->col = yycolumn_token; }
    | WHILE block_condition_expression block_statement
        { $$ = mla_ast_while_statement($2, $3, yylineno, 0); static_cast<WhileNode*>($$)->col = yycolumn_token; }
    ;

range_expression
    : postfix_expression DOTDOT postfix_expression
        { $$ = mla_ast_range_expression($1, $3, 0); }
    | postfix_expression DOTDOTEQ postfix_expression
        { $$ = mla_ast_range_expression($1, $3, 1); }
    | postfix_expression DOTDOT postfix_expression PLUS postfix_expression
        { $$ = mla_ast_range_expression($1, mla_ast_binary_op(PLUS, $3, $5), 0); }
    | postfix_expression DOTDOT postfix_expression MINUS postfix_expression
        { $$ = mla_ast_range_expression($1, mla_ast_binary_op(MINUS, $3, $5), 0); }
    | postfix_expression DOTDOTEQ postfix_expression PLUS postfix_expression
        { $$ = mla_ast_range_expression($1, mla_ast_binary_op(PLUS, $3, $5), 1); }
    | postfix_expression DOTDOTEQ postfix_expression MINUS postfix_expression
        { $$ = mla_ast_range_expression($1, mla_ast_binary_op(MINUS, $3, $5), 1); }
    | postfix_expression PLUS postfix_expression DOTDOT postfix_expression
        { $$ = mla_ast_range_expression(mla_ast_binary_op(PLUS, $1, $3), $5, 0); }
    | postfix_expression MINUS postfix_expression DOTDOT postfix_expression
        { $$ = mla_ast_range_expression(mla_ast_binary_op(MINUS, $1, $3), $5, 0); }
    | postfix_expression PLUS postfix_expression DOTDOTEQ postfix_expression
        { $$ = mla_ast_range_expression(mla_ast_binary_op(PLUS, $1, $3), $5, 1); }
    | postfix_expression MINUS postfix_expression DOTDOTEQ postfix_expression
        { $$ = mla_ast_range_expression(mla_ast_binary_op(MINUS, $1, $3), $5, 1); }
    ;

struct_init
    : IDENTIFIER IDENTIFIER SEMICOLON
        { $$ = mla_ast_struct_init($1, $2); }
    ;

print_statement
    : PRINTLN LPAREN STRING_LITERAL RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(1, $3, NULL, yylineno); }
    | PRINTLN LPAREN STRING_LITERAL COMMA format_argument_list RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(1, $3, $5, yylineno); }
    | PRINTLN LPAREN expression RPAREN SEMICOLON
        { $$ = mla_ast_print_expr_stmt(1, $3, yylineno); }
    | PRINT LPAREN STRING_LITERAL RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(0, $3, NULL, yylineno); }
    | PRINT LPAREN STRING_LITERAL COMMA format_argument_list RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(0, $3, $5, yylineno); }
    | PRINT LPAREN expression RPAREN SEMICOLON
        { $$ = mla_ast_print_expr_stmt(0, $3, yylineno); }
    | EPRINTLN LPAREN STRING_LITERAL RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(3, $3, NULL, yylineno); }
    | EPRINTLN LPAREN STRING_LITERAL COMMA format_argument_list RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(3, $3, $5, yylineno); }
    | EPRINTLN LPAREN expression RPAREN SEMICOLON
        { $$ = mla_ast_print_expr_stmt(3, $3, yylineno); }
    | EPRINT LPAREN STRING_LITERAL RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(2, $3, NULL, yylineno); }
    | EPRINT LPAREN STRING_LITERAL COMMA format_argument_list RPAREN SEMICOLON
        { $$ = mla_ast_print_stmt(2, $3, $5, yylineno); }
    | EPRINT LPAREN expression RPAREN SEMICOLON
        { $$ = mla_ast_print_expr_stmt(2, $3, yylineno); }
    | DEBUGPRINT LPAREN STRING_LITERAL RPAREN SEMICOLON
        { $$ = mla_ast_debug_print_stmt($3, NULL, yylineno); }
    | DEBUGPRINT LPAREN STRING_LITERAL COMMA format_argument_list RPAREN SEMICOLON
        { $$ = mla_ast_debug_print_stmt($3, $5, yylineno); }
    | DEBUGJSONPRINT LPAREN expression RPAREN SEMICOLON
        {
            ASTNode* arg = mla_ast_format_argument(NULL, $3);
            ASTNode* args = mla_ast_format_argument_list_create(arg);
            $$ = mla_ast_debug_print_stmt((char*)"{:json}", args, yylineno);
        }
    ;

assert_eq_statement
    : ASSERT_EQ LPAREN expression COMMA expression RPAREN SEMICOLON
        { $$ = mla_ast_assert_eq($3, $5, yylineno); }
    ;

assert_statement
    : ASSERT LPAREN expression RPAREN SEMICOLON
        { $$ = mla_ast_assert($3, yylineno); }
    ;

static_assert_statement
    : STATIC_ASSERT LPAREN expression RPAREN SEMICOLON
        { $$ = mla_ast_static_assert($3, yylineno); }
    ;

argument_list
    : expression { $$ = mla_ast_argument_list_create($1); }
    | argument_list COMMA expression { $$ = mla_ast_argument_list_add($1, $3); }
    | IDENTIFIER ELLIPSIS
        {
            auto* expansion = new PackExpansionNode($1);
            expansion->line = yylineno;
            $$ = mla_ast_argument_list_create(expansion);
        }
    | argument_list COMMA IDENTIFIER ELLIPSIS
        {
            auto* expansion = new PackExpansionNode($3);
            expansion->line = yylineno;
            $$ = mla_ast_argument_list_add($1, expansion);
        }
    ;

format_argument
    : expression
        { $$ = mla_ast_format_argument(NULL, $1); }
    | IDENTIFIER ASSIGN expression
        { $$ = mla_ast_format_argument($1, $3); }
    ;

format_argument_list
    : format_argument
        { $$ = mla_ast_format_argument_list_create($1); }
    | format_argument_list COMMA format_argument
        { $$ = mla_ast_format_argument_list_add($1, $3); }
    ;

if_statement
    : raw_if_statement { $$ = $1; }
    | LIKELY raw_if_statement
        { $$ = $2; static_cast<IfNode*>($$)->branchPrediction = BranchPrediction::Likely; }
    | UNLIKELY raw_if_statement
        { $$ = $2; static_cast<IfNode*>($$)->branchPrediction = BranchPrediction::Unlikely; }
    ;

raw_if_statement
    : IF block_condition_expression colon_block_statement else_if_list optional_else
        { $$ = mla_ast_if_statement($2, $3, $4, $5); static_cast<IfNode*>($$)->usesColonWithoutGuard = true; static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression COLON block_condition_expression block_statement else_if_list optional_else
        { $$ = mla_ast_if_statement(mla_ast_binary_op(AMP_AMP, $2, $4), $5, $6, $7); static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression COLON block_condition_expression colon_statement else_if_list optional_else
        { $$ = mla_ast_if_statement(mla_ast_binary_op(AMP_AMP, $2, $4), mla_ast_statement_list_create($5), $6, $7); static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression COLON block_statement else_if_list optional_else
        { $$ = mla_ast_if_statement($2, $4, $5, $6); static_cast<IfNode*>($$)->usesColonWithoutGuard = true; static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression block_statement else_if_list optional_else
        { $$ = mla_ast_if_statement($2, $3, $4, $5); static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF LET IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression colon_block_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_let_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $9, $10, $11, $12); }
    | IF LET IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression COLON colon_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_let_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $9, mla_ast_statement_list_create($11), $12, $13); }
    | IF LET IDENTIFIER ASSIGN expression COLON block_condition_expression colon_block_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $7, $8, $9, $10); }
    | IF LET IDENTIFIER ASSIGN expression COLON block_condition_expression COLON colon_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $7, mla_ast_statement_list_create($9), $10, $11); }
    | IF LET IDENTIFIER EQ expression COLON block_condition_expression block_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $7, $8, $9, $10); }
    | IF LET IDENTIFIER EQ expression COLON block_condition_expression colon_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $7, mla_ast_statement_list_create($8), $9, $10); }
    | IF VAR IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression colon_block_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_var_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $9, $10, $11, $12); }
    | IF VAR IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression COLON colon_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_var_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $9, mla_ast_statement_list_create($11), $12, $13); }
    | IF VAR IDENTIFIER ASSIGN expression COLON block_condition_expression colon_block_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_var_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $7, $8, $9, $10); }
    | IF VAR IDENTIFIER ASSIGN expression COLON block_condition_expression COLON colon_statement else_if_list optional_else
        { ASTNode* __init = mla_ast_var_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_if_statement_with_init(__init, $7, mla_ast_statement_list_create($9), $10, $11); }
    ;

cexpr_if_statement
    : CEXPR IF block_condition_expression block_statement cexpr_else_if_list cexpr_optional_else
        { $$ = mla_ast_cexpr_if_statement($3, $4, $5, $6); $$->line = yylineno; $$->col = yycolumn_token; }
    ;

cexpr_else_if_list
    : /* empty */ { $$ = NULL; }
    | cexpr_else_if_list cexpr_else_if
        {
            if(!$1)
                $$ = $2;
            else
            {
                CexprIfNode* current = static_cast<CexprIfNode*>($1);
                while(current->elseIfBranch)
                    current = current->elseIfBranch;
                current->elseIfBranch = static_cast<CexprIfNode*>($2);
                $$ = $1;
            }
        }
    ;

cexpr_else_if
    : ELSE IF block_condition_expression block_statement
        { $$ = mla_ast_cexpr_if_statement($3, $4, NULL, NULL); $$->line = yylineno; $$->col = yycolumn_token; }
    ;

cexpr_optional_else
    : /* empty */ { $$ = NULL; }
    | ELSE block_statement { $$ = $2; }
    ;

else_if_list
    : /* empty */ { $$ = NULL; }
    | else_if_list else_if { $$ = add_else_if($1, $2); }
    ;

else_if
    : ELSE raw_else_if { $$ = $2; }
    | ELSE LIKELY raw_else_if
        { $$ = $3; static_cast<IfNode*>($$)->branchPrediction = BranchPrediction::Likely; }
    | ELSE UNLIKELY raw_else_if
        { $$ = $3; static_cast<IfNode*>($$)->branchPrediction = BranchPrediction::Unlikely; }
    ;

raw_else_if
    : IF block_condition_expression colon_block_statement { $$ = mla_ast_else_if($2, $3); static_cast<IfNode*>($$)->usesColonWithoutGuard = true; static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression COLON block_condition_expression colon_statement { $$ = mla_ast_else_if(mla_ast_binary_op(AMP_AMP, $2, $4), mla_ast_statement_list_create($5)); static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression COLON block_condition_expression block_statement { $$ = mla_ast_else_if(mla_ast_binary_op(AMP_AMP, $2, $4), $5); static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF block_condition_expression block_statement { $$ = mla_ast_else_if($2, $3); static_cast<IfNode*>($$)->line = yylineno; static_cast<IfNode*>($$)->col = yycolumn_token; }
    | IF LET IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression COLON colon_statement
        { ASTNode* __init = mla_ast_let_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $9, mla_ast_statement_list_create($11)); }
    | IF LET IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression colon_block_statement
        { ASTNode* __init = mla_ast_let_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $9, $10); }
    | IF LET IDENTIFIER ASSIGN expression COLON block_condition_expression COLON colon_statement
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $7, mla_ast_statement_list_create($9)); }
    | IF LET IDENTIFIER ASSIGN expression COLON block_condition_expression colon_block_statement
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $7, $8); }
    | IF LET IDENTIFIER EQ expression COLON block_condition_expression colon_statement
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $7, mla_ast_statement_list_create($8)); }
    | IF LET IDENTIFIER EQ expression COLON block_condition_expression block_statement
        { ASTNode* __init = mla_ast_let_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $7, $8); }
    | IF VAR IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression COLON colon_statement
        { ASTNode* __init = mla_ast_var_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $9, mla_ast_statement_list_create($11)); }
    | IF VAR IDENTIFIER COLON type ASSIGN expression COLON block_condition_expression colon_block_statement
        { ASTNode* __init = mla_ast_var_declaration($5, $3, $7); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $9, $10); }
    | IF VAR IDENTIFIER ASSIGN expression COLON block_condition_expression COLON colon_statement
        { ASTNode* __init = mla_ast_var_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $7, mla_ast_statement_list_create($9)); }
    | IF VAR IDENTIFIER ASSIGN expression COLON block_condition_expression colon_block_statement
        { ASTNode* __init = mla_ast_var_declaration(NULL, $3, $5); __init->line = @2.first_line; $$ = mla_ast_else_if_with_init(__init, $7, $8); }
    ;

block_condition_expression
    : block_condition_logical_or
    ;

block_condition_logical_or
    : block_condition_logical_or PIPE_PIPE block_condition_logical_and
        { $$ = mla_ast_binary_op(PIPE_PIPE, $1, $3); }
    | block_condition_logical_and
    ;

block_condition_logical_and
    : block_condition_logical_and AMP_AMP block_condition_bitor
        { $$ = mla_ast_binary_op(AMP_AMP, $1, $3); }
    | block_condition_bitor
    ;

block_condition_bitor
    : block_condition_bitor PIPE block_condition_bitxor
        {
            auto* lhsBuilder = dynamic_cast<BuilderSpecNode*>(
                static_cast<ExpressionNode*>($1));
            auto* rhsBuilder = dynamic_cast<BuilderSpecNode*>(
                static_cast<ExpressionNode*>($3));
            if(lhsBuilder && rhsBuilder)
                $$ = merge_builder_specs(lhsBuilder, rhsBuilder, yylineno);
            else
                $$ = mla_ast_binary_op(PIPE, $1, $3);
        }
    | block_condition_bitor PIPE builder_arg
        {
            auto* lhsBuilder = dynamic_cast<BuilderSpecNode*>(
                static_cast<ExpressionNode*>($1));
            auto* rhsBuilder = dynamic_cast<BuilderSpecNode*>(
                static_cast<ExpressionNode*>($3));
            if(lhsBuilder && rhsBuilder)
                $$ = merge_builder_specs(lhsBuilder, rhsBuilder, yylineno);
            else
                $$ = mla_ast_binary_op(PIPE, $1, $3);
        }
    | block_condition_bitxor
    ;

block_condition_bitxor
    : block_condition_bitxor CARET block_condition_bitand
        { $$ = mla_ast_binary_op(CARET, $1, $3); }
    | block_condition_bitand
    ;

block_condition_bitand
    : block_condition_bitand AMP block_condition_equality
        { $$ = mla_ast_binary_op(AMP, $1, $3); }
    | block_condition_equality
    ;

block_condition_equality
    : block_condition_equality EQ block_condition_relational
        { $$ = mla_ast_binary_op(EQ, $1, $3); }
    | block_condition_equality NE block_condition_relational
        { $$ = mla_ast_binary_op(NE, $1, $3); }
    | block_condition_relational
    ;

block_condition_relational
    : block_condition_relational LT block_condition_shift
        { $$ = mla_ast_binary_op(LT, $1, $3); }
    | block_condition_relational GT block_condition_shift
        { $$ = mla_ast_binary_op(GT, $1, $3); }
    | block_condition_relational LE block_condition_shift
        { $$ = mla_ast_binary_op(LE, $1, $3); }
    | block_condition_relational GE block_condition_shift
        { $$ = mla_ast_binary_op(GE, $1, $3); }
    | block_condition_relational SPACESHIP block_condition_shift
        { $$ = mla_ast_binary_op(SPACESHIP, $1, $3); }
    | block_condition_shift
    ;

block_condition_shift
    : block_condition_shift SHL condition_additive
        { $$ = mla_ast_binary_op(SHL, $1, $3); }
    | block_condition_shift SHR condition_additive
        { $$ = mla_ast_binary_op(SHR, $1, $3); }
    | condition_additive
    ;

condition_additive
    : condition_additive PLUS condition_multiplicative
        { $$ = mla_ast_binary_op(PLUS, $1, $3); }
    | condition_additive MINUS condition_multiplicative
        { $$ = mla_ast_binary_op(MINUS, $1, $3); }
    | condition_multiplicative
    ;

condition_multiplicative
    : condition_multiplicative MULTIPLY condition_unary
        { $$ = mla_ast_binary_op(MULTIPLY, $1, $3); }
    | condition_multiplicative DIVIDE condition_unary
        { $$ = mla_ast_binary_op(DIVIDE, $1, $3); }
    | condition_multiplicative MODULO condition_unary
        { $$ = mla_ast_binary_op(MODULO, $1, $3); }
    | condition_unary
    ;

condition_unary
    : PLUS_PLUS condition_unary
        { $$ = mla_ast_update_expression(UPDATE_INCREMENT, UPDATE_PREFIX, $2, yylineno); }
    | MINUS_MINUS condition_unary
        { $$ = mla_ast_update_expression(UPDATE_DECREMENT, UPDATE_PREFIX, $2, yylineno); }
    | MINUS condition_unary
        { $$ = create_unary_op(MINUS, $2); if($$) $$->line = yylineno; }
    | NOT condition_unary
        { $$ = create_unary_op(NOT, $2); if($$) $$->line = yylineno; }
    | TILDE condition_unary
        { $$ = create_unary_op(TILDE, $2); if($$) $$->line = yylineno; }
    | AMP condition_unary
        { $$ = create_unary_op(AMP, $2); if($$) $$->line = yylineno; }
    | AMP_MUT condition_unary
        { $$ = create_unary_op(AMP_MUT, $2); if($$) $$->line = yylineno; }
    | MULTIPLY condition_unary
        { $$ = create_unary_op(MULTIPLY, $2); if($$) $$->line = yylineno; }
    | condition_postfix TRY_QUESTION
        { $$ = mla_ast_try_expression($1, yylineno); }
    | condition_postfix
    | cast_expression
    | list_literal
    | map_literal
    | index_expression
    | tuple_literal
    | map_iterator
    | asm_expression
    ;

condition_postfix
    : condition_primary { $$ = $1; }
    | condition_postfix LPAREN RPAREN
        {
            auto* call = new CallableInvokeNode(
                static_cast<ExpressionNode*>($1));
            call->line = yylineno;
            $$ = call;
        }
    | condition_postfix LPAREN argument_list RPAREN
        {
            auto* call = new CallableInvokeNode(
                static_cast<ExpressionNode*>($1));
            if($3)
                call->arguments = static_cast<ArgumentListNode*>($3)->args;
            call->line = yylineno;
            $$ = call;
        }
    | condition_postfix DOT IDENTIFIER { $$ = mla_ast_field_access_expr($1, $3, yylineno); }
    | condition_postfix DOT IDENTIFIER LPAREN RPAREN
        { $$ = mla_ast_method_call_expr($1, $3, NULL, yylineno); }
    | condition_postfix DOT IDENTIFIER LPAREN argument_list RPAREN
        { $$ = mla_ast_method_call_expr($1, $3, $5, yylineno); }
    | condition_postfix COMMA_ELLIPSIS
        { $$ = mla_ast_fold_expression(COMMA, $1, 1); }
    | condition_postfix DOT INT_LITERAL { $$ = mla_ast_tuple_access($1, $3, yylineno); }
    | condition_postfix LBRACKET expression RBRACKET
        { $$ = mla_ast_index_expression($1, $3, yylineno); }
    | condition_postfix PLUS_PLUS
        { $$ = mla_ast_update_expression(UPDATE_INCREMENT, UPDATE_POSTFIX, $1, yylineno); }
    | condition_postfix MINUS_MINUS
        { $$ = mla_ast_update_expression(UPDATE_DECREMENT, UPDATE_POSTFIX, $1, yylineno); }
    ;

condition_primary
    : requires_expression { $$ = $1; }
    | INT_LITERAL { $$ = mla_ast_literal_int($1); }
    | builtin_type_name { $$ = create_identifier_at($1, @1.first_line, @1.first_column); }
    | IDENTIFIER GENERIC_LT type_list GT
        {
            auto* node = new ConceptApplicationNode($1, static_cast<TypeListNode*>($3)->types);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | module_path GENERIC_LT type_list GT
        {
            auto* node = new ConceptApplicationNode($1, static_cast<TypeListNode*>($3)->types);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | module_path COLONCOLON IDENTIFIER GENERIC_LT type_list GT
        {
            auto* node = new ConceptApplicationNode(std::string($1) + "::" + $3, static_cast<TypeListNode*>($5)->types);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | TYPED_INT_LITERAL { $$ = $1; }
    | USER_DEFINED_LITERAL { $$ = $1; }
    | FLOAT_LITERAL { $$ = mla_ast_literal_float($1); }
    | DOUBLE_LITERAL { $$ = mla_ast_literal_double($1); }
    | STRING_LITERAL { $$ = mla_ast_literal_string($1); }
    | TRUE_LIT { $$ = mla_ast_literal_bool(1); }
    | FALSE_LIT { $$ = mla_ast_literal_bool(0); }
    | WINDOWS_MACRO LPAREN RPAREN { $$ = mla_ast_literal_bool(parser_host_is_windows()); }
    | POSIX_MACRO LPAREN RPAREN { $$ = mla_ast_literal_bool(parser_host_is_posix()); }
    | LINUX_MACRO LPAREN RPAREN { $$ = mla_ast_literal_bool(parser_host_is_linux()); }
    | MACOS_MACRO LPAREN RPAREN { $$ = mla_ast_literal_bool(parser_host_is_macos()); }
    | X64_MACRO LPAREN RPAREN { $$ = mla_ast_literal_bool(parser_host_is_x64()); }
    | AARCH64_MACRO LPAREN RPAREN { $$ = mla_ast_literal_bool(parser_host_is_aarch64()); }
    | FORMAT LPAREN STRING_LITERAL RPAREN
        { $$ = mla_ast_format_expr($3, NULL, yylineno); }
    | FORMAT LPAREN STRING_LITERAL COMMA format_argument_list RPAREN
        { $$ = mla_ast_format_expr($3, $5, yylineno); }
    | IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_simple(strdup(callee.c_str()),
                                              NULL, NULL, yylineno);
        }
    | IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN argument_list RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_from_list(strdup(callee.c_str()),
                                                 $8, yylineno);
        }
    | module_path GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_simple(strdup(callee.c_str()),
                                              NULL, NULL, yylineno);
        }
    | module_path GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN argument_list RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_from_list(strdup(callee.c_str()),
                                                 $8, yylineno);
        }
    | function_call { $$ = $1; }
    | module_path
        { $$ = create_enum_or_ident_from_path($1, yylineno); }
    | LPAREN ternary_expression RPAREN { $$ = $2; }
    | match_expression { $$ = $1; }
    | list_literal { $$ = $1; }
    | map_literal { $$ = $1; }
    | PIPE_PIPE LBRACE RBRACE
        { $$ = create_closure(NULL); }
    | PIPE_PIPE LBRACE statement_list RBRACE
        { $$ = create_closure($3); }
    | PIPE closure_parameters PIPE LBRACE RBRACE
        { $$ = create_closure_with_params($2, NULL); }
    | PIPE closure_parameters PIPE LBRACE statement_list RBRACE
        { $$ = create_closure_with_params($2, $5); }
    | fold_expression { $$ = $1; }
    | SIZEOF LPAREN type RPAREN
        { $$ = mla_ast_sizeof_type_expression($3, yylineno); }
    | SIZEOF LPAREN module_path GENERIC_LT type_list GT RPAREN
        {
            auto* list = static_cast<TypeListNode*>($5);
            if((strcmp($3, "Vec") == 0 || strcmp($3, "Span") == 0 ||
                strcmp($3, "span") == 0) &&
               list && list->types.size() == 1)
                $$ = mla_ast_sizeof_type_expression(
                    mla_ast_generic_list_type(list->types[0]), yylineno);
            else
                $$ = mla_ast_sizeof_type_expression(
                    mla_ast_generic_struct_type_ref($3, $5), yylineno);
        }
    | SIZEOF LPAREN block_condition_expression RPAREN
        { $$ = mla_ast_sizeof_value_expression($3, yylineno); }
    | CEXPR LPAREN expression RPAREN
        { $$ = mla_ast_cexpr_expression($3, yylineno); }
    | OBJECT LBRACE struct_field_init_list RBRACE
        {
            auto* lit = static_cast<StructLiteralNode*>(
                mla_ast_struct_literal(strdup(""), NULL, $3, yylineno));
            $$ = materialize_anonymous_object_literal(lit, yylineno);
        }
    | asm_expression { $$ = $1; }
    ;

fold_expression
    : LPAREN ELLIPSIS PLUS expression RPAREN
        { $$ = mla_ast_fold_expression(PLUS, $4, 0); }
    | LPAREN postfix_expression PLUS_ELLIPSIS RPAREN
        { $$ = mla_ast_fold_expression(PLUS, $2, 1); }
    | LPAREN ELLIPSIS MULTIPLY expression RPAREN
        { $$ = mla_ast_fold_expression(MULTIPLY, $4, 0); }
    | LPAREN postfix_expression MULTIPLY_ELLIPSIS RPAREN
        { $$ = mla_ast_fold_expression(MULTIPLY, $2, 1); }
    | LPAREN ELLIPSIS AMP_AMP expression RPAREN
        { $$ = mla_ast_fold_expression(AMP_AMP, $4, 0); }
    | LPAREN IS_CONSTRUCTIBLE GENERIC_LT IDENTIFIER GT LPAREN IDENTIFIER RPAREN AMP_AMP_ELLIPSIS RPAREN
        {
            std::string callee = "is_constructible<" + std::string($4) + ">";
            ASTNode* args = mla_ast_argument_list_create(
                mla_ast_identifier($7));
            ASTNode* call = mla_ast_function_call_from_list(
                strdup(callee.c_str()), args, yylineno);
            $$ = mla_ast_fold_expression(AMP_AMP, call, 1);
        }
    | LPAREN postfix_expression AMP_AMP_ELLIPSIS RPAREN
        { $$ = mla_ast_fold_expression(AMP_AMP, $2, 1); }
    | LPAREN ELLIPSIS PIPE_PIPE expression RPAREN
        { $$ = mla_ast_fold_expression(PIPE_PIPE, $4, 0); }
    | LPAREN postfix_expression PIPE_PIPE_ELLIPSIS RPAREN
        { $$ = mla_ast_fold_expression(PIPE_PIPE, $2, 1); }
    ;

optional_else
    : /* empty */ { $$ = NULL; }
    | ELSE COLON statement { $$ = mla_ast_statement_list_create($3); }
    | ELSE colon_block_statement { $$ = $2; }
    | ELSE block_statement { $$ = $2; }
    ;

expression
    : pipe_expression
    ;

pipe_expression
    : ternary_expression
    | pipe_expression PIPE_GT module_path
        { $$ = create_pipe_call($1, $3, NULL, yylineno); }
    | pipe_expression PIPE_GT module_path LPAREN RPAREN
        { $$ = create_pipe_call($1, $3, NULL, yylineno); }
    | pipe_expression PIPE_GT module_path LPAREN argument_list RPAREN
        { $$ = create_pipe_call($1, $3, $5, yylineno); }
    ;

ternary_expression
    : block_condition_expression QUESTION ternary_expression COLON ternary_expression
        { $$ = mla_ast_ternary_expression($1, $3, $5, yylineno); }
    | struct_literal
        { $$ = $1; }
    | block_condition_expression
        { $$ = materialize_builder_expression(static_cast<ExpressionNode*>($1), yylineno); }
    ;

asm_expression
    : ASM LPAREN type COMMA STRING_LITERAL asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($3, $5, NULL, NULL, 0, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $6; free($6); }
    | ASM LPAREN type COMMA STRING_LITERAL COMMA argument_list asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($3, $5, NULL, $7, 0, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $8; free($8); }
    | ASM IDENTIFIER LPAREN type COMMA STRING_LITERAL asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($4, $6, $2, NULL, 0, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $7; free($7); }
    | ASM IDENTIFIER LPAREN type COMMA STRING_LITERAL COMMA argument_list asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($4, $6, $2, $8, 0, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $9; free($9); }
    | ASM VOLATILE LPAREN type COMMA STRING_LITERAL asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($4, $6, NULL, NULL, 1, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $7; free($7); }
    | ASM VOLATILE LPAREN type COMMA STRING_LITERAL COMMA argument_list asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($4, $6, NULL, $8, 1, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $9; free($9); }
    | ASM VOLATILE IDENTIFIER LPAREN type COMMA STRING_LITERAL asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($5, $7, $3, NULL, 1, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $8; free($8); }
    | ASM VOLATILE IDENTIFIER LPAREN type COMMA STRING_LITERAL COMMA argument_list asm_constraints RPAREN
        { $$ = mla_ast_inline_asm($5, $7, $3, $9, 1, yylineno); static_cast<InlineAsmNode*>($$)->constraints = $10; free($10); }
    ;

asm_constraints
    : { $$ = strdup(""); }
    | COLON STRING_LITERAL { $$ = $2; }
    ;

match_expression
    : MATCH match_target LBRACE match_arm_list RBRACE
        { $$ = mla_ast_match_expression($2, $4, yylineno); }
    ;

match_target
    : match_atom
    | match_binary_expression
    ;

match_atom
    : postfix_expression
    | function_call
    | cast_expression
    | list_literal
    | index_expression
    | tuple_literal
    | map_iterator
    ;

match_binary_expression
    : match_target PLUS match_target { $$ = mla_ast_binary_op(PLUS, $1, $3); }
    | match_target MINUS match_target { $$ = mla_ast_binary_op(MINUS, $1, $3); }
    | match_target MULTIPLY match_target { $$ = mla_ast_binary_op(MULTIPLY, $1, $3); }
    | match_target DIVIDE match_target { $$ = mla_ast_binary_op(DIVIDE, $1, $3); }
    | match_target MODULO match_target { $$ = mla_ast_binary_op(MODULO, $1, $3); }
    | match_target LT match_target { $$ = mla_ast_binary_op(LT, $1, $3); }
    | match_target GT match_target { $$ = mla_ast_binary_op(GT, $1, $3); }
    | match_target LE match_target { $$ = mla_ast_binary_op(LE, $1, $3); }
    | match_target GE match_target { $$ = mla_ast_binary_op(GE, $1, $3); }
    | match_target EQ match_target { $$ = mla_ast_binary_op(EQ, $1, $3); }
    | match_target NE match_target { $$ = mla_ast_binary_op(NE, $1, $3); }
    | match_target SPACESHIP match_target { $$ = mla_ast_binary_op(SPACESHIP, $1, $3); }
    ;

match_arm_list
    : match_arm { $$ = mla_ast_match_arm_list($1); }
    | match_arm_list COMMA match_arm { $$ = mla_ast_add_match_arm($1, $3); }
    ;

match_arm
    : match_pattern FAT_ARROW expression
        { $$ = mla_ast_match_arm($1, $3, yylineno); }
    | match_pattern ASSIGN GT expression
        { $$ = mla_ast_match_arm($1, $4, yylineno); }
    ;

match_pattern
    : IDENTIFIER LPAREN IDENTIFIER RPAREN
        { $$ = mla_ast_match_pattern($1, $3, yylineno); }
    | module_path
        {
            if(strstr($1, "::"))
                $$ = mla_ast_match_literal_pattern(create_enum_or_ident_from_path($1, yylineno), yylineno);
            else
                $$ = mla_ast_match_pattern($1, NULL, yylineno);
        }
    | INT_LITERAL
        { $$ = mla_ast_match_literal_pattern(mla_ast_literal_int($1), yylineno); }
    | TYPED_INT_LITERAL
        { $$ = mla_ast_match_literal_pattern($1, yylineno); }
    | FLOAT_LITERAL
        { $$ = mla_ast_match_literal_pattern(mla_ast_literal_float($1), yylineno); }
    | DOUBLE_LITERAL
        { $$ = mla_ast_match_literal_pattern(mla_ast_literal_double($1), yylineno); }
    | STRING_LITERAL
        { $$ = mla_ast_match_literal_pattern(mla_ast_literal_string($1), yylineno); }
    | TRUE_LIT
        { $$ = mla_ast_match_literal_pattern(mla_ast_literal_bool(1), yylineno); }
    | FALSE_LIT
        { $$ = mla_ast_match_literal_pattern(mla_ast_literal_bool(0), yylineno); }
    ;

primary_expression
    : requires_expression { $$ = $1; }
    | INT_LITERAL { $$ = mla_ast_literal_int($1); }
    | builtin_type_name { $$ = create_identifier_at($1, @1.first_line, @1.first_column); }
    | IDENTIFIER GENERIC_LT type_list GT
        {
            auto* node = new ConceptApplicationNode($1, static_cast<TypeListNode*>($3)->types);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | module_path GENERIC_LT type_list GT
        {
            auto* node = new ConceptApplicationNode($1, static_cast<TypeListNode*>($3)->types);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | module_path COLONCOLON IDENTIFIER GENERIC_LT type_list GT
        {
            auto* node = new ConceptApplicationNode(std::string($1) + "::" + $3, static_cast<TypeListNode*>($5)->types);
            node->line = @1.first_line; node->col = @1.first_column; $$ = node;
        }
    | TYPED_INT_LITERAL { $$ = $1; }
    | USER_DEFINED_LITERAL { $$ = $1; }
    | FLOAT_LITERAL { $$ = mla_ast_literal_float($1); }
    | DOUBLE_LITERAL { $$ = mla_ast_literal_double($1); }
    | STRING_LITERAL { $$ = mla_ast_literal_string($1); }
    | TRUE_LIT { $$ = mla_ast_literal_bool(1); }
    | FALSE_LIT { $$ = mla_ast_literal_bool(0); }
    | FORMAT LPAREN STRING_LITERAL RPAREN
        { $$ = mla_ast_format_expr($3, NULL, yylineno); }
    | FORMAT LPAREN STRING_LITERAL COMMA format_argument_list RPAREN
        { $$ = mla_ast_format_expr($3, $5, yylineno); }
    | IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_simple(strdup(callee.c_str()),
                                              NULL, NULL, yylineno);
        }
    | IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN argument_list RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_from_list(strdup(callee.c_str()),
                                                 $8, yylineno);
        }
    | module_path
        { $$ = create_enum_or_ident_from_path($1, yylineno); }
    | LPAREN expression RPAREN { $$ = $2; }
    | match_expression { $$ = $1; }
    | list_literal { $$ = $1; }
    | map_literal { $$ = $1; }
    | PIPE_PIPE LBRACE RBRACE
        { $$ = create_closure(NULL); }
    | PIPE_PIPE LBRACE statement_list RBRACE
        { $$ = create_closure($3); }
    | PIPE closure_parameters PIPE LBRACE RBRACE
        { $$ = create_closure_with_params($2, NULL); }
    | PIPE closure_parameters PIPE LBRACE statement_list RBRACE
        { $$ = create_closure_with_params($2, $5); }
    | fold_expression { $$ = $1; }
    | SIZEOF LPAREN type RPAREN
        { $$ = mla_ast_sizeof_type_expression($3, yylineno); }
    | SIZEOF LPAREN expression RPAREN
        { $$ = mla_ast_sizeof_value_expression($3, yylineno); }
    | CEXPR LPAREN expression RPAREN
        { $$ = mla_ast_cexpr_expression($3, yylineno); }
    | asm_expression { $$ = $1; }
    | OBJECT LBRACE struct_field_init_list RBRACE
        {
            auto* lit = static_cast<StructLiteralNode*>(
                mla_ast_struct_literal(strdup(""), NULL, $3, yylineno));
            $$ = materialize_anonymous_object_literal(lit, yylineno);
        }
    ;

builder_clause
    : IDENTIFIER LBRACE builder_clause_value RBRACE
        { $$ = create_builder_clause($1, $3, yylineno); }
    ;

builder_clause_value
    : expression { $$ = $1; }
    | LBRACE builder_clause_value_list RBRACE
        { $$ = make_builder_clause_tuple_value($2); }
    ;

builder_clause_value_list
    : expression
        { $$ = mla_ast_list_element_list(materialize_builder_expression(static_cast<ExpressionNode*>($1), yylineno)); }
    | builder_clause_value_list COMMA expression
        { $$ = mla_ast_list_element_list_add($1, materialize_builder_expression(static_cast<ExpressionNode*>($3), yylineno)); }
    ;

/* Struct literal: StructName { field: value, ... } */
struct_literal
    : IDENTIFIER LBRACE struct_field_init_list RBRACE
        { $$ = mla_ast_struct_literal($1, NULL, $3, yylineno); }
    | IDENTIFIER GENERIC_LT type_list GT LBRACE struct_field_init_list RBRACE
        { $$ = mla_ast_struct_literal($1, $3, $6, yylineno); }
    | module_path COLONCOLON IDENTIFIER LBRACE struct_field_init_list RBRACE
        { $$ = mla_ast_struct_literal(join_module_path($1, $3), NULL, $5, yylineno); }
    | module_path COLONCOLON IDENTIFIER GENERIC_LT type_list GT LBRACE struct_field_init_list RBRACE
        { $$ = mla_ast_struct_literal(join_module_path($1, $3), $5, $8, yylineno); }
    ;

field_path
    : IDENTIFIER { $$ = $1; }
    | field_path DOT IDENTIFIER { $$ = join_field_path($1, $3); }
    ;

struct_field_init_list
    : /* empty */ { $$ = NULL; }
    | field_path COLON_BLOCK map_entries RBRACE
        { $$ = mla_ast_struct_field_init_list($1, mla_ast_map_literal($3)); }
    | field_path COLON_BLOCK RBRACE
        { $$ = mla_ast_struct_field_init_list($1, mla_ast_map_literal(NULL)); }
    | field_path COLON expression
        { $$ = mla_ast_struct_field_init_list($1, $3); }
    | struct_field_init_list COMMA field_path COLON_BLOCK map_entries RBRACE
        { $$ = mla_ast_struct_field_init_list_add($1, $3, mla_ast_map_literal($5)); }
    | struct_field_init_list COMMA field_path COLON_BLOCK RBRACE
        { $$ = mla_ast_struct_field_init_list_add($1, $3, mla_ast_map_literal(NULL)); }
    | struct_field_init_list COMMA field_path COLON expression
        { $$ = mla_ast_struct_field_init_list_add($1, $3, $5); }
    ;

postfix_expression
    : primary_expression { $$ = $1; }
    | postfix_expression LPAREN RPAREN
        {
            auto* call = new CallableInvokeNode(
                static_cast<ExpressionNode*>($1));
            call->line = yylineno;
            $$ = call;
        }
    | postfix_expression LPAREN argument_list RPAREN
        {
            auto* call = new CallableInvokeNode(
                static_cast<ExpressionNode*>($1));
            if($3)
                call->arguments = static_cast<ArgumentListNode*>($3)->args;
            call->line = yylineno;
            $$ = call;
        }
    | postfix_expression DOT IDENTIFIER { $$ = mla_ast_field_access_expr($1, $3, yylineno); }
    | postfix_expression DOT IDENTIFIER LPAREN RPAREN
        { $$ = mla_ast_method_call_expr($1, $3, NULL, yylineno); }
    | postfix_expression DOT IDENTIFIER LPAREN argument_list RPAREN
        { $$ = mla_ast_method_call_expr($1, $3, $5, yylineno); }
    | postfix_expression DOT INT_LITERAL { $$ = mla_ast_tuple_access($1, $3, yylineno); }
    | postfix_expression LBRACKET expression RBRACKET
        { $$ = mla_ast_index_expression($1, $3, yylineno); }
    | postfix_expression PLUS_PLUS { $$ = mla_ast_update_expression(UPDATE_INCREMENT, UPDATE_POSTFIX, $1, yylineno); }
    | postfix_expression MINUS_MINUS { $$ = mla_ast_update_expression(UPDATE_DECREMENT, UPDATE_POSTFIX, $1, yylineno); }
    ;

function_call
    : module_path LPAREN RPAREN
        { $$ = mla_ast_function_call_simple($1, NULL, NULL, yylineno); }
    | module_path LPAREN argument_list RPAREN
        { $$ = mla_ast_function_call_from_list($1, $3, yylineno); }
    | IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_simple(strdup(callee.c_str()),
                                              NULL, NULL, yylineno);
        }
    | IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN argument_list RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_from_list(strdup(callee.c_str()),
                                                 $8, yylineno);
        }
    | module_path GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_simple(strdup(callee.c_str()),
                                              NULL, NULL, yylineno);
        }
    | module_path GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN argument_list RPAREN
        {
            std::string callee = std::string($1) + "<" +
                                 static_cast<TypeListNode*>($3)->toString() +
                                 ">::" + $6;
            $$ = mla_ast_function_call_from_list(strdup(callee.c_str()),
                                                 $8, yylineno);
        }
    /* `a::B<T>::f(...)` at the start of an expression: after `a::B` with a
       GENERIC_LT lookahead the parser shifts into the generic struct literal
       `a::B<T> { ... }`, so the call needs the same prefix to stay viable. */
    | module_path COLONCOLON IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN RPAREN
        {
            std::string callee = std::string(join_module_path($1, $3)) + "<" +
                                 static_cast<TypeListNode*>($5)->toString() +
                                 ">::" + $8;
            $$ = mla_ast_function_call_simple(strdup(callee.c_str()),
                                              NULL, NULL, yylineno);
        }
    | module_path COLONCOLON IDENTIFIER GENERIC_LT type_list GT COLONCOLON IDENTIFIER LPAREN argument_list RPAREN
        {
            std::string callee = std::string(join_module_path($1, $3)) + "<" +
                                 static_cast<TypeListNode*>($5)->toString() +
                                 ">::" + $8;
            $$ = mla_ast_function_call_from_list(strdup(callee.c_str()),
                                                 $10, yylineno);
        }
    | IDENTIFIER GENERIC_LT type_list GT LPAREN RPAREN
        {
            if(strcmp($1, "add") == 0)
                $$ = create_builder_root(builder_type_hint_from_type_args($3), NULL, yylineno);
            else if(strcmp($1, "ptr_from_address") == 0)
            {
                if(static_cast<TypeListNode*>($3)->types.size() != 1) yyerror("ptr_from_address requires exactly one element type");
                std::string name = std::string($1) + "<" + static_cast<TypeListNode*>($3)->toString() + ">";
                $$ = mla_ast_function_call_simple(strdup(name.c_str()), NULL, NULL, yylineno);
            }
            else
                $$ = mla_ast_result_constructor($1, $3, NULL, yylineno);
        }
    | IDENTIFIER GENERIC_LT type_list GT LPAREN builder_arg_list RPAREN
        {
            if(strcmp($1, "add") == 0)
                $$ = create_builder_root(builder_type_hint_from_type_args($3), $6, yylineno);
            else
            {
                parseHadError = true;
                const std::string msg =
                    "generic calls with builder clauses are only supported for add<...>(...)";
                fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile,
                        yylineno, yycolumn_token > 0 ? yycolumn_token : 1,
                        mlang::diag::format_message_with_code("MLANG-E1014", msg)
                            .c_str());
                $$ = mla_ast_result_constructor($1, $3, NULL, yylineno);
            }
        }
    | IDENTIFIER GENERIC_LT type_list GT LPAREN argument_list RPAREN
        {
            if(strcmp($1, "add") == 0)
                $$ = create_builder_root(builder_type_hint_from_type_args($3), $6, yylineno);
            else if(strcmp($1, "ptr_from_address") == 0)
            {
                if(static_cast<TypeListNode*>($3)->types.size() != 1) yyerror("ptr_from_address requires exactly one element type");
                std::string name = std::string($1) + "<" + static_cast<TypeListNode*>($3)->toString() + ">";
                $$ = mla_ast_function_call_from_list(strdup(name.c_str()), $6, yylineno);
            }
            else
                $$ = mla_ast_result_constructor($1, $3, $6, yylineno);
        }
    ;

builder_arg_list
    : builder_arg { $$ = create_builder_arg_list($1); }
    | builder_arg_list COMMA builder_arg
        { $$ = add_builder_arg($1, $3); }
    ;

builder_arg
    : builder_clause { $$ = $1; }
    | function_call { $$ = $1; }
    ;

cast_expression
    : CAST_INT expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_I32, $2); }
    | BIT LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_BIT, $3); }
    | CAST_FLOAT expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_FLOAT, $2); }
    | CAST_DOUBLE expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_DOUBLE, $2); }
    | I8 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_I8, $3); }
    | I16 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_I16, $3); }
    | I32 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_I32, $3); }
    | I64 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_I64, $3); }
    | U8 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_U8, $3); }
    | U16 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_U16, $3); }
    | U32 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_U32, $3); }
    | U64 LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_U64, $3); }
    | FLOAT LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_FLOAT, $3); }
    | DOUBLE LPAREN expression RPAREN { $$ = mla_ast_cast_expression(TypeNode::TYPE_DOUBLE, $3); }
    | NARROW_CAST GENERIC_LT type GT LPAREN expression RPAREN
        { $$ = mla_ast_narrow_cast_expression($3, $6, yylineno); }
    ;

list_literal
    : LBRACKET list_elements RBRACKET { $$ = mla_ast_list_literal($2); }
    | LBRACKET RBRACKET { $$ = mla_ast_list_literal(NULL); }
    | LBRACKET expression SEMICOLON expression RBRACKET
        { $$ = mla_ast_array_fill($2, $4); }   /* [val; N] fill literal */
    /* vec![...] macro forms — same semantics as list literals */
    | VEC_MACRO LBRACKET list_elements RBRACKET { $$ = mla_ast_list_literal($3); }
    | VEC_MACRO LBRACKET RBRACKET               { $$ = mla_ast_list_literal(NULL); }
    | VEC_MACRO LBRACKET expression SEMICOLON expression RBRACKET
        { $$ = mla_ast_array_fill($3, $5); }   /* vec![val; N] fill macro */
    ;

list_elements
    : expression { $$ = mla_ast_list_element_list($1); }
    | list_elements COMMA expression { $$ = mla_ast_list_element_list_add($1, $3); }
    ;

brace_array_initializer
    : LBRACE brace_array_elements RBRACE
        { $$ = mla_ast_list_literal($2); }
    | LBRACE RBRACE
        { $$ = mla_ast_list_literal(NULL); }
    ;

brace_array_elements
    : brace_array_element
        { $$ = mla_ast_list_element_list($1); }
    | brace_array_elements COMMA brace_array_element
        { $$ = mla_ast_list_element_list_add($1, $3); }
    ;

brace_array_element
    : expression
        { $$ = $1; }
    | brace_array_initializer
        { $$ = $1; }
    ;

map_literal
    : LBRACE map_entries RBRACE { $$ = mla_ast_map_literal($2); }
    | LBRACE RBRACE { $$ = mla_ast_map_literal(NULL); }
    ;

map_entries
    : map_entry { $$ = mla_ast_map_entry_list_create($1); }
    | map_entries COMMA map_entry { $$ = mla_ast_map_entry_list_add($1, $3); }
    ;

map_entry
    : expression COLON expression { $$ = mla_ast_map_entry($1, $3); }
    ;

index_expression
    : primary_expression LBRACKET expression RBRACKET { $$ = mla_ast_index_expression($1, $3, yylineno); }
    ;

tuple_literal
    : LPAREN tuple_elements RPAREN { $$ = mla_ast_tuple_literal($2); }
    ;

tuple_elements
    : expression COMMA expression {
        ASTNode* list = mla_ast_list_element_list($1);
        $$ = mla_ast_list_element_list_add(list, $3);
    }
    | tuple_elements COMMA expression { $$ = mla_ast_list_element_list_add($1, $3); }
    ;

map_iterator
    : primary_expression KEYS_METHOD { $$ = mla_ast_map_keys_iterator($1, yylineno); }
    | primary_expression VALUES_METHOD { $$ = mla_ast_map_values_iterator($1, yylineno); }
    | primary_expression ENTRIES_METHOD { $$ = mla_ast_map_entries_iterator($1, yylineno); }
    ;

%%

static bool is_reserved_type_keyword(const char* s)
{
    if(!s || !*s)
        return false;
    return strcmp(s, "void") == 0 || strcmp(s, "bool") == 0 ||
           strcmp(s, "f32") == 0 ||
           strcmp(s, "f64") == 0 ||
           strcmp(s, "str8") == 0 || strcmp(s, "str16") == 0 ||
           strcmp(s, "list") == 0 || strcmp(s, "map") == 0 ||
           strcmp(s, "tuple") == 0 || strcmp(s, "i8") == 0 ||
           strcmp(s, "i16") == 0 || strcmp(s, "i32") == 0 ||
           strcmp(s, "i64") == 0 || strcmp(s, "u8") == 0 ||
           strcmp(s, "u16") == 0 || strcmp(s, "u32") == 0 ||
           strcmp(s, "u64") == 0 || strcmp(s, "ptr") == 0;
}

void yyerror(const char* s) {
    parseHadError = true;
    int col = yycolumn_token > 0 ? yycolumn_token : 1;
    auto report = [](int line, int column, const std::string& message) {
        if(!mlang::diag::capture_parser_diagnostic(line, column, message))
            fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line,
                    column, message.c_str());
    };
    if(mlaBranchHintPending != 0 ||
       (yytext && (strcmp(yytext, "likely") == 0 ||
                   strcmp(yytext, "unlikely") == 0)))
    {
        const char* hint = mlaBranchHintPending == 2 ? "unlikely" : "likely";
        const std::string msg = "'" + std::string(hint) +
            "' must appear immediately before an if, let, or var statement";
        const int hintLine = mlaBranchHintLine > 0 ? mlaBranchHintLine : yylineno;
        const int hintCol = mlaBranchHintColumn > 0 ? mlaBranchHintColumn : col;
        report(hintLine, hintCol,
               mlang::diag::format_message_with_code("MLANG-E1018", msg));
        mlaBranchHintPending = 0;
        mlaBranchHintLine = 0;
        mlaBranchHintColumn = 0;
        return;
    }
    if(is_reserved_type_keyword(yytext))
    {
        const std::string msg =
            "expected identifier, found keyword '" + std::string(yytext) + "'";
        report(yylineno, col,
               mlang::diag::format_message_with_code("MLANG-E1001", msg));
        return;
    }
    if(s && strstr(s, "syntax error") != NULL)
    {
        if(yytext && strcmp(yytext, ")") == 0)
        {
            const std::string msg = "syntax error (parse phase): unexpected ')'";
            report(yylineno, col,
                   mlang::diag::format_message_with_code("MLANG-E1002", msg));
            return;
        }
        if(yytext && strcmp(yytext, "]") == 0)
        {
            const std::string msg = "syntax error (parse phase): unexpected ']'";
            report(yylineno, col,
                   mlang::diag::format_message_with_code("MLANG-E1003", msg));
            return;
        }
        if(yytext && strcmp(yytext, ";") == 0)
        {
            const std::string msg =
                "syntax error: possible missing closing ')' before ';'";
            report(yylineno, col,
                   mlang::diag::format_message_with_code("MLANG-E1004", msg));
            return;
        }
        if(yytext && strcmp(yytext, "}") == 0)
        {
            const std::string msg =
                "syntax error: possible missing closing ')' before '}'";
            report(yylineno, col,
                   mlang::diag::format_message_with_code("MLANG-E1005", msg));
            return;
        }
        if(!yytext || yytext[0] == '\0')
        {
            const std::string msg =
                "syntax error: unexpected end of file (possible missing ')' )";
            report(yylineno, col,
                   mlang::diag::format_message_with_code("MLANG-E1006", msg));
            return;
        }
        if(yytext && strcmp(yytext, ",") == 0)
        {
            const std::string msg =
                "syntax error: unexpected ',' (possible missing expression before or after ',')";
            report(yylineno, col,
                   mlang::diag::format_message_with_code("MLANG-E1007", msg));
            return;
        }
        if(yytext && strcmp(yytext, ":") == 0)
        {
            report_colon_semicolon_typo(yylineno, col);
            return;
        }
    }
    const std::string msg = s ? std::string(s) : std::string("syntax error");
    report(yylineno, col,
           mlang::diag::format_message_with_code("MLANG-E1999", msg));
}
