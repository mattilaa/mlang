%{
#include "parser.hpp"
#include "diagnostics.h"
#include "ast.h"
#include "literal_operators.h"
#include <string.h>
#include <cctype>
#include <cstdlib>
#include <string>
#include <cerrno>
#include <cmath>
#include <cstdint>

extern bool parseHadError;
extern const char* g_sourceFile;
int mlaBranchHintPending = 0;
int mlaBranchHintLine = 0;
int mlaBranchHintColumn = 0;
int mlaDeclarationBranchPrediction = 0;
static int mlaStringStartLine = 1;
static int mlaStringStartColumn = 1;

// Parse the type-suffix portion of a typed integer literal (e.g. "i64",
// "u8") into a TypeNode::TypeKind. Returns TYPE_VOID for unrecognized
// suffixes so the caller can decide how to fail. The pointer passed in
// must point at the leading 'i' or 'u'.
static int mla_lex_int_suffix_kind(const char* suffix)
{
    if(!suffix || (suffix[0] != 'i' && suffix[0] != 'u'))
        return TypeNode::TYPE_VOID;
    bool isUnsigned = (suffix[0] == 'u');
    int bits = std::atoi(suffix + 1);
    switch(bits)
    {
        case 8:  return isUnsigned ? TypeNode::TYPE_U8  : TypeNode::TYPE_I8;
        case 16: return isUnsigned ? TypeNode::TYPE_U16 : TypeNode::TYPE_I16;
        case 32: return isUnsigned ? TypeNode::TYPE_U32 : TypeNode::TYPE_I32;
        case 64: return isUnsigned ? TypeNode::TYPE_U64 : TypeNode::TYPE_I64;
        default: return TypeNode::TYPE_VOID;
    }
}

// Build a typed-integer-literal AST node from a parsed value plus the
// suffix start in yytext. Returns the node as a generic ASTNode* so the
// parser's <ast> yylval slot can hold it.
static ASTNode* mla_lex_make_typed_int(int64_t value, const char* suffix)
{
    auto* node = new IntLiteralNode(value);
    int kind = mla_lex_int_suffix_kind(suffix);
    if(kind != TypeNode::TYPE_VOID)
        node->explicitType = static_cast<TypeNode::TypeKind>(kind);
    return node;
}

static void mla_lex_literal_error(const char* message)
{
    parseHadError = true;
    const auto formatted = mlang::diag::format_message_with_code("MLANG-E1019", message);
    const int line = yylloc.first_line;
    const int column = yylloc.first_column;
    if(!mlang::diag::capture_parser_diagnostic(line, column, formatted))
        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile, line, column, formatted.c_str());
}

static ASTNode* mla_lex_user_literal(ExpressionNode* value, const char* suffix,
                                     TypeNode::TypeKind kind)
{
    auto* call = new FunctionCallNode(mlang::literals::operatorName(suffix, kind));
    call->arguments.push_back(value);
    call->line = value->line = yylloc.first_line;
    call->col = value->col = yylloc.first_column;
    call->file = value->file = g_sourceFile;
    return call;
}

static ASTNode* mla_lex_user_integer(const char* text, int base)
{
    const char* suffix = strchr(text, '_');
    errno = 0;
    const uint64_t value = strtoull(text, nullptr, base);
    if(errno == ERANGE)
        mla_lex_literal_error("integer user-defined literal is out of range for u64");
    int64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    auto* literal = new IntLiteralNode(bits);
    literal->explicitType = TypeNode::TYPE_U64;
    return mla_lex_user_literal(literal, suffix, TypeNode::TYPE_U64);
}

static ASTNode* mla_lex_user_float(const char* text)
{
    const char* suffix = strchr(text, '_');
    errno = 0;
    const double value = strtod(text, nullptr);
    if(!std::isfinite(value) || (errno == ERANGE && value == 0.0))
        mla_lex_literal_error("floating-point user-defined literal is out of range for f64");
    return mla_lex_user_literal(new DoubleLiteralNode(value), suffix, TypeNode::TYPE_DOUBLE);
}

static void mla_lex_append_byte(char byte)
{
    size_t old_len = yylval.sval ? strlen(yylval.sval) : 0;
    yylval.sval = (char*)realloc(yylval.sval, old_len + 2);
    yylval.sval[old_len] = byte;
    yylval.sval[old_len + 1] = '\0';
}

