#pragma once
#include <memory>
#include <vector>
#include <string>
#include <iostream>
#include <map>
#include <unordered_set>
#include <functional>

#include <fmt/core.h>
#include <fmt/color.h>

#include "Nodes.hpp"
#include "BuiltinRuntimeFunctions.hpp"
#include "AbiClassifier.hpp"

#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Verifier.h>
#include <llvm/IR/Value.h>
#include "llvm/IR/Intrinsics.h"
#include <llvm/IR/Constants.h>
#include <llvm/Target/TargetMachine.h>
#include <llvm/Target/TargetOptions.h>
#include <llvm/Support/TargetSelect.h>
#include <llvm/MC/TargetRegistry.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/raw_ostream.h>
#include <llvm/IR/LegacyPassManager.h> 
#include <llvm/Support/CodeGen.h> 
#include "llvm/TargetParser/Host.h"
#include "llvm/TargetParser/Triple.h"

struct VarInfo
{
    llvm::AllocaInst* alloca = nullptr;
    bool isHeapAllocated = false;
    std::string langType = ""; // declared source type ("char", "bool"), "" means not tracked and it makes it fall back to LLVM Type
    llvm::GlobalVariable* global = nullptr; // top-level var (alloca is nullptr then)
    bool isPublic = false;

    llvm::Value* Ptr() const { return global ? static_cast<llvm::Value*>(global) : static_cast<llvm::Value*>(alloca); }
    llvm::Type* Type() const { return global ? global->getValueType() : alloca->getAllocatedType(); }
};

struct ArrayTypeInfo
{
    llvm::Type* elementType = nullptr;
    std::string elementTypeName;
    bool isDynamic = false;
    int fixedSize = 0;
};

struct ArrayInfo
{
    llvm::Type* elementType;
    bool isDynamic;
    int length; // fixed arrays (immutable element count)
    llvm::AllocaInst* lengthAlloca = nullptr; // dyn arrays (i32 alloca holding the current runtime count)
    std::string elementLangType = ""; // like VarInfo::langType but for array elements
};

struct PendingWriteBack
{
    llvm::AllocaInst* local; // the callee's local copy
    llvm::Value* outSlot; // address in the caller to copy it back to
};

struct FunctionInfo
{
    llvm::Function* function = nullptr;
	std::vector<std::shared_ptr<Node>> defaults; // parallel to ArgNameToks; nullptr = required
    std::vector<std::string> paramTypeNames;
    std::vector<bool> paramByRef;
    std::optional<ArrayTypeInfo> returnArrayInfo; // set when the declared return type is an array
    bool isPublic = false;
};

struct StructInfo
{
    llvm::StructType* type = nullptr;
    std::vector<StructAttributeToken> fields;
    bool isPublic = false;

    static bool IsListType(const std::string& t) { return t.size() > 5 && t.compare(t.size() - 5, 5, "[dyn]") == 0; }

    // true if any of the fields is a "[dyn]" list
    bool HasListFields() const
    {
        for (const auto& f : fields)
            if (IsListType(f.attributeType))
                return true;

        return false;
    }

    // LLVM index of the hidden length slot of list field 'fieldIdx' (-1 if that field is not a list)
    int ListLenIndex(int fieldIdx) const
    {
        if (!IsListType(fields[fieldIdx].attributeType))
            return -1;

        int before = 0;
        for (int i = 0; i < fieldIdx; ++i)
            if (IsListType(fields[i].attributeType))
                ++before;

        return (int)fields.size() + before;
    }
};

// The structs of one module + which of its variables are struct instances
struct StructRegistry
{
    // name - definition
    std::unordered_map<std::string, StructInfo> structDefinitions;
    // variable name - struct name ('Name' or 'Alias::Name')
    std::unordered_map<std::string, std::string> varToType;

    bool IsStructVar(const std::string& varName) const { return varToType.count(varName) > 0; }

    // lookup
    const StructInfo* FindDefinition(const std::string& name) const
    {
        auto it = structDefinitions.find(name);
        return it == structDefinitions.end() ? nullptr : &it->second;
    }

    // reverse lookup, "" if 'type' is not one of these structs
    std::string NameOf(const llvm::Type* type) const
    {
        for (const auto& [name, info] : structDefinitions)
            if (info.type == type)
                return name;

        return "";
    }
};

struct LoopContext
{
    llvm::BasicBlock* continueBB;
    llvm::BasicBlock* breakBB;
};

