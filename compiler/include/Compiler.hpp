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
#include "BuiltinFunctions.hpp"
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

// Bundles everything the compiler needs to know about struct definitions
struct StructRegistry
{
    // struct name - llvm named struct type
    std::unordered_map<std::string, llvm::StructType*> types;
    // structs declared with '::' ('Name :: struct'); only relevant for the registry of a module
    std::unordered_set<std::string> publicTypes;
    // struct name - ordered attribute list
    std::unordered_map<std::string, std::vector<StructAttributeToken>> fields;
    // Variable name - struct name
    std::unordered_map<std::string, std::string> varToType;

    bool HasType(const std::string& name) const { return types.count(name) > 0; }
    bool IsStructVar(const std::string& varName) const { return varToType.count(varName) > 0; }
    static bool IsListType(const std::string& t) { return t.size() > 5 && t.compare(t.size() - 5, 5, "[dyn]") == 0; }

    // true if any field is a '[dyn]' list: such a struct owns heap buffers
    bool HasListFields(const std::string& typeName) const
    {
        auto it = fields.find(typeName);
        if (it == fields.end())
            return false;

        for (const auto& f : it->second)
            if (IsListType(f.attributeType))
                return true;

        return false;
    }

    // LLVM index of the hidden length slot of list field 'fieldIdx' (-1 if that field is not a list)
    int ListLenIndex(const std::string& typeName, int fieldIdx) const
    {
    	const auto& fs = fields.at(typeName);
    	if (!IsListType(fs[fieldIdx].attributeType))
    		return -1;
    	int before = 0;
    	for (int i = 0; i < fieldIdx; ++i)
    		if (IsListType(fs[i].attributeType))
    			++before;
    	return (int)fs.size() + before;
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

// # module'd file, keyed by its alias
struct ProgramModule
{
    std::unordered_map<std::string, FunctionInfo> functions; // public functions
    std::unordered_map<std::string, VarInfo> variables; // public top-level/global variables
    StructRegistry structs; // public ones are also registered in the importer as 'alias::Name'
};

struct RuntimeFunctions
{
    llvm::Function* exit = nullptr;
    llvm::Function* concat = nullptr;
    llvm::Function* malloc = nullptr;
    llvm::Function* intToStr = nullptr;
    llvm::Function* free = nullptr;
    llvm::Function* printf = nullptr;
    llvm::Function* inputStr = nullptr;
    llvm::Function* inputNum = nullptr;
    llvm::Function* strlen = nullptr;
    llvm::Function* system = nullptr;
    llvm::Function* random = nullptr;
    llvm::Function* randomize = nullptr;
    llvm::Function* time = nullptr;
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
public:
    Compiler(bool bareMetal = false) : builder(context), m_bareMetal(bareMetal), m_abi(context, builder, *(module = std::make_unique<llvm::Module>("main_module", context)))
    {
        InitializeTargetInfo();

        DeclareRuntimeFunctions();

        RegisterBuiltinMethods();
        RegisterBuiltinMemberMethods();
        RegisterCompileTimeBuiltins();
        RegisterConstants();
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
    std::map<std::string, FunctionInfo> m_functions;
    std::vector<LoopContext> m_loopStack;
    std::map<std::string, std::unique_ptr<BuiltinFunction>> m_builtins;
    std::unordered_map<std::string, CompileTimeFunc> m_compileTimeBuiltins;
    std::unordered_map<std::string, llvm::Constant*> m_constants;
    std::unordered_map<std::string, ArrayInfo> m_arrays;
    std::vector<PendingWriteBack> m_pendingWriteBacks;
    llvm::Value* m_currentReturnLenOutSlot = nullptr;
    StructRegistry m_structs;
    llvm::Value* m_currentStructRetPtr = nullptr; // non-null while compiling a struct-returning function's body
    std::unordered_map<std::string, MethodFunc> m_memberMethods;

    std::unordered_map<std::string, LinkedLibrary> m_linkedLibs; // keyed by # link alias
    std::unordered_map<std::string, ProgramModule> m_modules; // keyed by # module alias

    RuntimeFunctions m_runtime;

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
    void RegisterMemberMethod(const std::string& typeName, const std::string& methodName, MethodFunc func);
    void RegisterCompileTimeBuiltin(const std::string& name, int arity, CompileTimeFunc func);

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

    void RegisterBuiltinMethods();
    void RegisterBuiltinMemberMethods();
    void RegisterCompileTimeBuiltins();
    void RegisterConstants();

    // Helpers
    llvm::AllocaInst* CreateEntryBlockAlloca(const std::string& name, llvm::Type* type);
    llvm::Value* IntToString(llvm::Value* val);
    llvm::Type* StringToLLVMType(const std::string& typeName);
    llvm::Type* TryStringToLLVMType(const std::string &typeName);
    std::string LLVMTypeToString(llvm::Type *type);
    bool ReportPrivateModuleStruct(const std::string& typeName);
    bool IsNumericTypeName(const std::string &typeName);
    bool ArgTypeCompatible(const std::string& declaredType, const std::string& actualType);
    llvm::Value* Compile_CharToHeapString(llvm::Value* charVal);
    llvm::Value* Compile_CharArrayFromString(VarAssignNode* node, const std::string& name, ArrayTypeInfo& info);
    bool Compile_CallArguments(llvm::Function* func, const FunctionInfo& funcInfo, const std::string& displayName, CallNode* node, std::vector<llvm::Value*>& args);
    std::string GetExprLangType(const std::shared_ptr<Node>& node);
    std::optional<ArrayTypeInfo> ParseArrayTypeName(const std::string &typeName);
    llvm::Value* CreateFormatString(const std::string& fmt);
    llvm::Value* GetArrayElementPtr(llvm::AllocaInst* alloca, llvm::Type* elementType, int length, bool isDynamic, llvm::Value* indexVal, const std::string& name);
    llvm::Value* GetStructFieldPtr(const std::string&, const std::string&, llvm::Type*&, llvm::Value* index = nullptr, llvm::Value** lenPtr = nullptr);
    llvm::Value* OwnedReturnArray(std::shared_ptr<Node> returnedNode, llvm::Value* val);
    static bool NodeContainsCall(const std::shared_ptr<Node>& node);
    std::string ResolveStaticTypeName(const std::shared_ptr<Node> &node);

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