static int mla_lex_hex_value(char ch)
{
    if(ch >= '0' && ch <= '9')
        return ch - '0';
    if(ch >= 'a' && ch <= 'f')
        return ch - 'a' + 10;
    if(ch >= 'A' && ch <= 'F')
        return ch - 'A' + 10;
    return 0;
}

int yycolumn = 1;       // current column (end of last-consumed token)
int yycolumn_token = 1; // column at start of the current token

#define YY_USER_ACTION                          \
    yycolumn_token = yycolumn;                  \
    yylloc.first_line = yylineno;               \
    yylloc.first_column = yycolumn;             \
    for(int _yci = 0; _yci < yyleng; _yci++) { \
        if(yytext[_yci] == '\n') {              \
            yycolumn = 1;                      \
            --yylloc.first_line;               \
        }                                      \
        else                     yycolumn++;    \
    }                                          \
    yylloc.last_line = yylineno;                \
    yylloc.last_column = yycolumn - 1;

static int yyinput(void);
static void yyunput(int, char*);
static int generic_depth = 0;
static bool constraint_context = false;
static int switch_case_header_depth = 0;

static int is_generic_struct_literal_start()
{
    std::string buf;
    buf.reserve(64);
    bool saw_gt = false;
    bool saw_generic_tail = false;
    int limit = 256;
    int c = 0;

    while(limit-- > 0 && (c = yyinput()) != 0)
    {
        buf.push_back((char)c);
        if(c == '\n' || c == ';')
            break;
        if(c == '>')
        {
            saw_gt = true;
            break;
        }
        if(c == '&')
        {
            // References are valid at the start of a type argument, including
            // nested &mut references. Boolean/bitwise expressions are not types.
            std::string prefix = buf.substr(0, buf.size() - 1);
            const bool adjacentAmp = !prefix.empty() && prefix.back() == '&';
            const size_t last = prefix.find_last_not_of(" \t\r\n");
            bool referencePrefix = last == std::string::npos || prefix[last] == '<' ||
                                   prefix[last] == ',' || prefix[last] == '&';
            if(last != std::string::npos && last >= 3 && prefix.substr(last - 3, 4) == "&mut")
                referencePrefix = true;
            if(adjacentAmp || !referencePrefix) break;
        }
        if(!(std::isalnum(c) || c == '_' || c == ',' || c == ':' ||
             std::isspace(c) || c == '<' || c == '+' || c == '&' ||
             (constraint_context && (c == '*' || c == '[' || c == ']'))))
        {
            break;
        }
    }

    if(saw_gt)
    {
        while(limit-- > 0 && (c = yyinput()) != 0)
        {
            buf.push_back((char)c);
            if(std::isspace(c))
                continue;
            if(c == '{' || c == '(' || c == ')' || c == ',' || c == ';' ||
               c == '=' || c == ':' || c == '.' || c == ']' || c == '>' ||
               c == '|' || c == '&' || c == '!' || c == '?' || constraint_context)
            {
                saw_generic_tail = true;
            }
            break;
        }
    }

    for(int i = (int)buf.size() - 1; i >= 0; --i)
        unput(buf[(size_t)i]);

    return (saw_gt && saw_generic_tail) ? 1 : 0;
}

static int is_try_question_context()
{
    std::string buf;
    buf.reserve(16);
    int c = 0;

    while((c = yyinput()) != 0)
    {
        buf.push_back((char)c);
        if(c == ' ' || c == '\t' || c == '\n' || c == '\r')
            continue;
        break;
    }

    for(int i = (int)buf.size() - 1; i >= 0; --i)
        yyunput(buf[(size_t)i], yytext);

    if(c == 0 || c == ';' || c == ')' || c == ']' || c == '}' || c == ',' ||
       c == ':')
    {
        return 1;
    }
    return 0;
}

static int mla_lex_peek_branch_declaration()
{
    std::string consumed;
    std::string word;
    int c = 0;
    while((c = yyinput()) != 0)
    {
        consumed.push_back(static_cast<char>(c));
        if(std::isspace(static_cast<unsigned char>(c)))
            continue;
        if(c == '/')
        {
            int next = yyinput();
            if(next == 0)
                break;
            consumed.push_back(static_cast<char>(next));
            if(next == '/')
            {
                while((c = yyinput()) != 0)
                {
                    consumed.push_back(static_cast<char>(c));
                    if(c == '\n')
                        break;
                }
                continue;
            }
            if(next == '*')
            {
                int previous = 0;
                while((c = yyinput()) != 0)
                {
                    consumed.push_back(static_cast<char>(c));
                    if(previous == '*' && c == '/')
                        break;
                    previous = c;
                }
                continue;
            }
            break;
        }
        if(std::isalpha(static_cast<unsigned char>(c)) || c == '_')
        {
            word.push_back(static_cast<char>(c));
            while((c = yyinput()) != 0)
            {
                consumed.push_back(static_cast<char>(c));
                if(!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
                    break;
                word.push_back(static_cast<char>(c));
            }
        }
        break;
    }

    for(int i = static_cast<int>(consumed.size()) - 1; i >= 0; --i)
        yyunput(consumed[static_cast<size_t>(i)], yytext);

    return word == "let" || word == "var";
}
%}