struct ExternFunctionInfo
{
    llvm::Function* function = nullptr;
    AbiClassifier::FunctionAbi abi;
    std::string returnTypeName; // logical (pre-Abi) return type name
    std::vector<std::string> paramTypeNames; // logical (pre-Abi), in order, parameter type names
};

struct LinkedLibrary
{
    std::string path;
    std::unordered_map<std::string, ExternFunctionInfo> functions;
};

// # module'd file, keyed by its alias; everything one source file defines
struct ProgramModule
{
    std::unordered_map<std::string, FunctionInfo> functions; // functions
    std::unordered_map<std::string, VarInfo> variables; // top-level/global variables
    // alias - lib
    std::unordered_map<std::string, LinkedLibrary> libraries; // '#link "file" as alias', the functions declared with '#extern'
    // alias - module
    std::unordered_map<std::string, ProgramModule*> imports; // '#module "file" as alias'
    StructRegistry structs;

    ProgramModule* FindImport(const std::string& alias) const
    {
        auto it = imports.find(alias);
        return it == imports.end() ? nullptr : it->second;
    }

    // The module part of a qualified name. Only a single alias for now (language can't select deeper than 'alias::Name' yet)
    ProgramModule* ResolveModulePath(const std::string& path) const { return FindImport(path); }

    struct StructLookup
    {
        const StructInfo* info = nullptr;
        bool isPrivate = false; // found, but declared without '::' in the module it belongs to
    };

    // 'Name' is looked up here, 'alias::Name' in the imported module (info stays null if that struct is private)
    StructLookup FindStruct(const std::string& typeName) const
    {
        const size_t sep = typeName.rfind("::");
        if (sep == std::string::npos)
            return { structs.FindDefinition(typeName), false };

        const ProgramModule* owner = ResolveModulePath(typeName.substr(0, sep));
        const StructInfo* info = owner ? owner->structs.FindDefinition(typeName.substr(sep + 2)) : nullptr;
        if (info && !info->isPublic)
            return { nullptr, true };

        return { info, false };
    }

    // reverse lookup of a struct type: 'Name', or 'alias::Name' for a public struct of an imported module. "" if there is none
    std::string FindStructName(const llvm::Type* type) const
    {
        std::string name = structs.NameOf(type);
        if (!name.empty())
            return name;

        for (const auto& [alias, imported] : imports) // direct imports only, deeper paths come with chained selection
        {
            for (const auto& [structName, info] : imported->structs.structDefinitions)
                if (info.isPublic && info.type == type)
                    return alias + "::" + structName;
        }

        return "";
    }
};

// "<typeName>::<methodName>"
struct MemberCallContext
{
    std::string ownerName;
    VarInfo* ownerVar = nullptr;
    ArrayInfo* arrayInfo = nullptr; // when type == "array"
    std::string typeName;
    CallNode* node = nullptr;
};

class Compiler
{
using MethodFunc = std::function<llvm::Value*(Compiler&, MemberCallContext&)>;
using CompileTimeFunc = std::function<llvm::Value*(Compiler&, CallNode*)>;

    // filled once by RegisterBuiltins(), looked up while compiling
    struct Builtins
    {
        std::map<std::string, std::unique_ptr<BuiltinFunction>> functions; // (BuiltinFunctions.hpp), compiled arguments in, IR out
        std::unordered_map<std::string, CompileTimeFunc> compileTime; // like type_of
        std::unordered_map<std::string, MethodFunc> memberMethods; // like string::length()
        std::unordered_map<std::string, llvm::Constant*> constants; // true, false, null, ...

        void AddMemberMethod(const std::string& typeName, const std::string methodName, MethodFunc func) { memberMethods[typeName + "::" + methodName] = std::move(func); }
        void AddCompileTime(const std::string& name, int arity, CompileTimeFunc func)
        {
            // arity < 0 means variadic
            // this keeps the check out of every individual builtin
            compileTime[name] = [name, arity, func](Compiler& c, CallNode* node) -> llvm::Value*
            {
                if (arity >= 0 && (int)node->GetArgNodes().size() != arity)
                {
                    std::cerr << name << " expects exactly " << arity << " argument(s). Got " << node->GetArgNodes().size() << "\n";
                    return nullptr;
                }

                return func(c, node);
            };
        }