%option noyywrap
%option yylineno

%x COMMENT
%x STRING_

EXPONENT [eE][+-]?[0-9]+
REAL ([0-9]+\.[0-9]+({EXPONENT})?|([0-9]+(\.[0-9]*)?|\.[0-9]+){EXPONENT})

%%
[ \t\n]+        { /* Ignore whitespace */ }
(\302\240)+     { /* Ignore UTF-8 non-breaking spaces (U+00A0) */ }
"//".*          { /* Ignore single-line comments */ }
"/*"            { BEGIN(COMMENT); }
<COMMENT>{
    "*/"        { BEGIN(INITIAL); }
    [^*\n]+     { /* Ignore anything that's not a '*' */ }
    "*"         { /* Ignore '*'s that aren't followed by '/' */ }
    \n          { /* Ignore newlines */ }
}
\"              { mlaStringStartLine = yylloc.first_line; mlaStringStartColumn = yylloc.first_column; yylval.sval = strdup(""); BEGIN(STRING_); }
<STRING_>{
    \"_[a-zA-Z0-9_]+ {
                  char* contents = yylval.sval;
                  yylloc.first_line = mlaStringStartLine;
                  yylloc.first_column = mlaStringStartColumn;
                  yylval.ast = mla_lex_user_literal(new StringLiteralNode(contents), yytext + 1, TypeNode::TYPE_STR8);
                  free(contents);
                  BEGIN(INITIAL);
                  return USER_DEFINED_LITERAL;
                }
    \"          { BEGIN(INITIAL); return STRING_LITERAL; }
    \\x[0-9a-fA-F]{2} {
                  int value = (mla_lex_hex_value(yytext[2]) << 4) |
                              mla_lex_hex_value(yytext[3]);
                  mla_lex_append_byte(static_cast<char>(value));
                }
    \\n         { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\n"); }
    \\t         { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\t"); }
    \\r         { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\r"); }
    \\\"        { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\""); }
    \\\\        { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\\"); }
    \\0         { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\0"); }
    \n          { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + 2);
                  strcat(yylval.sval, "\n"); }
    [^\\\n\"]+  { yylval.sval = (char*)realloc(yylval.sval, strlen(yylval.sval) + strlen(yytext) + 1);
                  strcat(yylval.sval, yytext); }
}
"pub"           { return PUB; }
"extern"        { return EXTERN; }
"static"        { return STATIC; }
"cexpr"         { return CEXPR; }
"ceval"         { return CEVAL; }
"cinit"         { return CINIT; }
"generic"       { return GENERIC; }
"fn"            { constraint_context = false; return FUNCTION; }
"concept"       { constraint_context = true; return CONCEPT; }
"req"           { constraint_context = true; return REQ; }
"requires"      {
                    parseHadError = true;
                    const auto message = mlang::diag::format_message_with_code(
                        "MLANG-E1020", "'requires' was removed; use 'where' for boolean constraints and 'req(...) { ... }' for structural expressions");
                    if(!mlang::diag::capture_parser_diagnostic(
                           yylloc.first_line, yylloc.first_column, message))
                        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile,
                                yylloc.first_line, yylloc.first_column, message.c_str());
                }
"where"         { constraint_context = true; return WHERE; }
"typename"      { return TYPENAME; }
"noexcept"      { return NOEXCEPT; }
"operator"[ \t\r\n]*\"\"[ \t\r\n]*[a-zA-Z_][a-zA-Z0-9_]* {
                  const char* suffix = strrchr(yytext, '"') + 1;
                  while(*suffix && std::isspace(static_cast<unsigned char>(*suffix))) ++suffix;
                  yylval.sval = strdup(suffix);
                  return LITERAL_OPERATOR_NAME;
                }