        BuiltinFunction* FindFunction(const std::string& name) const
        {
            auto it = functions.find(name);
            return it == functions.end() ? nullptr : it->second.get();
        }
        const CompileTimeFunc* FindCompileTimeFunc(const std::string& name) const
        {
            auto it = compileTime.find(name);
            return it == compileTime.end() ? nullptr : &it->second;
        }
        const MethodFunc* FindMemberMethod(const std::string& typeAndMethod) const
        {
            auto it = memberMethods.find(typeAndMethod);
            return it == memberMethods.end() ? nullptr : &it->second;
        }
        llvm::Constant* FindConstant(const std::string& name) const
        {
            auto it = constants.find(name);
            return it == constants.end() ? nullptr : it->second;
        }
    };

public:
    Compiler(bool bareMetal = false) : builder(context), m_bareMetal(bareMetal), m_abi(context, builder, *(module = std::make_unique<llvm::Module>("main_module", context)))
    {
        m_modules.push_back(std::make_unique<ProgramModule>()); // main file
        m_module = m_modules.front().get();

        InitializeTargetInfo();

        DeclareRuntimeFunctions();
        RegisterBuiltins();
    }

    void SetMainFilepath(const std::string& path) { m_mainFilepath = path; }

    bool GenerateIR(std::shared_ptr<Node> rootNode, bool dumpIR);
    void EmitObjectFile(const std::string& filename);
    void LinkObjectFile(const std::string& filepath, const std::string& filename);

private:
    std::string m_mainFilepath; 

    llvm::LLVMContext context;
    llvm::IRBuilder<> builder;
    std::unique_ptr<llvm::Module> module;
    std::unique_ptr<llvm::TargetMachine> m_targetMachine;
    AbiClassifier m_abi;

    std::optional<size_t> m_functionScopeBase; // only set while compiling a function body
    std::vector<std::unordered_map<std::string, VarInfo>> m_scopes;
    std::unordered_set<llvm::Value*> m_heapValues;
    std::vector<LoopContext> m_loopStack;
    std::unordered_map<std::string, ArrayInfo> m_arrays;
    std::vector<PendingWriteBack> m_pendingWriteBacks;
    llvm::Value* m_currentReturnLenOutSlot = nullptr;
    llvm::Value* m_currentStructRetPtr = nullptr; // non-null while compiling a struct-returning function's body

    // Every file of the program (m_modules[0] is the main file), functions, variables, structs, #link's and imports of a file
    std::vector<std::unique_ptr<ProgramModule>> m_modules;
    ProgramModule* m_module = nullptr; // the one module being compiled right now

    RuntimeFunctions m_runtime; // see BuiltinFunctions.hpp
    Builtins m_builtins;

    bool m_bareMetal = false;
    bool m_hadError = false;

private:
    llvm::Value* CompileNode(std::shared_ptr<Node> node, bool skipAllowedTopLevel = false);
    llvm::Value* Compile_NumberNode(NumberNode* node);
    llvm::Value* Compile_StringNode(StringNode* node);
    llvm::Value* Compile_ListNode(ListNode* node);
    llvm::Value* Compile_ArrayDeclaration(VarAssignNode* node, const std::string& name, ArrayTypeInfo info);
    llvm::Value* Compile_IndexGetNode(IndexGetNode* node);
    llvm::Value* Compile_IndexAssignNode(IndexAssignNode* node);
    llvm::Value* Compile_BinOpNode(BinOpNode* node);
    llvm::Value* Compile_VarAccessNode(VarAccessNode* node);
    llvm::Value* Compile_VarAssignNode(VarAssignNode* node);
    llvm::Value* Compile_UnaryOpNode(UnaryOpNode* node);
    llvm::Value* Compile_IfNode(IfNode* node, llvm::BasicBlock* existingMergeBB = nullptr);
    llvm::Value* Compile_ForNode(ForNode* node);
    llvm::Value* Compile_WhileNode(WhileNode* node);
    llvm::Value* Compile_FuncDefNode(FuncDefNode* node);
    llvm::Value* Compile_CallNode(CallNode* node);
    llvm::Value* Compile_MemberCall(const std::string& ownerName, const std::string& methodName, CallNode* node);
    llvm::Value* Compile_ReturnNode(ReturnNode* node);
    llvm::Value* Compile_ContinueNode(ContinueNode* node);
    llvm::Value* Compile_BreakNode(BreakNode* node);
    llvm::Value* Compile_ModuleNode(ModuleNode* node);
    llvm::Value* Compile_LinkNode(LinkNode* node);
    llvm::Value* Compile_ExternNode(ExternNode* node);
    llvm::Value* Compile_StructDefNode(StructDefNode* node);

    void EmitRuntimeAssert(llvm::Value* cond, const std::string& msg);