"impl"          { return IMPL; }
"trait"         { return TRAIT; }
"dyn"           { return DYN; }
"return"        { return RETURN; }
"likely"        { mlaBranchHintPending = 1; mlaBranchHintLine = yylineno; mlaBranchHintColumn = yycolumn_token; if(mla_lex_peek_branch_declaration()) { mlaDeclarationBranchPrediction = 1; mlaBranchHintPending = 0; mlaBranchHintLine = 0; mlaBranchHintColumn = 0; } else return LIKELY; }
"unlikely"      { mlaBranchHintPending = 2; mlaBranchHintLine = yylineno; mlaBranchHintColumn = yycolumn_token; if(mla_lex_peek_branch_declaration()) { mlaDeclarationBranchPrediction = 2; mlaBranchHintPending = 0; mlaBranchHintLine = 0; mlaBranchHintColumn = 0; } else return UNLIKELY; }
"if"            { mlaBranchHintPending = 0; mlaBranchHintLine = 0; mlaBranchHintColumn = 0; return IF; }
"else"          { return ELSE; }
"try"           { return TRY; }
"catch"         { return CATCH; }
"throw"         { return THROW; }
"match"         { return MATCH; }
"switch"        { return SWITCH; }
"case"          { switch_case_header_depth = 1; return CASE; }
"default"       { switch_case_header_depth = 1; return DEFAULT; }
"enum"          { return ENUM; }
"for"           { return FOR; }
"while"         { return WHILE; }
"unsafe"        { return UNSAFE; }
"size_of"       { return SIZEOF; }
"asm"           { return ASM; }
"volatile"      { return VOLATILE; }
"in"            { return IN; }
"break"         { return BREAK; }
"continue"      { return CONTINUE; }
"mod"           { return MOD; }
"namespace"     { return NAMESPACE; }
"use"           { return USE; }
"as"            { return AS; }
"alias"         { return ALIAS; }
"type"          { return TYPE_KW; }
"object"        { return OBJECT; }
"let"           { mlaBranchHintPending = 0; mlaBranchHintLine = 0; mlaBranchHintColumn = 0; return LET; }
"var"           { mlaBranchHintPending = 0; mlaBranchHintLine = 0; mlaBranchHintColumn = 0; return VAR; }
"void"          { return VOID; }
"bool"          { return BOOL; }
"bit"           { return BIT; }
"true"          { return TRUE_LIT; }
"false"         { return FALSE_LIT; }
"f32"           { return FLOAT; }
"f64"           { return DOUBLE; }
"str8"          { return STR8; }
"str16"         { return STR16; }
"array"         { return ARRAY; }
"fixedarray"    { return FIXEDARRAY; }
"multiarray"    { return MULTIARRAY; }
"mutmultiarray" { return MUTMULTIARRAY; }
"list"          { return LIST; }
"map"           { return MAP; }
"tuple"         { return TUPLE; }
"ptr"           { return PTR; }
"struct"        { return STRUCT; }
"field"         { return FIELD; }
"i8"            { return I8; }
"i16"           { return I16; }
"i32"           { return I32; }
"i64"           { return I64; }
"u8"            { return U8; }
"u16"           { return U16; }
"u32"           { return U32; }
"u64"           { return U64; }
"narrow_cast"   { return NARROW_CAST; }
"println!"      { return PRINTLN; }
"print!"        { return PRINT; }
"eprintln!"     { return EPRINTLN; }
"eprint!"       { return EPRINT; }
"debug!"        { return DEBUGPRINT; }
"debug_json!"   { return DEBUGJSONPRINT; }
"format!"       { return FORMAT; }
"assert_eq!"    { return ASSERT_EQ; }
"assert!"       { return ASSERT; }
"windows!"      { return WINDOWS_MACRO; }
"posix!"        { return POSIX_MACRO; }
"linux!"        { return LINUX_MACRO; }
"macos!"        { return MACOS_MACRO; }
"x64!"          { return X64_MACRO; }
"aarch64!"      { return AARCH64_MACRO; }
"static_assert!" { return STATIC_ASSERT; }
"is_constructible" { return IS_CONSTRUCTIBLE; }
"vec!"          { return VEC_MACRO; }
"#[derive(Debug)]"    { return DERIVE_DEBUG; }
"#[derive(Json)]"     { return DERIVE_JSON; }
"#[test]"             { return TEST_ATTR; }
"#[fixture]"          { return FIXTURE_ATTR; }
"@property"           { return PROPERTY_ATTR; }
"#[x86-64]"          { return X86_64_ATTR; }
"#[aarch64]"         { return AARCH64_ATTR; }
"#[align("[0-9]+")]" {
    unsigned long long alignment = strtoull(yytext + 8, nullptr, 10);
    yylval.ival = alignment > (1ULL << 29) ? 0 : alignment;
    return ALIGN_ATTR;
}
"#[inline(always)]"   { return INLINE_ALWAYS_ATTR; }
"#[inline(never)]"    { return INLINE_NEVER_ATTR; }
"#[inline]"           { return INLINE_ATTR; }
"i32("          { return CAST_INT; }
"f32("          { return CAST_FLOAT; }
"f64("          { return CAST_DOUBLE; }
"->"            { return ARROW; }
"=>"            { return FAT_ARROW; }
":"[[:space:]]*"{"     {
                  if(switch_case_header_depth > 0) {
                      switch_case_header_depth = 0;
                      yyless(1);
                      return COLON;
                  }
                  return COLON_BLOCK;
                }