    void PushScope();
    void PopScope();

    VarInfo* FindVariable(const std::string& name);
    void SetVariable(const std::string& name, VarInfo info);

    void FlushPendingWriteBacks();
    void EmitReturnLenWriteBack(std::shared_ptr<Node> returnedNode);
    llvm::Value* CopyToTemp(llvm::Type* ty, llvm::Value* srcPtr, const std::string& name);

    void FreeLocalHeapValues();
    void FreeHeapValuesForReturn(const VarInfo* keep, llvm::Value* retVal);
    void FreeStructListFields(const std::string &name, const VarInfo &info);

    // recursively scans a function body for any "paramName::field" access or assignment. Returns the struct type name whose fields match, or "" if the parameter is not used as a struct inside this body.
    std::string ScanForStructParamUsage(const std::string& paramName, std::shared_ptr<Node> body);
    llvm::Type* GetLogicalFunctionReturnType(llvm::Function* func);

    using LocalTypeMap = std::unordered_map<std::string, llvm::Type*>;
    llvm::Type* InferenceExprType(std::shared_ptr<Node> node, const LocalTypeMap& locals, const std::unordered_map<std::string, llvm::Type*>& paramArrayElemTypes);
    llvm::Type* InferenceReturnType(std::shared_ptr<Node> body, bool autoReturn, const std::unordered_map<std::string, llvm::Type*>& paramArrayElemTypes);
    llvm::Type* InferenceReturnTypeBlock(std::shared_ptr<Node> node, LocalTypeMap& locals, const std::unordered_map<std::string, llvm::Type*>& paramArrayElemTypes);

    llvm::Function* DeclareExternalFunction(const std::string& symbolName, llvm::Type* returnType, std::vector<llvm::Type*> paramTypes, bool isVarArg = false);
    void DeclareRuntimeFunctions();

    // ### Helpers ###
    // # Builtins
    void RegisterBuiltins(); // constants, compile-time functions, member methods and functions

    // # Modules & Structs
    const StructInfo* FindStruct(const std::string& typeName); // 'Name' or 'alias::Name', reports a private struct

    // # Type Names and LLVM Types
    llvm::Type* StringToLLVMType(const std::string& typeName);
    llvm::Type* TryStringToLLVMType(const std::string &typeName);
    std::string LLVMTypeToString(llvm::Type *type);
    std::optional<ArrayTypeInfo> ParseArrayTypeName(const std::string& typeName);
    bool IsNumericTypeName(const std::string& typeName);
    bool ArgTypeCompatible(const std::string& declaredType, const std::string& actualType);

    // # IR Snippets
    llvm::AllocaInst* CreateEntryBlockAlloca(const std::string& name, llvm::Type* type);
    llvm::Value* IntToString(llvm::Value* val);
    llvm::Value* Compile_CharToHeapString(llvm::Value* charVal);
    llvm::Value* CreateFormatString(const std::string& fmt);
    llvm::Value* GetArrayElementPtr(llvm::AllocaInst* alloca, llvm::Type* elementType, int length, bool isDynamic, llvm::Value* indexVal, const std::string& name);

    // # Static Analysis
    std::string GetExprLangType(const std::shared_ptr<Node>& node);
    std::string ResolveStaticTypeName(const std::shared_ptr<Node> &node);
    static bool NodeContainsCall(const std::shared_ptr<Node>& node);

    // # Arrays, Structs, Calls
    llvm::Value* Compile_CharArrayFromString(VarAssignNode* node, const std::string& name, ArrayTypeInfo& info);
    bool Compile_CallArguments(llvm::Function* func, const FunctionInfo& funcInfo, const std::string& displayName, CallNode* node, std::vector<llvm::Value*>& args, const std::string& moduleAlias = "");
    llvm::Value* GetStructFieldPtr(const std::string&, const std::string&, llvm::Type*&, llvm::Value* index = nullptr, llvm::Value** lenPtr = nullptr);
    llvm::Value* OwnedReturnArray(std::shared_ptr<Node> returnedNode, llvm::Value* val);

    void InitializeTargetInfo();
    std::string DetectLinker();

    template <typename... Args>
    void Error(fmt::format_string<Args...> format_str, Args&&... args)
    {
        m_hadError = true;
        
        fmt::print(stderr, fmt::fg(fmt::color::indian_red) | fmt::emphasis::bold, "Error(" + m_mainFilepath + "): ");
        fmt::print(stderr, format_str, std::forward<Args>(args)...);
    }
};