"+"[[:space:]]*"..."   { return PLUS_ELLIPSIS; }
"*"[[:space:]]*[a-zA-Z_][a-zA-Z0-9_]*[[:space:]]*"=" {
                  const char* p = yytext + 1;
                  while(*p && isspace(static_cast<unsigned char>(*p)))
                      ++p;
                  const char* start = p;
                  while(*p && (isalnum(static_cast<unsigned char>(*p)) || *p == '_'))
                      ++p;
                  size_t len = static_cast<size_t>(p - start);
                  yylval.sval = (char*)malloc(len + 1);
                  memcpy(yylval.sval, start, len);
                  yylval.sval[len] = '\0';
                  return DEREF_ASSIGN_IDENT;
                }
"*"[[:space:]]*"..."   { return MULTIPLY_ELLIPSIS; }
"&&"[[:space:]]*"..."  { return AMP_AMP_ELLIPSIS; }
"||"[[:space:]]*"..."  { return PIPE_PIPE_ELLIPSIS; }
","[[:space:]]*"..."   { return COMMA_ELLIPSIS; }
"..."           { return ELLIPSIS; }
"?"             { return is_try_question_context() ? TRY_QUESTION : QUESTION; }
"..="           { return DOTDOTEQ; }
".."            { return DOTDOT; }
"::"            { return COLONCOLON; }
"."             { return DOT; }
".keys()"       { return KEYS_METHOD; }
".values()"     { return VALUES_METHOD; }
".entries()"    { return ENTRIES_METHOD; }
".iter()"       { return ITER_METHOD; }
".into_iter()"  { return INTO_ITER_METHOD; }
".iter().enumerate()"      { return ITER_ENUMERATE_METHOD; }
".into_iter().enumerate()" { return INTO_ITER_ENUMERATE_METHOD; }
".enumerate()"  { return ENUMERATE_METHOD; }
"<"             {
                  if(is_generic_struct_literal_start()) {
                      generic_depth++;
                      return GENERIC_LT;
                  }
                  return LT;
                }
"<<"            { return SHL; }
">>="           { return SHR_ASSIGN; }
">>"            {
                  if(generic_depth > 0) {
                      generic_depth--;
                      yyless(1); /* return '>' now; second '>' stays for next token */
                      return GT;
                  }
                  return SHR;
                }
">"             {
                  if(generic_depth > 0) {
                      generic_depth--;
                  }
                  return GT;
                }
"<=>"           { return SPACESHIP; }
"<="            { return LE; }
">="            { return GE; }
"=="            { return EQ; }
"!="            { return NE; }
"!"             { return NOT; }
"~"             { return TILDE; }
":"             {
                  if(switch_case_header_depth > 0)
                      switch_case_header_depth = 0;
                  return COLON;
                }
";"             { constraint_context = false; return SEMICOLON; }
"{"             { return LBRACE; }
"}"             { return RBRACE; }
"("             { return LPAREN; }
")"             { return RPAREN; }
"["             { return LBRACKET; }
"]"             { return RBRACKET; }
"="             { return ASSIGN; }
","             { return COMMA; }
[a-zA-Z_][a-zA-Z0-9_]* { yylval.sval = strdup(yytext); return IDENTIFIER; }
0[xX][0-9a-fA-F]+_[a-zA-Z0-9_]+ {
                  yylval.ast = mla_lex_user_integer(yytext, 16); return USER_DEFINED_LITERAL;
                }
0[bB][01]+_[a-zA-Z0-9_]+ {
                  yylval.ast = mla_lex_user_integer(yytext + 2, 2); return USER_DEFINED_LITERAL;
                }
(([0-9]+\.[0-9]*|\.[0-9]+)([eE][+-]?[0-9]+)?|[0-9]+[eE][+-]?[0-9]+)_[a-zA-Z0-9_]+ {
                  yylval.ast = mla_lex_user_float(yytext); return USER_DEFINED_LITERAL;
                }
[0-9]+_[a-zA-Z0-9_]+ {
                  yylval.ast = mla_lex_user_integer(yytext, 10); return USER_DEFINED_LITERAL;
                }
{REAL}f { yylval.fval = strtof(yytext, nullptr); return FLOAT_LITERAL; }
{REAL}  { yylval.dval = strtod(yytext, nullptr); return DOUBLE_LITERAL; }
0[bB][01]+(i|u)(8|16|32|64) {
                  // Typed binary literal, e.g. 0b1010i64
                  const char* suffix = yytext + 2;
                  while(*suffix == '0' || *suffix == '1') suffix++;
                  int64_t value = strtoll(yytext + 2, NULL, 2);
                  yylval.ast = mla_lex_make_typed_int(value, suffix);
                  return TYPED_INT_LITERAL;
                }
0[xX][0-9a-fA-F]+(i|u)(8|16|32|64) {
                  // Typed hex literal, e.g. 0xFFi64. The suffix begins at
                  // the first 'i' or 'u' that isn't a hex digit; locate it
                  // by scanning past hex chars.
                  const char* suffix = yytext + 2;
                  while((*suffix >= '0' && *suffix <= '9') ||
                        (*suffix >= 'a' && *suffix <= 'f') ||
                        (*suffix >= 'A' && *suffix <= 'F'))
                      suffix++;
                  int64_t value = strtoll(yytext + 2, NULL, 16);
                  yylval.ast = mla_lex_make_typed_int(value, suffix);
                  return TYPED_INT_LITERAL;
                }
[0-9]+(i|u)(8|16|32|64) {
                  // Typed decimal literal, e.g. 3i64, 255u8.
                  const char* suffix = yytext;
                  while(*suffix >= '0' && *suffix <= '9') suffix++;
                  int64_t value = strtoll(yytext, NULL, 10);
                  yylval.ast = mla_lex_make_typed_int(value, suffix);
                  return TYPED_INT_LITERAL;
                }
0[bB][01]+      { yylval.ival = strtoll(yytext + 2, NULL, 2); return INT_LITERAL; }
0[xX][0-9a-fA-F]+ { yylval.ival = strtoll(yytext + 2, NULL, 16); return INT_LITERAL; }
[0-9]+          { yylval.ival = strtoll(yytext, NULL, 10); return INT_LITERAL; }
"++"            { return PLUS_PLUS; }
"--"            { return MINUS_MINUS; }
"+="            { return PLUS_ASSIGN; }
"-="            { return MINUS_ASSIGN; }
"*="            { return MULTIPLY_ASSIGN; }
"/="            { return DIVIDE_ASSIGN; }
"%="            { return MODULO_ASSIGN; }
"&="            { return AMP_ASSIGN; }
"|="            { return PIPE_ASSIGN; }
"^="            { return CARET_ASSIGN; }
"<<="           { return SHL_ASSIGN; }
"+"             { return PLUS; }
"-"             { return MINUS; }
"*"             { return MULTIPLY; }
"/"             { return DIVIDE; }
"%"             { return MODULO; }
"&mut"          { return AMP_MUT; }
"&&"            { return AMP_AMP; }
"&"             { return AMP; }
"^"             { return CARET; }
"||"            { return PIPE_PIPE; }
"|>"            { return PIPE_GT; }
"|"             { return PIPE; }
.               {
                    parseHadError = true;
                    const int col = yycolumn_token > 0 ? yycolumn_token : 1;
                    const std::string msg =
                        "unexpected character: '" + std::string(yytext) + "'";
                    const std::string formatted =
                        mlang::diag::format_message_with_code("MLANG-E1100", msg);
                    if(!mlang::diag::capture_parser_diagnostic(
                           yylineno, col, formatted))
                        fprintf(stderr, "%s:%d:%d: error: %s\n", g_sourceFile,
                                yylineno, col, formatted.c_str());
                }
%%

YY_BUFFER_STATE mlang_scan_bytes(const char* bytes, size_t len)
{
    return yy_scan_bytes(bytes, static_cast<yy_size_t>(len));
}

void mlang_delete_buffer(YY_BUFFER_STATE buffer)
{
    yy_delete_buffer(buffer);
}
