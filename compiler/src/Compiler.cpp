#include "Compiler.hpp"
#include "Lexer.hpp"
#include "Parser.hpp"
#include "Helper.hpp"
#include <fstream>
#include <sstream>
#include <filesystem>

bool Compiler::GenerateIR(std::shared_ptr<Node> rootNode, bool dumpIR)
{
    // Compile root node
    CompileNode(rootNode);

    if (m_hadError)
    {
        if (dumpIR)
            module->print(llvm::outs(), nullptr);
        return false;
    }

    // Catch invalid IR
    std::string verifyLog;
    llvm::raw_string_ostream verifyStream(verifyLog);
    bool isBroken = llvm::verifyModule(*module, &verifyStream);

    // Dump generated IR
    if (dumpIR)
        module->print(llvm::outs(), nullptr);

    // Print catched IR errors
    if (isBroken)
    {
        verifyStream.flush();
        fmt::print(fmt::fg(fmt::color::indian_red) | fmt::emphasis::bold, "LLVM module verification failed:\n" + verifyLog + "\n");
        return false;
    }

    return true;
}

void Compiler::EmitObjectFile(const std::string& filename)
{
    if (!m_targetMachine)
    {
        std::cerr << "EmitObjectFile: target was never initialized\n";
        return;
    }

    // Open output file
    std::error_code EC;
    llvm::raw_fd_ostream dest(filename, EC, llvm::sys::fs::OF_None);

    if (EC)
    {
        llvm::errs() << "Could not open file: " << EC.message() << "\n";
        return;
    }

    // Codegen pipeline
    llvm::legacy::PassManager pass;

    llvm::CodeGenFileType fileType = llvm::CodeGenFileType::ObjectFile;

    if (m_targetMachine->addPassesToEmitFile(
            pass,
            dest,
            nullptr,
            fileType))
    {
        llvm::errs() << "TargetMachine cannot emit this file type\n";
        return;
    }

    // Run passes
    pass.run(*module);

    dest.flush();
}

void Compiler::LinkObjectFile(const std::string &filepath, const std::string& filename)
{
    if (m_bareMetal)
    {
        std::cerr << "Bare-metal mode: skipping automatic link, run your linker script manually.\n";
        return;
    }

    std::string linker = DetectLinker();

    if (linker.empty())
    {
        std::cerr << "No suitable linker found (clang++ or g++)\n";
        return;
    }

    std::string exeName = filepath + "program";

#ifdef _WIN32
    exeName += ".exe";
#endif

    std::string libPath = Helper::GetExecutableDir() + "/lib";

    std::string cmd =
        linker + " " +
        filepath + filename + ".o " +
        "-L\"" + libPath + "\" " +
        "-lruntime ";
    
    // append each natively linked library (main file + every module)
    std::unordered_set<std::string> linkedPaths;
    for (const auto& programModule : m_modules)
    {
        for (auto& linkedLib : programModule->libraries)
        {
            if (!linkedPaths.insert(linkedLib.second.path).second)
                continue;

            std::filesystem::path lp(linkedLib.second.path);
            std::string libDir = lp.parent_path().string();
        
            cmd += "\"" + linkedLib.second.path + "\" ";
#ifndef _WIN32
            // On Linux/macOS encode the library's directory into the binary's
            // rpath so dlopen/the dynamic linker finds it automatically.
            cmd += "-Wl,-rpath,\"" + libDir + "\" ";
#endif

        }
    }

    cmd += "-o \"" + exeName + "\"";

    int result = std::system(cmd.c_str());

    if (result != 0)
        std::cerr << "Linking failed\n";
}

llvm::Value *Compiler::CompileNode(std::shared_ptr<Node> node, bool skipAllowedTopLevel)
{
    // outside a function only declarations are allowed, anything else would crash the compiler or corrupt the IR
    if (!skipAllowedTopLevel)
    {
        if (node && !m_functionScopeBase && !node->GetIsAllowedAtTopLevel())
        {
            //if (auto* va = dynamic_cast<VarAssignNode*>(node.get()))
            //    Error("Top-level variable '{}' rejected: isDeclaration={}, nodeKind={}\n", std::get<std::string>(va->GetVarNameToken().GetValue()), va->GetIsDeclaration(), typeid(*va->GetValueNode()).name());
 
            Error("Top-level statement is not allowed outside a function, given node was a: {}\nOnly 'func', 'struct', '#module', '#link', and '#extern' declarations or a simple variable assignment with no additional calculation can appear at top level\n", node->Repr());
            return nullptr;
        }
    }

    if (auto n = dynamic_cast<NumberNode*>(node.get()))
        return Compile_NumberNode(n);

    if (auto n = dynamic_cast<StringNode*>(node.get()))
        return Compile_StringNode(n);

    if (auto n = dynamic_cast<BinOpNode*>(node.get()))
        return Compile_BinOpNode(n);

    if (auto n = dynamic_cast<UnaryOpNode*>(node.get()))
        return Compile_UnaryOpNode(n);

    if (auto n = dynamic_cast<ListNode*>(node.get()))
        return Compile_ListNode(n);

    if (auto n = dynamic_cast<IndexGetNode*>(node.get()))
        return Compile_IndexGetNode(n);

    if (auto n = dynamic_cast<IndexAssignNode*>(node.get()))
        return Compile_IndexAssignNode(n);

    if (auto n = dynamic_cast<VarAccessNode*>(node.get()))
        return Compile_VarAccessNode(n);

    if (auto n = dynamic_cast<VarAssignNode*>(node.get()))
        return Compile_VarAssignNode(n);

    if (auto n = dynamic_cast<FuncDefNode*>(node.get()))
        return Compile_FuncDefNode(n);

    if (auto n = dynamic_cast<CallNode*>(node.get()))
        return Compile_CallNode(n);

    if (auto n = dynamic_cast<ReturnNode*>(node.get()))
        return Compile_ReturnNode(n);

    if (auto n = dynamic_cast<IfNode*>(node.get()))
        return Compile_IfNode(n);

    if (auto n = dynamic_cast<ForNode*>(node.get()))
        return Compile_ForNode(n);

    if (auto n = dynamic_cast<WhileNode*>(node.get()))
        return Compile_WhileNode(n);

    if (auto n = dynamic_cast<ContinueNode*>(node.get()))
        return Compile_ContinueNode(n);

    if (auto n = dynamic_cast<BreakNode*>(node.get()))
        return Compile_BreakNode(n);

    if (auto n = dynamic_cast<ModuleNode*>(node.get()))
        return Compile_ModuleNode(n);

    if (auto n = dynamic_cast<LinkNode*>(node.get()))
        return Compile_LinkNode(n);

    if (auto n = dynamic_cast<ExternNode*>(node.get()))
        return Compile_ExternNode(n);

    if (auto n = dynamic_cast<StructDefNode*>(node.get()))
        return Compile_StructDefNode(n);

    if (node.get() != nullptr)
        Error("Unknown node type '{}'\n", typeid(*node.get()).name());
    else
        fmt::print(fmt::fg(fmt::color::yellow) | fmt::emphasis::bold, "Warning: Node type to compile was null\n");
    return nullptr;
}

llvm::Value *Compiler::Compile_NumberNode(NumberNode* node)
{
    auto val = node->GetToken().GetValue();

    if (std::holds_alternative<int>(val))
        return llvm::ConstantInt::get(builder.getInt32Ty(), std::get<int>(val), true);

    if (std::holds_alternative<double>(val))
        return llvm::ConstantFP::get(builder.getDoubleTy(), std::get<double>(val));

    Error("Compile_NumberNode: token holds neither int nor double\n");
    return llvm::ConstantInt::get(builder.getInt32Ty(), 0);
}

llvm::Value *Compiler::Compile_StringNode(StringNode *node)
{
    auto str = std::get<std::string>(node->GetToken().GetValue());

    return builder.CreateGlobalStringPtr(str, "strTmp", 0, module.get());
}

llvm::Value *Compiler::Compile_ListNode(ListNode *node)
{
    llvm::Value* last = nullptr;

    for (auto& stmt : node->GetElementNodes())
        last = CompileNode(stmt);

    return last;
}

llvm::Value *Compiler::Compile_ArrayDeclaration(VarAssignNode *node, const std::string &name, ArrayTypeInfo info)
{
    auto* listNode = dynamic_cast<ListNode*>(node->GetValueNode().get());

    if (!listNode && !info.isDynamic && info.elementTypeName == "char")
        return Compile_CharArrayFromString(node, name, info);

    if (!listNode)
    {
        Error("Array variable '{}' must be initialized with a list literal\n", name);
        return nullptr;
    }

    auto elementNodes = listNode->GetElementNodes();
    int count = (int)elementNodes.size();

    std::vector<llvm::Value*> compiledElems(count, nullptr);

    // infer the element type from the first element when none was declared
    if (!info.elementType)
    {
        if (count == 0)
        {
            Error("Cannot infer the type of an empty list literal for '{}'; declare an explicit type, e.g. 'name : int[dyn] = []'\n", name);
            return nullptr;
        }

        compiledElems[0] = CompileNode(elementNodes[0]);
        if (!compiledElems[0])
            return nullptr;

        info.elementType = compiledElems[0]->getType();
        info.fixedSize = count;
    }

    if (!info.isDynamic && count != info.fixedSize)
    {
        Error("Array '{}' declared with size {} but initializer has {} element(s)\n", name, info.fixedSize, count);
        return nullptr;
    }

    int length = info.isDynamic ? count : info.fixedSize;

    VarInfo* existing = FindVariable(name);
    auto existingArrIt = m_arrays.find(name);
    bool existingIsArray = existing && existingArrIt != m_arrays.end();

    if (!node->GetIsDeclaration() && !existing)
    {
        Error("Variable '{}' used before declaration; declare it with 'name : {} = [...]'\n", name, (info.isDynamic ? (info.elementTypeName + "[dyn]") : (info.elementTypeName + "[" + std::to_string(length) + "]")));
        return nullptr;
    }

    if (existing && !existingIsArray)
    {
        Error("Type mismatch: variable '{}' is not an array\n", name);
        return nullptr;
    }

    llvm::AllocaInst* alloca = nullptr;
    llvm::AllocaInst* lengthAlloca = nullptr; // dyn arrays only
    bool isHeap = info.isDynamic;

    if (existingIsArray)
    {
        const ArrayInfo& oldInfo = existingArrIt->second;

        if (oldInfo.elementType != info.elementType || oldInfo.isDynamic != info.isDynamic)
        {
            Error("Type mismatch: array '{}' cannot change element type or dyn/fixed-ness on reassignment\n", name);
            return nullptr;
        }

        if (!info.isDynamic)
        {
            if (oldInfo.length != length)
            {
                Error("Array '{}' is a fixed size of {} and cannot be resized to {} by reassignment\n", name, oldInfo.length, length);
                return nullptr;
            }

            alloca = existing->alloca;
        }
        else
        {
            // dyn array: free the old heap buffer, malloc a fresh one, rebind the pointer
            alloca = existing->alloca;
            lengthAlloca = oldInfo.lengthAlloca; // reuse

            llvm::Value* oldBase = builder.CreateLoad(llvm::PointerType::get(info.elementType, 0), alloca, name);
            llvm::Value* oldRaw = builder.CreateBitCast(oldBase, builder.getInt8Ty()->getPointerTo(), name + "OldRaw");
            builder.CreateCall(m_runtime.free, { oldRaw });
            m_heapValues.erase(oldBase);

            const llvm::DataLayout& dl = module->getDataLayout();
            uint64_t elemSize = dl.getTypeAllocSize(info.elementType);
            llvm::Value* sizeVal = llvm::ConstantInt::get(builder.getInt64Ty(), elemSize * (uint64_t)std::max(length, 0));

            llvm::Value* raw = builder.CreateCall(m_runtime.malloc, { sizeVal }, name + "Raw");
            llvm::Value* basePtr = builder.CreateBitCast(raw, llvm::PointerType::get(info.elementType, 0), name + "Ptr");

            builder.CreateStore(basePtr, alloca);
            m_heapValues.insert(basePtr);
        }
    }
    else if (info.isDynamic)
    {
        // heap-allocate elementType[length] via malloc and store the base pointer in the alloca
        const llvm::DataLayout& dl = module->getDataLayout();
        uint64_t elemSize = dl.getTypeAllocSize(info.elementType);
        llvm::Value* sizeVal = llvm::ConstantInt::get(builder.getInt64Ty(), elemSize * (uint64_t)std::max(length, 0));

        llvm::Value* raw = builder.CreateCall(m_runtime.malloc, { sizeVal }, name + "Raw");
        llvm::Value* basePtr = builder.CreateBitCast(raw, llvm::PointerType::get(info.elementType, 0), name + "Ptr");

        alloca = CreateEntryBlockAlloca(name, llvm::PointerType::get(info.elementType, 0));
        builder.CreateStore(basePtr, alloca);
        lengthAlloca = CreateEntryBlockAlloca(name + "Len", builder.getInt32Ty());

        m_heapValues.insert(basePtr);
    }
    else
    {
        llvm::ArrayType* arrTy = llvm::ArrayType::get(info.elementType, (uint64_t)length);
        alloca = CreateEntryBlockAlloca(name, arrTy);
    }

    for (int i = 0; i < count; i++)
    {
        llvm::Value* elemVal = compiledElems[i] ? compiledElems[i] : CompileNode(elementNodes[i]);
        if (!elemVal)
            return nullptr;

        // widen/narrow integer literals to the declared element type
        if (elemVal->getType() != info.elementType && elemVal->getType()->isIntegerTy() && info.elementType->isIntegerTy())
            elemVal = builder.CreateIntCast(elemVal, info.elementType, true, "elemCast");

        llvm::Value* elemPtr = GetArrayElementPtr(alloca, info.elementType, length, info.isDynamic, llvm::ConstantInt::get(builder.getInt32Ty(), i), name);
        builder.CreateStore(elemVal, elemPtr);
    }

    if (info.isDynamic)
        builder.CreateStore(llvm::ConstantInt::get(builder.getInt32Ty(), (uint64_t)length), lengthAlloca);

    if (!existingIsArray)
        SetVariable(name, { alloca, isHeap });

    m_arrays[name] = { info.elementType, info.isDynamic, length, lengthAlloca, info.elementTypeName };

    return alloca;
}

llvm::Value *Compiler::Compile_IndexGetNode(IndexGetNode *node)
{
    auto* va = dynamic_cast<VarAccessNode*>(node->GetListNode().get());
    if (!va)
    {
        Error("Chained/nested indexing is not yet supported\n");
        return nullptr;
    }

    // element of a struct's array field: 'stuff::var1[i]'
    if (va->GetIsNamespaced())
    {
        const std::string structVar = va->GetNamespaceName().value();
        if (!m_module->structs.IsStructVar(structVar))
        {
            Error("Chained/nested indexing is not yet supported\n");
            return nullptr;
        }

        llvm::Value* indexVal = CompileNode(node->GetIndexNode());
        if (!indexVal)
            return nullptr;
        indexVal = builder.CreateIntCast(indexVal, builder.getInt32Ty(), true, "idxCast");

        llvm::Type* elemTy = nullptr;
        llvm::Value* elemPtr = GetStructFieldPtr(structVar, std::get<std::string>(va->GetVarNameToken().GetValue()), elemTy, indexVal);
        return elemPtr ? builder.CreateLoad(elemTy, elemPtr, "fieldElem") : nullptr;
    }

    std::string name = std::get<std::string>(va->GetVarNameToken().GetValue());

    VarInfo* var = FindVariable(name);
    if (!var)
    {
        Error("Index access error: '{}' is not a known variable\n", name);
        return nullptr;
    }

    llvm::Value* indexVal = CompileNode(node->GetIndexNode());
    if (!indexVal)
        return nullptr;
    if (indexVal->getType() != builder.getInt32Ty())
        indexVal = builder.CreateIntCast(indexVal, builder.getInt32Ty(), true, "idxCast");

    // array element access
    auto arrIt = m_arrays.find(name);
    if (arrIt != m_arrays.end())
    {
        const ArrayInfo& info = arrIt->second;

        // Bouds checking
        llvm::Value* lengthVal = info.isDynamic ? static_cast<llvm::Value*>(builder.CreateLoad(builder.getInt32Ty(), info.lengthAlloca, name + "Len"))
                                                : static_cast<llvm::Value*>(builder.getInt32((uint32_t)info.length));
        llvm::Value* inBounds = builder.CreateAnd(builder.CreateICmpSGE(indexVal, builder.getInt32(0)), builder.CreateICmpSLT(indexVal, lengthVal));
        EmitRuntimeAssert(inBounds, "Index out of bounds accessing '" + name + "'");

        llvm::Value* elemPtr = GetArrayElementPtr(var->alloca, info.elementType, info.length, info.isDynamic, indexVal, name);
        return builder.CreateLoad(info.elementType, elemPtr, name + "Elem");
    }

    // string character access
    if (var->Type() == builder.getInt8Ty()->getPointerTo() && !m_module->structs.IsStructVar(name))
    {
        llvm::Value* strVal = builder.CreateLoad(builder.getInt8Ty()->getPointerTo(), var->Ptr(), name);

        // Bouds checking
        llvm::Value* len64 = builder.CreateCall(m_runtime.strlen, { strVal }, name + "Len");
        llvm::Value* len32 = builder.CreateTrunc(len64, builder.getInt32Ty(), name + "LenI32");
        llvm::Value* inBounds = builder.CreateAnd(builder.CreateICmpSGE(indexVal, builder.getInt32(0)), builder.CreateICmpSLT(indexVal, len32));
        EmitRuntimeAssert(inBounds, "Index out of bounds accessing '" + name + "'");

        llvm::Value* charPtr = builder.CreateGEP(builder.getInt8Ty(), strVal, indexVal, name + "CharPtr");
        return builder.CreateLoad(builder.getInt8Ty(), charPtr, name + "Char");
    }

    Error("Index access error: '{}' is not a known array or string variable\n", name);
    return nullptr;
}

llvm::Value *Compiler::Compile_IndexAssignNode(IndexAssignNode *node)
{
    auto* va = dynamic_cast<VarAccessNode*>(node->GetListNode().get());
    if (!va)
    {
        Error("Chained/nested index assignment is not yet supported\n");
        return nullptr;
    }

    // element of a struct's array field: 'stuff::cos[i] = x'
    if (va->GetIsNamespaced())
    {
        const std::string structVar = va->GetNamespaceName().value();
        if (!m_module->structs.IsStructVar(structVar))
        {
            Error("Chained/nested index assignment is not yet supported\n");
            return nullptr;
        }

        llvm::Value* indexVal = CompileNode(node->GetIndexNode());
        if (!indexVal)
            return nullptr;
        indexVal = builder.CreateIntCast(indexVal, builder.getInt32Ty(), true, "idxCast");

        llvm::Type* elemTy = nullptr;
        llvm::Value* elemPtr = GetStructFieldPtr(structVar, std::get<std::string>(va->GetVarNameToken().GetValue()), elemTy, indexVal);
        if (!elemPtr)
            return nullptr;

        llvm::Value* value = CompileNode(node->GetValueNode());
        if (!value)
            return nullptr;

        if (value->getType() != elemTy && value->getType()->isIntegerTy() && elemTy->isIntegerTy())
            value = builder.CreateIntCast(value, elemTy, true, "elemCast");
        else if (value->getType()->isIntegerTy() && elemTy->isFloatingPointTy())
            value = builder.CreateSIToFP(value, elemTy, "elemFp");
        else if (value->getType() != elemTy && value->getType()->isFloatingPointTy() && elemTy->isFloatingPointTy())
            value = builder.CreateFPCast(value, elemTy, "elemFp");

        if (value->getType() != elemTy)
        {
            Error("Type mismatch assigning into array field '{}::{}'\n", structVar, std::get<std::string>(va->GetVarNameToken().GetValue()));
            return nullptr;
        }

        builder.CreateStore(value, elemPtr);
        return value;
    }

    std::string name = std::get<std::string>(va->GetVarNameToken().GetValue());

    VarInfo* var = FindVariable(name);
    auto arrIt = m_arrays.find(name);
    if (!var || arrIt == m_arrays.end())
    {
        if (var && var->Type() == builder.getInt8Ty()->getPointerTo() && !m_module->structs.IsStructVar(name))
            Error("Index assignment error: '{}' is a string, individual characters can't be assigned\n", name);
        else
            Error("Index assignment error: '{}' is not a known array variable\n", name);
        return nullptr;
    }

    const ArrayInfo& info = arrIt->second;

    llvm::Value* indexVal = CompileNode(node->GetIndexNode());
    if (!indexVal)
        return nullptr;
    if (indexVal->getType() != builder.getInt32Ty())
        indexVal = builder.CreateIntCast(indexVal, builder.getInt32Ty(), true, "idxCast");

    // Bouds checking
    llvm::Value* lengthVal = info.isDynamic ? static_cast<llvm::Value*>(builder.CreateLoad(builder.getInt32Ty(), info.lengthAlloca, name + "Len"))
                                            : static_cast<llvm::Value*>(builder.getInt32((uint32_t)info.length));
    llvm::Value* inBounds = builder.CreateAnd(
        builder.CreateICmpSGE(indexVal, builder.getInt32(0)),
        builder.CreateICmpSLT(indexVal, lengthVal));
    EmitRuntimeAssert(inBounds, "Index out of bounds assigning into '" + name + "'");

    llvm::Value* value = CompileNode(node->GetValueNode());
    if (!value)
        return nullptr;

    if (value->getType() != info.elementType && value->getType()->isIntegerTy() && info.elementType->isIntegerTy())
        value = builder.CreateIntCast(value, info.elementType, true, "elemCast");

    if (value->getType() != info.elementType)
    {
        Error("Type mismatch assigning into array '{}'\n", name);
        return nullptr;
    }

    llvm::Value* elemPtr = GetArrayElementPtr(var->alloca, info.elementType, info.length, info.isDynamic, indexVal, name);
    builder.CreateStore(value, elemPtr);

    return value;
}

llvm::Value *Compiler::Compile_BinOpNode(BinOpNode *node)
{
    llvm::Value* left = CompileNode(node->GetLeftNode());
    llvm::Value* right = CompileNode(node->GetRightNode());
    if (!left || !right)
        return nullptr;

    llvm::Type* leftTy = left->getType();
    llvm::Type* rightTy = right->getType();

    // types to string
    std::string leftTyStr;
    llvm::raw_string_ostream lrso(leftTyStr);
    leftTy->print(lrso);
    std::string rightTyStr;
    llvm::raw_string_ostream rrso(rightTyStr);
    rightTy->print(rrso);

    std::string op = node->GetOpToken().GetType();

    // Handle two numbers
    bool bothInt = leftTy->isIntegerTy() && rightTy->isIntegerTy();
    bool bothFP = (leftTy->isFloatTy() || leftTy->isDoubleTy()) && (rightTy->isFloatTy() || rightTy->isDoubleTy());

    if (bothInt || bothFP)
    {
        if (bothFP && leftTy != rightTy) // float + double -> promote the narrower one
        {
            if (leftTy->isFloatTy())
                left = builder.CreateFPExt(left, rightTy, "fpPromote");
            else
                right = builder.CreateFPExt(right, leftTy, "fpPromote");
        }

        if (op == TT_PLUS)  return bothFP ? builder.CreateFAdd(left, right, "addTmp") : builder.CreateAdd(left, right, "addTmp");
        if (op == TT_MINUS) return bothFP ? builder.CreateFSub(left, right, "subTmp") : builder.CreateSub(left, right, "subTmp");
        if (op == TT_MUL)   return bothFP ? builder.CreateFMul(left, right, "mulTmp") : builder.CreateMul(left, right, "mulTmp");
        if (op == TT_DIV)   return bothFP ? builder.CreateFDiv(left, right, "divTmp") : builder.CreateSDiv(left, right, "divTmp");
        if (op == TT_MOD)   return bothFP ? builder.CreateFRem(left, right, "sremTmp") : builder.CreateSRem(left, right, "sremTmp");
        if (op == TT_POW)
        {
            llvm::Type* fpTy = bothFP ? left->getType() : builder.getDoubleTy();
            llvm::Value* base = bothFP ? left  : builder.CreateSIToFP(left, fpTy);
            llvm::Value* exp  = bothFP ? right : builder.CreateSIToFP(right, fpTy);
            llvm::Function* powFunc = llvm::Intrinsic::getOrInsertDeclaration(module.get(), llvm::Intrinsic::pow, {fpTy});
            return builder.CreateCall(powFunc, {base, exp}, "powTmp");
        }
        if (op == TT_EQEQ)  return bothFP ? builder.CreateFCmpOEQ(left, right, "eqTmp")  : builder.CreateICmpEQ(left, right, "eqTmp");
        if (op == TT_NEQ)   return bothFP ? builder.CreateFCmpONE(left, right, "neTmp")  : builder.CreateICmpNE(left, right, "neTmp");
        if (op == TT_LT)    return bothFP ? builder.CreateFCmpOLT(left, right, "ltTmp")  : builder.CreateICmpSLT(left, right, "ltTmp");
        if (op == TT_GT)    return bothFP ? builder.CreateFCmpOGT(left, right, "gtTmp")  : builder.CreateICmpSGT(left, right, "gtTmp");
        if (op == TT_LTEQ)  return bothFP ? builder.CreateFCmpOLE(left, right, "lteTmp") : builder.CreateICmpSLE(left, right, "lteTmp");
        if (op == TT_GTEQ)  return bothFP ? builder.CreateFCmpOGE(left, right, "gteTmp") : builder.CreateICmpSGE(left, right, "gteTmp");
        if (node->GetOpToken().Matches(TT_KEYWORD, "and") || node->GetOpToken().Matches(TT_KEYWORD, "or"))
        {
            // Normalize both operands to a clean i1 truth value before combining.
            llvm::Value* lBool = builder.CreateICmpNE(left, llvm::ConstantInt::get(left->getType(), 0), "lBool");
            llvm::Value* rBool = builder.CreateICmpNE(right, llvm::ConstantInt::get(right->getType(), 0), "rBool");
            llvm::Value* result = node->GetOpToken().Matches(TT_KEYWORD, "and") ? builder.CreateAnd(lBool, rBool, "andTmp")
            : builder.CreateOr(lBool, rBool, "orTmp");
        
            return builder.CreateZExt(result, builder.getInt32Ty(), "boolTmp");
        }

        Error("Unsupported binary operation '{}' for two numbers\n", node->GetOpToken().Repr());
        return nullptr;
    }

    // mixed int/float, widen the int operand
    if ((leftTy->isIntegerTy() && (rightTy->isFloatTy() || rightTy->isDoubleTy())) || (rightTy->isIntegerTy() && (leftTy->isFloatTy() || leftTy->isDoubleTy())))
    {
        llvm::Type* fpTy = leftTy->isIntegerTy() ? rightTy : leftTy;
        if (leftTy->isIntegerTy())  left  = builder.CreateSIToFP(left, fpTy, "intToFp");
        if (rightTy->isIntegerTy()) right = builder.CreateSIToFP(right, fpTy, "intToFp");

        if (op == TT_PLUS)  return builder.CreateFAdd(left, right, "addTmp");
        if (op == TT_MINUS) return builder.CreateFSub(left, right, "subTmp");
        if (op == TT_MUL)   return builder.CreateFMul(left, right, "mulTmp");
        if (op == TT_DIV)   return builder.CreateFDiv(left, right, "divTmp");
        if (op == TT_MOD)   return builder.CreateFRem(left, right, "sremTmp");
        if (op == TT_EQEQ)  return builder.CreateFCmpOEQ(left, right, "eqTmp");
        if (op == TT_NEQ)   return builder.CreateFCmpONE(left, right, "neTmp");
        if (op == TT_LT)    return builder.CreateFCmpOLT(left, right, "ltTmp");
        if (op == TT_GT)    return builder.CreateFCmpOGT(left, right, "gtTmp");
        if (op == TT_LTEQ)  return builder.CreateFCmpOLE(left, right, "lteTmp");
        if (op == TT_GTEQ)  return builder.CreateFCmpOGE(left, right, "gteTmp");

        Error("Unsupported binary operation '{}' for mixed int/float\n", op);
        return nullptr;
    }

    // Handle other types
    if (op == TT_PLUS)
    {
        llvm::Type* strTy = builder.getInt8Ty()->getPointerTo();

        if (GetExprLangType(node->GetLeftNode()) == "char")
        {
            left = Compile_CharToHeapString(left);
            m_heapValues.insert(left);
        }
        if (GetExprLangType(node->GetRightNode()) == "char")
        {
            right = Compile_CharToHeapString(right);
            m_heapValues.insert(right);
        }

        // string + string
        if (leftTy == strTy && rightTy == strTy)
        {
            llvm::Value* val = builder.CreateCall(m_runtime.concat, { left, right }, "strcatTmp");

            // free operands
            if (m_heapValues.contains(left))
            {
                builder.CreateCall(m_runtime.free, { left });
                m_heapValues.erase(left);
            }
            if (m_heapValues.contains(right))
            {
                builder.CreateCall(m_runtime.free, { right });
                m_heapValues.erase(right);
            }

            m_heapValues.insert(val);
            return val;
        }

        // string + int/double
        if (leftTy->isPointerTy() && (rightTy->isIntegerTy() || rightTy->isDoubleTy()))
        {
            llvm::Value* rightStr = IntToString(right);
            llvm::Value* val = builder.CreateCall(m_runtime.concat, { left, rightStr}, "strcatTmp");

            // free old stuff
            builder.CreateCall(m_runtime.free, { rightStr });
            m_heapValues.erase(rightStr);

            if (m_heapValues.contains(left))
            {
                builder.CreateCall(m_runtime.free, { left });
                m_heapValues.erase(left);
            }

            m_heapValues.insert(val);
            return val;
        }

        Error("Unsupported binary operation '+' on type: '{}' and '{}'\n", leftTyStr, rightTyStr);
        return nullptr;
    }
    if (op == TT_MUL)
    {
        // string * int or int * string
        //    Compile-time fold: if both operands are literal AST nodes -> no runtime loop, no allocation
        auto* leftStrLit  = dynamic_cast<StringNode*>(node->GetLeftNode().get());
        auto* rightStrLit = dynamic_cast<StringNode*>(node->GetRightNode().get());
        auto* leftNumLit  = dynamic_cast<NumberNode*>(node->GetLeftNode().get());
        auto* rightNumLit = dynamic_cast<NumberNode*>(node->GetRightNode().get());

        StringNode* strLit = leftStrLit ? leftStrLit : rightStrLit;
        NumberNode* numLit = leftStrLit ? rightNumLit : leftNumLit;

        if (strLit && numLit && std::holds_alternative<int>(numLit->GetToken().GetValue()))
        {
            int count = std::get<int>(numLit->GetToken().GetValue());
            const std::string piece = std::get<std::string>(strLit->GetToken().GetValue());

            std::string folded;
            folded.reserve(count > 0 ? piece.size() * static_cast<size_t>(count) : 0);
            for (int i = 0; i < count; ++i)
                folded += piece;

            return builder.CreateGlobalStringPtr(folded, "strMulConst", 0, module.get());
        }

        //    Runtime path
        llvm::Value* strVal = nullptr;
        llvm::Value* countVal = nullptr;
        if (leftTy->isPointerTy() && rightTy->isIntegerTy())
        {
            strVal = left;
            countVal = right;
        }
        else if (leftTy->isIntegerTy() && rightTy->isPointerTy())
        {
            strVal = right;
            countVal = left;
        }
        if (strVal && countVal)
        {
            llvm::Function* function = builder.GetInsertBlock()->getParent();
            llvm::Type* strTy = builder.getInt8Ty()->getPointerTo();

            // normalize count to i32
            if (countVal->getType() != builder.getInt32Ty())
                countVal = builder.CreateIntCast(countVal, builder.getInt32Ty(), true, "strMulCount");
            
            llvm::AllocaInst* resultAlloca = CreateEntryBlockAlloca("strMulResult", strTy);
            llvm::AllocaInst* counterAlloca = CreateEntryBlockAlloca("strMulCounter", builder.getInt32Ty());

            // empty string (no global constant) so every iteration's previous accumulator value is uniformly heap-owned and safe to free
            llvm::Value* initialBuf = builder.CreateCall(m_runtime.malloc, { llvm::ConstantInt::get(builder.getInt64Ty(), 1) }, "strMulInit");
            builder.CreateStore(llvm::ConstantInt::get(builder.getInt8Ty(), 0), initialBuf);
            builder.CreateStore(initialBuf, resultAlloca);
            builder.CreateStore(llvm::ConstantInt::get(builder.getInt32Ty(), 0), counterAlloca);

            llvm::BasicBlock* condBB = llvm::BasicBlock::Create(context, "strMulCond", function);
            llvm::BasicBlock* bodyBB = llvm::BasicBlock::Create(context, "strMulBody", function);
            llvm::BasicBlock* endBB = llvm::BasicBlock::Create(context, "strMulEnd", function);

            builder.CreateBr(condBB);

            // counter < count ?
            builder.SetInsertPoint(condBB);
            llvm::Value* counterVal = builder.CreateLoad(builder.getInt32Ty(), counterAlloca, "strMulCounterVal");
            llvm::Value* cond = builder.CreateICmpSLT(counterVal, countVal, "strMulLoopCond");
            builder.CreateCondBr(cond, bodyBB, endBB);

            // result = concat(result, str), counter++
            builder.SetInsertPoint(bodyBB);
            llvm::Value* prevResult = builder.CreateLoad(strTy, resultAlloca, "strMulPrev");
            llvm::Value* newResult = builder.CreateCall(m_runtime.concat, { prevResult, strVal }, "strMulConcat");
            builder.CreateCall(m_runtime.free, { prevResult });
            builder.CreateStore(newResult, resultAlloca);

            llvm::Value* nextCounter = builder.CreateAdd(builder.CreateLoad(builder.getInt32Ty(), counterAlloca, "strMulCounterVal2"),
            llvm::ConstantInt::get(builder.getInt32Ty(), 1), "strMulNext");

            builder.CreateStore(nextCounter, counterAlloca);
            builder.CreateBr(condBB);

            builder.SetInsertPoint(endBB);
            llvm::Value* finalResult = builder.CreateLoad(strTy, resultAlloca, "strMulFinal");

            // strVal was read, if it was itself an unbound heap temporary, free it now that the loop is done
            if (m_heapValues.contains(strVal))
            {
                builder.CreateCall(m_runtime.free, { strVal });
                m_heapValues.erase(strVal);
            }

            m_heapValues.insert(finalResult);
            return finalResult;
        }

        Error("Unsupported binary operation 'MUL' on type: '{}' and '{}'\n", leftTyStr, rightTyStr);
        return nullptr;
    }

    Error("Unknown binary operation: '{}'\n", op);
    return nullptr;
}

llvm::Value *Compiler::Compile_VarAccessNode(VarAccessNode *node)
{
    std::string name = std::get<std::string>(node->GetVarNameToken().GetValue());

    // compiler-builtin constants (true/false/null/math_pi/...) take priority over user variables, and are resolved before namespaced/user lookups.
    if (!node->GetIsNamespaced())
    {
        if (llvm::Constant* constant = m_builtins.FindConstant(name))
            return constant;
    }

    // namespaced access (module::variable)
    if (node->GetIsNamespaced())
    {
        const std::string namespaceName = node->GetNamespaceName().value();

        // struct fields access
        auto structIt = m_module->structs.varToType.find(namespaceName);
        if (structIt != m_module->structs.varToType.end())
        {
            if (m_module->structs.IsStructVar(namespaceName))
            {
                llvm::Type* fieldTy = nullptr;
                llvm::Value* fieldPtr = GetStructFieldPtr(namespaceName, name, fieldTy);
                if (!fieldPtr)
                    return nullptr;

                return builder.CreateLoad(fieldTy, fieldPtr, name);
            }
        }

        // module-variable access
        auto* importedModule = m_module->FindImport(namespaceName);
        if (!importedModule)
        {
            Error("Module-variable access error: Module '{}' not found\n", namespaceName);
            return nullptr;
        }

        auto varIt = importedModule->variables.find(name);
        if (varIt == importedModule->variables.end())
        {
            // a struct is no value, but using a private one should say so
            if (m_module->FindStruct(namespaceName + "::" + name).isPrivate)
                FindStruct(namespaceName + "::" + name);
            else
                Error("Module-variable access error: '{}' not found in module '{}'\n", name, namespaceName);

            Error("Module-variable access error: '{}' not found in module '{}'\n", name, namespaceName);
            return nullptr;
        }

        const VarInfo& info = varIt->second;

        if (!info.isPublic)
        {
            Error("Module-variable access error: '{}' is not public in module '{}' and therefore cannot be accessed\nDeclare it with '::' instead of ':' to make it public\n", name, namespaceName);
            return nullptr;
        }

        return builder.CreateLoad(info.Type(), info.Ptr(), name);
    }

    // normal non-namespaced access
    VarInfo* var = FindVariable(name);
    if (!var)
    {
        Error("Undefined variable: {}\n", name);
        return nullptr;
    }

    llvm::Value* val = builder.CreateLoad(var->Type(), var->Ptr(), name);

    // When used as a plain value e.g. passed on to an extern that expects the struct by value, dereference the pointer to get the struct itself
    if (val->getType()->isPointerTy() && m_module->structs.IsStructVar(name))
    {
        llvm::StructType* structTy = FindStruct(m_module->structs.varToType.at(name))->type;
        val = builder.CreateLoad(structTy, val, name + ".val");
    }

    return val;
}

llvm::Value *Compiler::Compile_VarAssignNode(VarAssignNode *node)
{
    std::string name = std::get<std::string>(node->GetVarNameToken().GetValue());

    // check if a variable is Declared inside a function as public
    if (node->GetIsDeclaration() && node->GetIsPublic() && m_functionScopeBase.has_value())
    {
        Error("VarAssign error: '{}', can't declare a variable as public while inside a function body\nDeclare a private variable just with a single ':' and the the type\n", name);
        return nullptr;
    }

    // top level only supports scalars and strings as globals for now, ToDo: Arrays
    if (!m_functionScopeBase.has_value() && node->GetStrictVarDatatype().has_value() && ParseArrayTypeName(node->GetStrictVarDatatype().value()))
    {
        Error("VarAssign error: '{}', arrays are not supported as top-level variables yet\n", name);
        return nullptr;
    }

    // struct field assignment (e.g. struct::structVar = 255)
    if (node->GetIsNamespaced())
    {
        const std::string ownerName = node->GetNamespaceName().value();

        if (!m_module->structs.IsStructVar(ownerName))
        {
            Error("VarAssign error: '{}' is not a struct variable\n", ownerName);
            return nullptr;
        }

        const std::string& structTypeName = m_module->structs.varToType.at(ownerName);
        const StructInfo* structInfo = FindStruct(structTypeName);
        if (!structInfo)
        {
            Error("VarAssign error: no fields for struct '{}'\n", structTypeName);
            return nullptr;
        }

        const auto& fields = structInfo->fields;
        int fieldIdx = -1;
        for (int i = 0; i < (int)fields.size(); ++i)
        {
            if (fields[i].attributeName == name)
            {
                fieldIdx = i;
                break;
            }
        }

        if (fieldIdx < 0)
        {
            Error("VarAssign error: field '{}' not found in struct '{}'\n", name, structTypeName);
            return nullptr;
        }

        if (structInfo->ListLenIndex(fieldIdx) >= 0)
        {
            Error("VarAssign error: '{}::{}' is a list; change it with append/pop/extend or by index\n", ownerName, name);
            return nullptr;
        }

        llvm::Value* rhs = CompileNode(node->GetValueNode());
        if (!rhs)
            return nullptr;

        VarInfo* ownerVar = FindVariable(ownerName);
        if (!ownerVar)
        {
            Error("VarAssign error: variable '{}' not found\n", ownerName);
            return nullptr;
        }

        llvm::StructType* structTy = structInfo->type;
        llvm::Value* fieldPtr;

        if (ownerVar->alloca->getAllocatedType()->isStructTy())
            fieldPtr = builder.CreateStructGEP(structTy, ownerVar->alloca, (unsigned)fieldIdx, name + "Ptr");
        else
        {
            llvm::Value* structPtr = builder.CreateLoad(ownerVar->alloca->getAllocatedType(), ownerVar->alloca, ownerName);
            fieldPtr =  builder.CreateStructGEP(structTy, structPtr, (unsigned)fieldIdx, name + "Ptr");
        }

        // widen an i32 RHS into whatever the field actually stores
        llvm::Type* fieldTy = structTy->getElementType((unsigned)fieldIdx);
        if (rhs->getType() != fieldTy)
        {
            if (rhs->getType()->isIntegerTy() && fieldTy->isIntegerTy())
                rhs = builder.CreateTruncOrBitCast(rhs, fieldTy, "fieldCast");
            else if (fieldTy->isFloatingPointTy() && rhs->getType()->isIntegerTy())
                rhs = builder.CreateSIToFP(rhs, fieldTy, "intToFp");
            else if (rhs->getType()->isDoubleTy() && fieldTy->isFloatTy())
                rhs = builder.CreateFPTrunc(rhs, fieldTy, "fpTrunc");
            else if (rhs->getType()->isFloatTy() && fieldTy->isDoubleTy())
                rhs = builder.CreateFPExt(rhs, fieldTy, "fpExt");
        }

        builder.CreateStore(rhs, fieldPtr);
        return rhs;
    }

    // array/list declaration with explicit type
    if (!node->GetIsNamespaced() && node->GetStrictVarDatatype().has_value())
    {
        auto arrayInfo = ParseArrayTypeName(node->GetStrictVarDatatype().value());
        if (arrayInfo.has_value())
            return Compile_ArrayDeclaration(node, name, arrayInfo.value());
    }

    // array/list declaration with an inferred type
    if (!node->GetIsNamespaced() && !node->GetStrictVarDatatype().has_value() && dynamic_cast<ListNode*>(node->GetValueNode().get()))
    {
        if (!node->GetIsDeclaration() && !FindVariable(name))
        {
            Error("Variable '{}' used before declaration; declare it with 'name : var = [...]'\n", name);
            return nullptr;
        }

        ArrayTypeInfo inferredInfo;
        inferredInfo.elementType = nullptr;
        inferredInfo.isDynamic = false;
        inferredInfo.fixedSize = 0;

        return Compile_ArrayDeclaration(node, name, inferredInfo);
    }

    // call to a local function that returns a '[dyn]' array: register the target variable as a tracked, heap-owned array
    if (!node->GetIsNamespaced())
    {
        if (auto* callNode = dynamic_cast<CallNode*>(node->GetValueNode().get()))
        {
            if (auto* calleeVa = dynamic_cast<VarAccessNode*>(callNode->GetNodeToCall().get()); calleeVa && !calleeVa->GetIsNamespaced())
            {
                std::string calleeName = std::get<std::string>(calleeVa->GetVarNameToken().GetValue());
                auto funcIt = m_module->functions.find(calleeName);
                if (funcIt != m_module->functions.end() && funcIt->second.returnArrayInfo.has_value())
                {
                    const ArrayTypeInfo& retArrInfo = *funcIt->second.returnArrayInfo;
                    llvm::AllocaInst* lengthAlloca = CreateEntryBlockAlloca(name + "Len", builder.getInt32Ty());

                    std::vector<llvm::Value*> args;
                    if (!Compile_CallArguments(funcIt->second.function, funcIt->second, calleeName, callNode, args))
                        return nullptr;

                    llvm::Value* resultPtr;
                    if (retArrInfo.isDynamic)
                    {
                        args.push_back(lengthAlloca); // hidden __outLen
                        resultPtr = builder.CreateCall(funcIt->second.function, args);
                    }
                    else
                    {
                        resultPtr = builder.CreateCall(funcIt->second.function, args);
                        builder.CreateStore(builder.getInt32((uint32_t)retArrInfo.fixedSize), lengthAlloca);
                    }

                    llvm::AllocaInst* alloca = CreateEntryBlockAlloca(name, resultPtr->getType());
                    builder.CreateStore(resultPtr, alloca);
                    SetVariable(name, { alloca, retArrInfo.isDynamic });
                    m_arrays[name] = { retArrInfo.elementType, true, retArrInfo.fixedSize, lengthAlloca, retArrInfo.elementTypeName };

                    return resultPtr;
                }
            }
        }
    }

    // struct instantiation (e.g. var red = Color)
    if (auto* varNode = dynamic_cast<VarAccessNode*>(node->GetValueNode().get()))
    {
        std::string typeName = std::get<std::string>(varNode->GetVarNameToken().GetValue());
        if (varNode->GetIsNamespaced())
            typeName = varNode->GetNamespaceName().value() + "::" + typeName;

        if (const StructInfo* structInfo = m_module->FindStruct(typeName).info)
        {
            VarInfo* existing = FindVariable(name);
            if (!node->GetIsDeclaration() && !existing)
            {
                Error("Variable '{}' used before declaration; declare it with 'name : var = {}'\n", name, typeName);
                return nullptr;
            }
        
            llvm::StructType* structTy = structInfo->type;
            llvm::AllocaInst* alloca;
        
            if (existing)
            {
                if (existing->alloca->getAllocatedType() != structTy)
                {
                    Error("Type mismatch: variable '{}' is not a '{}'\n", name, typeName);
                    return nullptr;
                }

                FreeStructListFields(name, *existing);
            
                alloca = existing->alloca;
            }
            else
            {
                alloca = CreateEntryBlockAlloca(name, structTy);
                SetVariable(name, { alloca, false });
            }
        
            builder.CreateStore(llvm::ConstantAggregateZero::get(structTy), alloca);
            m_module->structs.varToType[name] = typeName;
        
            return alloca;
        }
    }

    // normal assignment
    llvm::Value* value = CompileNode(node->GetValueNode(), true);
    if (!value) return nullptr;

    if (value->getType()->isVoidTy())
    {
        Error("Can't assign '{}' to a variable: it calls a procedure (': void')\n", node->GetValueNode()->Repr());
        return nullptr;
    }

    // enforce strict type annotation
    std::string declaredTypeName = "";
    if (node->GetIsDeclaration() && node->GetStrictVarDatatype().has_value())
    {
        declaredTypeName = node->GetStrictVarDatatype().value();
        llvm::Type* declaredTy = TryStringToLLVMType(declaredTypeName);

        if (!declaredTy)
        {
            Error("VarAssign error: unknown type '{}' for variable '{}'\n", declaredTypeName, name);
            return nullptr;
        }

        if (declaredTypeName == "char")
        {
            if (auto* strLiteral = dynamic_cast<StringNode*>(node->GetValueNode().get()))
            {
                auto str = std::get<std::string>(strLiteral->GetToken().GetValue());
                if (str.size() > 1)
                {
                    Error("Type mismatch: variable '{}' declared as 'char' but literal \"{}\" has length {} (must be at most 1)\n", name, str, str.size());
                    return nullptr;
                }
                value = builder.getInt8(str.empty() ? 0 : static_cast<uint8_t>(str[0]));
            }
            else if (value->getType() != declaredTy)
            {
                Error("Type mismatch: variable '{}' declared as 'char' but the assigned value is not a char\n", name);
                return nullptr;
            }
        }
        else if (value->getType() != declaredTy && declaredTy->isFloatingPointTy())
        {
            if (value->getType()->isIntegerTy())
                value = builder.CreateSIToFP(value, declaredTy, "intToFp");
            else if (value->getType()->isDoubleTy() && declaredTy->isFloatTy())
                value = builder.CreateFPTrunc(value, declaredTy, "fpTrunc");
            else if (value->getType()->isFloatTy() && declaredTy->isDoubleTy())
                value = builder.CreateFPExt(value, declaredTy, "fpExt");
        }
    }

    // "name : var = ..." carries no annotation, infer a language-level type name
    if (node->GetIsDeclaration() && declaredTypeName.empty())
    {
        std::string inferred = ResolveStaticTypeName(node->GetValueNode());
        if (inferred != "unknown")
            declaredTypeName = inferred;
    }

    // if RHS is a call to an extern that returns a struct, record the mapping
    if (value->getType()->isStructTy())
    {
        const std::string typeName = m_module->FindStructName(value->getType());
        if (!typeName.empty())
        {
            if (FindStruct(typeName)->HasListFields())
            {
                Error("VarAssign error: can't copy into '{}': struct '{}' owns lists\n", name, typeName);
                return nullptr;
            }

            m_module->structs.varToType[name] = typeName;
        }
    }
    
    llvm::Type* type = value->getType();
    llvm::AllocaInst* alloca = nullptr;
    bool isHeap = m_heapValues.contains(value);

    VarInfo* existing = FindVariable(name);

    // a declaration inside a function creates a new local, it does not write to a global of the same name
    if (existing && existing->global && node->GetIsDeclaration() && m_functionScopeBase.has_value())
        existing = nullptr;

    if (!existing)
    {
        if (!node->GetIsDeclaration())
        {
            Error("Variable '{}' used before declaration; use 'name : type = expr' to declare it\n", name);
            return nullptr;
        }

        // top level, needs a constant initializer
        if (!m_functionScopeBase.has_value())
        {
            auto* init = llvm::dyn_cast<llvm::Constant>(value);
            if (!init)
            {
                Error("VarAssign error: top-level variable '{}' needs a constant initializer\n", name);
                return nullptr;
            }

            auto* global = new llvm::GlobalVariable(*module, type, /*isConstant*/ false, node->GetIsPublic() ? llvm::GlobalValue::ExternalLinkage : llvm::GlobalValue::InternalLinkage, init, name);

            VarInfo info { nullptr, false, declaredTypeName };
            info.global = global;
            info.isPublic = node->GetIsPublic();

            SetVariable(name, info);
            return init;
        }

        // method level
        alloca = CreateEntryBlockAlloca(name, type);
        SetVariable(name, { alloca, isHeap, declaredTypeName });
    }
    else if (!m_functionScopeBase.has_value())
    {
        Error("VarAssign error: top-level variable '{}' is already declared\n", name);
        return nullptr;
    }
    else if (existing->global)
    {
        if (existing->global->getValueType() != type)
        {
            Error("Type mismatch for variable: '{}'\n", name);
            return nullptr;
        }

        // ToDo: memory leak fix
        // a global's owner is unknowable at compile time (it depends on which function ran first), so it's never freed
        // and never marked as heap-owned; reassigning a heap string leaks the old one instead of risking a free of a literal
        builder.CreateStore(value, existing->global);
        return value;
    }
    else
    {
        alloca = existing->alloca;

        // free whatever this variable currently owns before the store
        if (existing->isHeapAllocated)
        {
            llvm::Value* oldVal = builder.CreateLoad(alloca->getAllocatedType(), alloca, name + "Old");
            builder.CreateCall(m_runtime.free, { oldVal });
        }

        // update heap flag
        existing->isHeapAllocated = isHeap;
    }

    if (alloca->getAllocatedType() != type)
    {
        Error("Type mismatch for variable: '{}'\n", name);
        return nullptr;
    }

    builder.CreateStore(value, alloca);

    return value;
}

llvm::Value *Compiler::Compile_UnaryOpNode(UnaryOpNode *node)
{
    llvm::Value* val = CompileNode(node->GetNode());

    if (!val)
        return nullptr;

    std::string opToken = node->GetOpToken().GetType();
    llvm::Type* ty = val->getType();

    // INT
    if (ty->isIntegerTy())
    {
        if (opToken == TT_MINUS)
            return builder.CreateNeg(val, "negTmp");
        if (opToken == TT_PLUS)
            return val;

        if (node->GetOpToken().Matches(TT_KEYWORD, "not"))  // logical not
        {
            llvm::Value* cmp = builder.CreateICmpEQ(val, llvm::ConstantInt::get(ty, 0), "notTmp");

            // convert i1 to original integer type
            return builder.CreateIntCast(cmp, ty, false, "boolTmp");
        }

        Error("Unknown unary integer operator\n");
        return nullptr;
    }

    // FLOAT
    if (ty->isDoubleTy())
    {
        if (opToken == TT_MINUS)
            return builder.CreateFNeg(val, "fnegTmp");
        if (opToken == TT_PLUS)
            return val;

        if (node->GetOpToken().Matches(TT_KEYWORD, "not")) // logical not
        {
            llvm::Value* cmp = builder.CreateFCmpUEQ(val, llvm::ConstantFP::get(ty, 0.0), "fnotTmp");

            // bool to int32
            return builder.CreateIntCast(cmp, builder.getInt32Ty(), false, "boolTmp");
        }

        Error("Unknown unary float operator\n");
        return nullptr;
    }

    Error("Unsupported unary operator for type\n");
    return nullptr;
}

llvm::Value* Compiler::Compile_IfNode(IfNode* node, llvm::BasicBlock* existingMergeBB)
{
    llvm::Function* function = builder.GetInsertBlock()->getParent();

    // Reuse the caller's merge block if provided (elif/else-if chain)
    bool ownsMergeBB = (existingMergeBB == nullptr);
    llvm::BasicBlock* mergeBB = ownsMergeBB
        ? llvm::BasicBlock::Create(context, "ifcont")
        : existingMergeBB;

    llvm::BasicBlock* nextCondBB = nullptr;

    for (size_t i = 0; i < node->GetCases().size(); i++)
    {
        auto& ifCase = node->GetCases()[i];

        if (ifCase.GetCondition() == nullptr)
        {
            CompileNode(ifCase.GetExpr());
            builder.CreateBr(mergeBB);
            break;
        }

        llvm::BasicBlock* thenBB = llvm::BasicBlock::Create(context, "then", function);

        llvm::Value* cond = CompileNode(ifCase.GetCondition());
        cond = builder.CreateICmpNE(
            cond,
            llvm::ConstantInt::get(cond->getType(), 0),
            "ifcond"
        );

        bool isLastCase = (i == node->GetCases().size() - 1);
        if (isLastCase && !node->GetElseCase())
            nextCondBB = mergeBB;
        else
            nextCondBB = llvm::BasicBlock::Create(context, "else");

        builder.CreateCondBr(cond, thenBB, nextCondBB);

        builder.SetInsertPoint(thenBB);
        CompileNode(ifCase.GetExpr());
        builder.CreateBr(mergeBB);

        if (nextCondBB != mergeBB)
        {
            function->insert(function->end(), nextCondBB);
            builder.SetInsertPoint(nextCondBB);
        }
    }

    if (node->GetElseCase())
    {
        // If the else body is itself an if-chain, pass mergeBB down so it does not create a redundant ifcont of its own
        if (auto* elseIf = dynamic_cast<IfNode*>(node->GetElseCase().get()))
            Compile_IfNode(elseIf, mergeBB);
        else
        {
            CompileNode(node->GetElseCase());
            builder.CreateBr(mergeBB);
        }
    }

    // Only insert+own the block if we created it
    if (ownsMergeBB)
        function->insert(function->end(), mergeBB);

    builder.SetInsertPoint(mergeBB);
    return nullptr;
}

llvm::Value *Compiler::Compile_ForNode(ForNode *node)
{
    llvm::Function* function = builder.GetInsertBlock()->getParent();

    PushScope();

    std::string varName = std::get<std::string>(node->GetVarNameTok().GetValue());

    llvm::Value* startVal = CompileNode(node->GetStartValueNode());

    llvm::AllocaInst* alloca = CreateEntryBlockAlloca(varName, startVal->getType());
    builder.CreateStore(startVal, alloca);

    SetVariable(varName, { alloca, false });

    // Blocks
    llvm::BasicBlock* condBB = llvm::BasicBlock::Create(context, "for.cond", function);
    llvm::BasicBlock* bodyBB = llvm::BasicBlock::Create(context, "for.body", function);
    llvm::BasicBlock* stepBB = llvm::BasicBlock::Create(context, "for.step", function);
    llvm::BasicBlock* afterBB = llvm::BasicBlock::Create(context, "for.end", function);

    // Push loop context
    m_loopStack.push_back({ stepBB, afterBB });

    builder.CreateBr(condBB);

    // condition
    builder.SetInsertPoint(condBB);

    llvm::Value* currentVal = builder.CreateLoad(
        alloca->getAllocatedType(), alloca, varName);

    llvm::Value* endVal = CompileNode(node->GetEndValueNode());

    // get step for condition
    bool negativeStep = false;
    if (node->GetStepValueNode())
    {
        if (auto num = dynamic_cast<NumberNode*>(node->GetStepValueNode().get()))
        {
            auto val = num->GetToken().GetValue();

            if (std::holds_alternative<int>(val))
            {
                if (std::get<int>(val) == 0)
                {
                    Error("For loop step cannot be 0\n"); // would create infinite loop
                    return nullptr;
                }

                negativeStep = std::get<int>(val) < 0;
            }
        }
    }

    // build condition
    llvm::Value* cond;
    if (!negativeStep)
        cond = builder.CreateICmpSLE(currentVal, endVal);
    else
        cond = builder.CreateICmpSGE(currentVal, endVal);

    builder.CreateCondBr(cond, bodyBB, afterBB);

    // body
    builder.SetInsertPoint(bodyBB);

    if (node->GetBodyNode() != nullptr)
        CompileNode(node->GetBodyNode()); 

    // If body didn't already terminate (break/return)
    if (!builder.GetInsertBlock()->getTerminator())
        builder.CreateBr(stepBB);

    // step
    builder.SetInsertPoint(stepBB);

    llvm::Value* stepVal = node->GetStepValueNode()
        ? CompileNode(node->GetStepValueNode())
        : llvm::ConstantInt::get(builder.getInt32Ty(), 1);

    currentVal = builder.CreateLoad(alloca->getAllocatedType(), alloca, varName);
    llvm::Value* nextVal = builder.CreateAdd(currentVal, stepVal);

    builder.CreateStore(nextVal, alloca);
    builder.CreateBr(condBB);

    // after
    builder.SetInsertPoint(afterBB);

    m_loopStack.pop_back();
    PopScope();

    return nullptr;
}

llvm::Value *Compiler::Compile_WhileNode(WhileNode *node)
{
    llvm::Function* function = builder.GetInsertBlock()->getParent();

    PushScope();

    // Blocks
    llvm::BasicBlock* condBB = llvm::BasicBlock::Create(context, "while.cond", function);
    llvm::BasicBlock* bodyBB = llvm::BasicBlock::Create(context, "while.body", function);
    llvm::BasicBlock* afterBB = llvm::BasicBlock::Create(context, "while.end", function);

    // continue -> recheck condition
    // break -> exit loop
    m_loopStack.push_back({ condBB, afterBB });

    // Initial jump to condition
    builder.CreateBr(condBB);

    // condition
    builder.SetInsertPoint(condBB);

    llvm::Value* condVal = CompileNode(node->GetConditionNode());
    if (!condVal)
        return nullptr;

    llvm::Value* cond;

    // INT condition
    if (condVal->getType()->isIntegerTy())
        cond = builder.CreateICmpNE(condVal, llvm::ConstantInt::get(condVal->getType(), 0), "whilecond");
    else if (condVal->getType()->isDoubleTy())
        cond = builder.CreateFCmpONE(condVal, llvm::ConstantFP::get(condVal->getType(), 0.0), "whilecond");
    else
    {
        Error("Invalid while condition type\n");
        return nullptr;
    }

    builder.CreateCondBr(cond, bodyBB, afterBB);

    // body
    builder.SetInsertPoint(bodyBB);

    if (node->GetBodyNode() != nullptr)
        CompileNode(node->GetBodyNode());

    // if body didn't already terminate
    if (!builder.GetInsertBlock()->getTerminator())
        builder.CreateBr(condBB);

    // after
    builder.SetInsertPoint(afterBB);

    m_loopStack.pop_back();

    FreeLocalHeapValues();
    PopScope();

    return nullptr;
}

llvm::Value *Compiler::Compile_FuncDefNode(FuncDefNode *node)
{
    if (!node->GetVarNameTok().has_value())
    {
        Error("Codegen for anonymous functions not implemented yet!\n");
        return nullptr;
    }

    std::string name = std::get<std::string>(node->GetVarNameTok()->GetValue());

    std::unordered_map<std::string, llvm::Type*> paramArrayElemTypes;
    for (auto& argTok : node->ArgNameToks())
    {
        if (auto arrInfo = ParseArrayTypeName(argTok.typeName))
            paramArrayElemTypes[std::get<std::string>(argTok.argNameTok.GetValue())] = arrInfo->elementType;
    }

    const std::string retTypeName = node->GetReturnTypeName().value_or("void");

    llvm::Type* returnType = nullptr;
    std::optional<ArrayTypeInfo> returnArrayInfo;

    if (retTypeName == "void")
        returnType = llvm::Type::getVoidTy(context);
    else if (retTypeName == "var") // guess the return type
        returnType = InferenceReturnType(node->GetBodyNode(), node->GetShouldAutoReturn(), paramArrayElemTypes);
    else if (auto arrInfo = ParseArrayTypeName(retTypeName))
    {
        returnArrayInfo = arrInfo;
        returnType = llvm::PointerType::get(arrInfo->elementType, 0);
    }
    else if (const StructInfo* retStruct = FindStruct(retTypeName))
    {
        if (retStruct->HasListFields())
        {
            Error("func '{}': a struct with list fields can't be returned by value\n", name);
            return nullptr;
        }

        returnType = retStruct->type;
    }
    else
    {
        returnType = TryStringToLLVMType(retTypeName);
        if (!returnType)
        {
            Error("func '{}': unknown return type '{}'\n", name, retTypeName);
            return nullptr;
        }
    }

    const bool isProcedure = returnType->isVoidTy();
    const bool autoReturn = node->GetShouldAutoReturn() && !isProcedure;
    const bool isPublic = node->GetIsPublic();

    // 'main' still gives an exit code to the system even with ': void'
    if (isProcedure && (name == "main" || name == "Main"))
        returnType = builder.getInt32Ty();

    bool returnsDynArray = returnArrayInfo.has_value() && returnArrayInfo->isDynamic;

    // any struct-returning function uses a hidden pointer ("structRet") for its result, regardless of size
    llvm::StructType* structReturnStructTy = llvm::dyn_cast<llvm::StructType>(returnType);
    llvm::Type* llvmReturnType = structReturnStructTy ? llvm::Type::getVoidTy(context) : returnType;

    // scan the body for "param::field" usage to detect struct params
    std::vector<std::string> structParamTypes; // parallel to ArgNameToks; "" = not a struct
    std::vector<std::optional<ArrayTypeInfo>> arrayParamTypes; // parallel to ArgNameToks; nullopt = not an array
    std::vector<llvm::Type*> argTypes;

    if (structReturnStructTy)
        argTypes.push_back(llvm::PointerType::get(context, 0));

    for (auto& argTok : node->ArgNameToks())
    {
        auto arrInfo = ParseArrayTypeName(argTok.typeName);
        const StructInfo* paramStruct = arrInfo ? nullptr : FindStruct(argTok.typeName);
        const bool isStructParam = paramStruct != nullptr;
        llvm::Type* valueTy = (!arrInfo && !isStructParam) ? TryStringToLLVMType(argTok.typeName) : nullptr;

        if (isStructParam && !argTok.byReference && paramStruct->HasListFields())
        {
            Error("func '{}': struct '{}' owns lists and can't be copied by value; declare the parameter as 'ref'\n", name, argTok.typeName);
            return nullptr;
        }

        if (argTok.byReference)
        {
            const bool numeric = valueTy && (valueTy->isIntegerTy() || valueTy->isFloatingPointTy());
            if (!arrInfo && !isStructParam && !numeric)
            {
                Error("func '{}': 'ref' isn't supported for '{}' parameters (only numbers, bool, char, structs and arrays; a replaced string's ownership can't be tracked yet)\n", name, argTok.typeName);
                return nullptr;
            }
            if (argTok.defaultValueNode)
            {
                Error("func '{}': a 'ref' parameter can't have a default value\n", name);
                return nullptr;
            }
        }

        if (arrInfo)
        {
            structParamTypes.push_back("");
            arrayParamTypes.push_back(arrInfo);
            argTypes.push_back(llvm::PointerType::get(arrInfo->elementType, 0));

            // dynamic arrays carry their length at runtime, is passed as a hidden second LLVM parameter
            if (arrInfo->isDynamic)
            {
                argTypes.push_back(builder.getInt32Ty()); // length, by value
                if (argTok.byReference)
                {
                    // by-reference write-back targets: addresses of the CALLER's own buffer/length slots
                    argTypes.push_back(llvm::PointerType::get(llvm::PointerType::get(arrInfo->elementType, 0), 0));
                    argTypes.push_back(llvm::PointerType::get(builder.getInt32Ty(), 0));
                }
            }

            continue;
        }

        arrayParamTypes.push_back(std::nullopt);
        structParamTypes.push_back(isStructParam ? argTok.typeName : "");

        if (isStructParam)
            argTypes.push_back(llvm::PointerType::get(paramStruct->type, 0));
        else
        {
            if (!valueTy)
            {
                Error("func '{}': unknown parameter type '{}' for '{}'\n", name, argTok.typeName, std::get<std::string>(argTok.argNameTok.GetValue()));
                return nullptr;
            }
            argTypes.push_back(argTok.byReference ? llvm::PointerType::get(valueTy, 0) : valueTy); // 'ref': address of the caller's variable
        }
    }

    // hidden trailing parameter, where the caller wants this function's returned array's final length written
    if (returnsDynArray)
        argTypes.push_back(llvm::PointerType::get(builder.getInt32Ty(), 0));

    llvm::FunctionType* funcType = llvm::FunctionType::get(llvmReturnType, argTypes, false);

    // Resolve attributes
    bool isCDecl = false;
    bool generateNoBody = false;
    std::string llvmFunctionName = name;
    for (const auto& attr : node->GetAttributes())
    {
        if (attr.name == "cdecl")
        {
            isCDecl = true;
            if (attr.args.has_value())
            {
                if (attr.args.value().size() != 2)
                {
                    Error("cdecl requires 2 args: the C symbol name and a boolean indicating whether to omit the generated function body. Got {}\n", attr.args.value().size());
                    return nullptr;
                }

                llvmFunctionName = attr.args.value()[0];
                const std::string noBodyArg = attr.args.value()[1];
                if (noBodyArg != "true" && noBodyArg != "1" && noBodyArg != "false" && noBodyArg != "0")
                {
                    Error("cdecl second argument must be a boolean ('true', 'false', '1' or '0')");
                    return nullptr;
                }
                if (llvmFunctionName.empty())
                {
                    Error("func '{}': cdecl symbol name cannot be empty\n", name);
                    return nullptr;
                }

                generateNoBody = noBodyArg == "true" || noBodyArg == "1";
            }
        }
        else
            fmt::print(fmt::fg(fmt::color::yellow) | fmt::emphasis::bold, "Warning: unknow function attribute '" + attr.name + "'\n");
    }

    // Reuse an existing declaration/definition with the same symbol rather than letting LLVM silently uniquify the name. This also makes multiple
    // language-level declarations of the same C symbol share one LLVM function
    llvm::Function* func = module->getFunction(llvmFunctionName);
    if (func)
    {
        if (func->getFunctionType() != funcType)
        {
            Error("func '{}': symbol '{}' was already declared with a different signature\n", name, llvmFunctionName);
            return nullptr;
        }

        if (!generateNoBody && !func->isDeclaration())
        {
            Error("func '{}': symbol '{}' already has a function body\n", name, llvmFunctionName);
            return nullptr;
        }
    }
    else
    {
        func = llvm::Function::Create(funcType, llvm::GlobalValue::ExternalLinkage, llvmFunctionName, module.get());
    }

    if (isCDecl)
    {
        func->setCallingConv(llvm::CallingConv::C);
        func->setLinkage(llvm::GlobalVariable::ExternalLinkage);
    }

    // Handle bare-metal
    if (m_bareMetal)
    {
        func->addFnAttr(llvm::Attribute::NoImplicitFloat);
        func->addFnAttr(llvm::Attribute::NoRedZone);
    }

    if (structReturnStructTy)
        func->addParamAttr(0, llvm::Attribute::getWithStructRetType(context, structReturnStructTy));

    // record default-value expressions so calls with too few arguments can pull them in
    std::vector<std::shared_ptr<Node>> defaults;
    std::vector<std::string> paramTypeNames;
    std::vector<bool> paramByRef;
    for (auto& argTok : node->ArgNameToks())
    {
        defaults.push_back(argTok.defaultValueNode);
        paramTypeNames.push_back(argTok.typeName);
        paramByRef.push_back(argTok.byReference);
    }
    m_module->functions[name] = { func, std::move(defaults), std::move(paramTypeNames), std::move(paramByRef), returnArrayInfo, isPublic };

    // Extern-only cdecls are LLVM declarations. Do not create an entry block
    if (generateNoBody)
        return func;

    // Name arguments (the hidden structReturn pointer, if present, is always first and isn't in ArgNameToks)
    llvm::Value* structReturnPtr = nullptr;
    auto rawArg = func->args().begin();

    if (structReturnStructTy)
    {
        structReturnPtr = &(*rawArg);
        rawArg->setName("__sret");
        ++rawArg;
    }

    // Create entry
    llvm::BasicBlock* block = llvm::BasicBlock::Create(context, "entry", func);

    builder.SetInsertPoint(block);

    // New variable scope
    PushScope();
    std::optional<size_t> savedFunctionScopeBase = m_functionScopeBase;
    m_functionScopeBase = m_scopes.size() - 1;

    llvm::Value* savedStructRetPtr = m_currentStructRetPtr;
    m_currentStructRetPtr = structReturnPtr;

    // Store and allocate variables
    std::vector<PendingWriteBack> savedWriteBacks = std::move(m_pendingWriteBacks);
    m_pendingWriteBacks.clear();
    llvm::Value* savedReturnLenOutSlot = m_currentReturnLenOutSlot;
    m_currentReturnLenOutSlot = nullptr;

    const std::vector<ArgNameToken> argToks = node->ArgNameToks();
    for (size_t i = 0; i < argToks.size(); ++i)
    {
        const auto& argTok = argToks[i];
        const std::string paramName = std::get<std::string>(argTok.argNameTok.GetValue());
        const bool byReference = argTok.byReference;
        const bool scalarByRef = byReference && !arrayParamTypes[i].has_value() && structParamTypes[i].empty();

        // a by-value [dyn] parameter is a heap copy made by the caller: this scope owns it and frees it on exit
        const bool ownsBuffer = arrayParamTypes[i].has_value() && arrayParamTypes[i]->isDynamic && !byReference;

        llvm::Argument& mainArg = *rawArg;
        ++rawArg;
        mainArg.setName(paramName);

        if (scalarByRef)
        {
            // copy-in now, copy-out before every return (see FlushPendingWriteBacks)
            llvm::Type* valueTy = TryStringToLLVMType(argTok.typeName);
            llvm::AllocaInst* local = CreateEntryBlockAlloca(paramName, valueTy);
            builder.CreateStore(builder.CreateLoad(valueTy, &mainArg, paramName + "In"), local);
            SetVariable(paramName, { local, false });
            m_pendingWriteBacks.push_back({ local, &mainArg });
            continue;
        }

        llvm::AllocaInst* alloca = CreateEntryBlockAlloca(paramName, mainArg.getType());
        builder.CreateStore(&mainArg, alloca);
        SetVariable(paramName, { alloca, ownsBuffer });

        if (arrayParamTypes[i].has_value())
        {
            const ArrayTypeInfo& arrInfo = *arrayParamTypes[i];
            llvm::AllocaInst* lengthAlloca = CreateEntryBlockAlloca(paramName + "Len", builder.getInt32Ty());

            if (arrInfo.isDynamic)
            {
                // runtime length passed in with second LLVM parameter
                llvm::Argument& lenArg = *rawArg;
                ++rawArg;
                lenArg.setName(paramName + "Len");
                builder.CreateStore(&lenArg, lengthAlloca);

                if (byReference) // pass by reference
                {
                    // write-back targets: the addresses of the caller's own buffer/length slots
                    llvm::Argument& outBufSlotArg = *rawArg;
                    ++rawArg;
                    outBufSlotArg.setName(paramName + "OutBuf");

                    llvm::Argument& outLenSlotArg = *rawArg;
                    ++rawArg;
                    outLenSlotArg.setName(paramName + "OutLen");

                    m_pendingWriteBacks.push_back({ alloca, &outBufSlotArg });
                    m_pendingWriteBacks.push_back({ lengthAlloca, &outLenSlotArg });
                }
                // else (pass by value), nothing to do, 'ownsBuffer' above already made this scope free the copy on exit
            }
            else // fixed-size as compile-time constant
                builder.CreateStore(builder.getInt32((uint32_t)arrInfo.fixedSize), lengthAlloca);

            m_arrays[paramName] = { arrInfo.elementType, true, arrInfo.fixedSize, lengthAlloca, arrInfo.elementTypeName };
        }

        if (!structParamTypes[i].empty())
            m_module->structs.varToType[paramName] = structParamTypes[i];
    }

    if (returnsDynArray)
    {
        m_currentReturnLenOutSlot = &(*rawArg);
        rawArg->setName("__outLen");
        ++rawArg;
    }

    // Compile body
    llvm::Value* retVal = nullptr;
    if (node->GetBodyNode() != nullptr)
        retVal = CompileNode(node->GetBodyNode());
    else
        fmt::print(fmt::fg(fmt::color::yellow) | fmt::emphasis::bold, "Warning: func '" + name + "' has no body\n");

    if (autoReturn && retVal && retVal->getType()->isVoidTy())
    {
        Error("func '{}': the one-liner's expression calls a procedure and has no value. Declare ': void'\n", name);
        retVal = nullptr;
    }

    if (autoReturn && retVal)
        retVal = OwnedReturnArray(node->GetBodyNode(), retVal);

    // an owned array that is being returned changes hands: the caller frees it, not us
    if (returnsDynArray && autoReturn)
        if (auto* retVa = dynamic_cast<VarAccessNode*>(node->GetBodyNode().get()); retVa && !retVa->GetIsNamespaced())
            if (VarInfo* rv = FindVariable(std::get<std::string>(retVa->GetVarNameToken().GetValue())))
                rv->isHeapAllocated = false;

    // Free all localy created heap values at end of function & after an explicit 'return' the block is already terminated
    if (!builder.GetInsertBlock()->getTerminator())
        FreeLocalHeapValues();

    llvm::BasicBlock* currentBB = builder.GetInsertBlock();
    if (!currentBB->getTerminator())
    {
        FlushPendingWriteBacks();

        if (autoReturn && retVal)
        {
            if (structReturnPtr)
            {
                builder.CreateStore(retVal, structReturnPtr);
                builder.CreateRetVoid();
            }
            else
                builder.CreateRet(retVal);
        }
        else if (structReturnPtr)
        {
            builder.CreateStore(llvm::ConstantAggregateZero::get(structReturnStructTy), structReturnPtr);
            builder.CreateRetVoid();
        }
        else
        {
            if (returnsDynArray)
                builder.CreateStore(builder.getInt32(0), m_currentReturnLenOutSlot);

            if (returnType->isVoidTy())
                builder.CreateRetVoid();
            else
                builder.CreateRet(llvm::Constant::getNullValue(returnType));
        }
    }

    if (returnsDynArray && autoReturn && retVal && !builder.GetInsertBlock()->getTerminator())
        EmitReturnLenWriteBack(node->GetBodyNode());

    // Revert new variable scope
    PopScope();

    m_functionScopeBase = savedFunctionScopeBase;
    m_currentStructRetPtr = savedStructRetPtr;
    m_pendingWriteBacks = std::move(savedWriteBacks);
    m_currentReturnLenOutSlot = savedReturnLenOutSlot;

    llvm::verifyFunction(*func);

    return func;
}

llvm::Value *Compiler::Compile_CallNode(CallNode *node)
{
    auto varAccess = dynamic_cast<VarAccessNode*>(node->GetNodeToCall().get());
    if (!varAccess)
    {
        Error("Invalid function call!\n");
        return nullptr;
    }

    std::string name = std::get<std::string>(varAccess->GetVarNameToken().GetValue());

    // namespaced call (Module::function(args))
    if (varAccess->GetIsNamespaced())
    {
        const std::string namespaceName = varAccess->GetNamespaceName().value();

        // call function from extern .dll or .so file
        auto externModIt = m_module->libraries.find(namespaceName);
        if (externModIt != m_module->libraries.end())
        {
            auto externFuncIt = externModIt->second.functions.find(name);
            if (externFuncIt != externModIt->second.functions.end())
            {
                llvm::Function* externFunc = externFuncIt->second.function;
                llvm::FunctionType* externFunctTy = externFunc->getFunctionType();
                const AbiClassifier::FunctionAbi& abi = m_module->libraries[namespaceName].functions[name].abi;
                bool sysV = !llvm::Triple(module->getTargetTriple()).isOSWindows();

                std::vector<llvm::Value*> args;
                std::vector<std::pair<unsigned, llvm::StructType*>> byvalAttrs;
                llvm::AllocaInst* structReturnAlloca = nullptr;
                llvm::StructType* structReturnStructType = nullptr;

                if (abi.returnAbi.has_value() && abi.returnAbi->kind == AbiClassifier::PassKind::Indirect)
                {
                    const std::string& retTypeName = m_module->libraries[namespaceName].functions[name].returnTypeName;
                    structReturnStructType = FindStruct(retTypeName)->type;
                    structReturnAlloca = CreateEntryBlockAlloca("externSret", structReturnStructType);
                    args.push_back(structReturnAlloca);
                }

                for (size_t i = 0; i < node->GetArgNodes().size(); ++i)
                {
                    llvm::Value* argVal = CompileNode(node->GetArgNodes()[i]);
                    if (!argVal)
                        return nullptr;

                    bool isStructArg = i < abi.paramAbi.size() && abi.paramAbi[i].has_value();
                    if (!isStructArg)
                    {
                        args.push_back(argVal);
                        continue;
                    }

                    const AbiClassifier::StructAbiInfo& argAbi = *abi.paramAbi[i];

                    // argVal is already a loaded struct value, spill it so we have an address to coerce/copy from
                    llvm::AllocaInst* srcAlloca = CreateEntryBlockAlloca("externStructArg", argVal->getType());
                    builder.CreateStore(argVal, srcAlloca);

                    if (argAbi.kind == AbiClassifier::PassKind::Direct)
                        args.push_back(m_abi.CoerceForCall(srcAlloca, argAbi));
                    else if (sysV)
                    {
                        // MEMORY class: pass the address, marked byval so the backend copies it onto the stack the way the callee expects
                        unsigned paramIdx = static_cast<unsigned>(args.size());
                        args.push_back(srcAlloca);
                        byvalAttrs.emplace_back(paramIdx, llvm::cast<llvm::StructType>(argVal->getType()));
                    }
                    else
                    {
                        // Microsoft x64: large aggregates are passed by reference to a caller-owned copy
                        args.push_back(srcAlloca);
                    }
                }

                llvm::CallInst* call = builder.CreateCall(externFunc, args);

                if (structReturnAlloca)
                    call->addParamAttr(0, llvm::Attribute::getWithStructRetType(context, structReturnStructType));
                for (auto& [idx, structTy] : byvalAttrs)
                    call->addParamAttr(idx, llvm::Attribute::getWithByValType(context, structTy));

                if (externFunctTy->getReturnType()->isVoidTy())
                {
                    if (structReturnAlloca)
                        return builder.CreateLoad(structReturnStructType, structReturnAlloca, "externStructResult");
                    return llvm::ConstantInt::get(builder.getInt32Ty(), 0);
                }

                if (abi.returnAbi.has_value() && abi.returnAbi->kind == AbiClassifier::PassKind::Direct)
                {
                    const std::string& retTypeName = m_module->libraries[namespaceName].functions[name].returnTypeName;
                    llvm::StructType* retStructTy = FindStruct(retTypeName)->type;
                    return m_abi.Decoerce(call, retStructTy);
                }

                return call;
            }
        }

        // call function in separate module
        auto* importedModule = m_module->FindImport(namespaceName);
        if (!importedModule)
        {
            if (FindVariable(namespaceName) || namespaceName.find("::") != std::string::npos)
                return Compile_MemberCall(namespaceName, name, node);

            Error("Function calling in seperate Module error: Module '{}' not found\n", namespaceName);
            return nullptr;
        }

        auto funcIt = importedModule->functions.find(name);
        if (funcIt == importedModule->functions.end())
        {
            Error("Function calling in separate module error: Function '{}' not found in module '{}'\n", name, namespaceName);
            return nullptr;
        }

        FunctionInfo& funcInfo = funcIt->second;

        if (!funcInfo.isPublic)
        {
            Error("Function calling in separate module error: Function '{}' is not public in module '{}' and therefore cannot be executed\nDeclare it like \"{}(params) :: returnType\" to make it public\n", name, namespaceName, name);
            return nullptr;
        }

        llvm::Function* func = funcInfo.function;

        std::vector<llvm::Value*> args;

        // callee returns a struct via a hidden sret pointer -> allocate the destination and pass it first
        llvm::AllocaInst* structRetAlloca = nullptr;
        llvm::Type* structRetTy = nullptr;
        if (func->arg_size() > 0 && func->hasParamAttribute(0, llvm::Attribute::StructRet))
        {
            structRetTy = func->getParamStructRetType(0);
            structRetAlloca = CreateEntryBlockAlloca("sretTmp", structRetTy);
            args.push_back(structRetAlloca);
        }

        if (!Compile_CallArguments(func, funcInfo, namespaceName + "::" + name, node, args, namespaceName))
            return nullptr;

        llvm::CallInst* call = builder.CreateCall(func, args);
        if (structRetAlloca)
        {
            call->addParamAttr(0, llvm::Attribute::getWithStructRetType(context, structRetTy));
            return builder.CreateLoad(structRetTy, structRetAlloca, "structResult");
        }
        return call;
    }

    // Builtin compiletime functions
    if (const CompileTimeFunc* compileTime = m_builtins.FindCompileTimeFunc(name))
        return (*compileTime)(*this, node);

    // Builtin functions
    if (BuiltinFunction* builtin = m_builtins.FindFunction(name))
    {
        std::vector<llvm::Value*> args;
        std::vector<std::string> langTypes;
        for (auto& argNode : node->GetArgNodes())
        {
            llvm::Value* arg = CompileNode(argNode);
            if (!arg)
                return nullptr;

            args.push_back(arg);
            langTypes.push_back(GetExprLangType(argNode));
        }

        return builtin->CodegenWithTypes(builder, args, langTypes);
    }

    // Normal functions (user-defined)
    if (m_module->functions.find(name) == m_module->functions.end())
    {
        Error("Unknown function: '{}'!\n", name);
        return nullptr;
    }

    FunctionInfo& funcInfo = m_module->functions[name];
    llvm::Function* func = funcInfo.function;

    if (funcInfo.returnArrayInfo.has_value())
    {
        Error("Function '{}' returns a '[dyn]' array and can currently only be called as 'x : var = {}(...)'\n", name, name);
        return nullptr;
    }

    std::vector<llvm::Value*> args;

    // callee returns a struct via a hidden sret pointer -> allocate the destination and pass it first
    llvm::AllocaInst* sretAlloca = nullptr;
    llvm::Type* sretTy = nullptr;
    if (func->arg_size() > 0 && func->hasParamAttribute(0, llvm::Attribute::StructRet))
    {
        sretTy = func->getParamStructRetType(0);
        sretAlloca = CreateEntryBlockAlloca("sretTmp", sretTy);
        args.push_back(sretAlloca);
    }

    if (!Compile_CallArguments(func, funcInfo, name, node, args))
        return nullptr;

    llvm::CallInst* call = builder.CreateCall(func, args);
    if (sretAlloca)
    {
        call->addParamAttr(0, llvm::Attribute::getWithStructRetType(context, sretTy));
        return builder.CreateLoad(sretTy, sretAlloca, "structResult");
    }
    return call;
}

llvm::Value *Compiler::Compile_MemberCall(const std::string &ownerName, const std::string &methodName, CallNode *node)
{
    // 's::names::append(x)': the owner is a field of a struct variable, run the normal method on a local proxy
    // (the field's value copied in) and write the result back into the field afterwards
    if (ownerName.find("::") != std::string::npos && !FindVariable(ownerName))
    {
        const size_t sep = ownerName.find("::");
        const std::string structVar = ownerName.substr(0, sep);
        const std::string fieldName = ownerName.substr(sep + 2);

        if (fieldName.find("::") != std::string::npos || !m_module->structs.IsStructVar(structVar))
        {
            Error("Member method call error: '{}' is not a struct field (only 'variable::field::method' is supported)\n", ownerName);
            return nullptr;
        }

        const std::string structTypeName = m_module->structs.varToType.at(structVar);
        const auto& fields = FindStruct(structTypeName)->fields;
        auto fieldIt = std::find_if(fields.begin(), fields.end(), [&](const StructAttributeToken& f) { return f.attributeName == fieldName; });
        if (fieldIt == fields.end())
        {
            Error("Member method call error: field '{}' not found in struct '{}'\n", fieldName, structTypeName);
            return nullptr;
        }

        if (FindStruct(fieldIt->attributeType))
        {
            Error("Member method call error: '{}' is a struct; nested struct fields aren't supported yet\n", ownerName);
            return nullptr;
        }

        auto arr = ParseArrayTypeName(fieldIt->attributeType);

        // a fixed-size array field: its length is known and it can't grow
        if (arr && !arr->isDynamic)
        {
            if (methodName != "length")
            {
                Error("Member method call error: '{}::{}()' -> cannot change a fixed-size array\n", ownerName, methodName);
                return nullptr;
            }
            return llvm::ConstantInt::get(builder.getInt32Ty(), (uint64_t)arr->fixedSize);
        }

        llvm::Type* fieldTy = nullptr;
        llvm::Value* lenPtr = nullptr;
        llvm::Value* fieldPtr = GetStructFieldPtr(structVar, fieldName, fieldTy, nullptr, &lenPtr);
        if (!fieldPtr)
            return nullptr;

        // proxy variable holding a copy of the field
        llvm::AllocaInst* proxyAlloca = CreateEntryBlockAlloca(ownerName, fieldTy);
        builder.CreateStore(builder.CreateLoad(fieldTy, fieldPtr, fieldName), proxyAlloca);
        SetVariable(ownerName, { proxyAlloca, false });

        llvm::AllocaInst* proxyLen = nullptr;
        if (arr) // '[dyn]' list
        {
            proxyLen = CreateEntryBlockAlloca(ownerName + "Len", builder.getInt32Ty());
            builder.CreateStore(builder.CreateLoad(builder.getInt32Ty(), lenPtr, fieldName + "Len"), proxyLen);
            m_arrays[ownerName] = { arr->elementType, true, 0, proxyLen, arr->elementTypeName };
        }

        llvm::Value* result = Compile_MemberCall(ownerName, methodName, node); // finds the proxy now

        // write the (possibly reallocated) list back into the struct
        if (arr && methodName != "length")
        {
            builder.CreateStore(builder.CreateLoad(fieldTy, proxyAlloca, fieldName), fieldPtr);
            builder.CreateStore(builder.CreateLoad(builder.getInt32Ty(), proxyLen, fieldName + "Len"), lenPtr);
        }

        m_scopes.back().erase(ownerName);
        m_arrays.erase(ownerName);
        return result;
    }

    VarInfo* var = FindVariable(ownerName);
    if (!var)
    {
        Error("Member method call error: '{}' is not a known variable, module, or linked library\n", ownerName);
        return nullptr;
    }

    MemberCallContext ctx;
    ctx.ownerName = ownerName;
    ctx.ownerVar = var;
    ctx.node = node;

    auto arrIt = m_arrays.find(ownerName);
    if (arrIt != m_arrays.end())
    {
        ctx.typeName = "array";
        ctx.arrayInfo = &arrIt->second;
    }
    else if (m_module->structs.IsStructVar(ownerName))
    {
        ctx.typeName = m_module->structs.varToType.at(ownerName);
    }
    else if (var->Type()->isPointerTy())
    {
        ctx.typeName = "string";
    }
    else
    {
        Error("Member method call error: '{}' has no method '{}'\n", ownerName, methodName);
        return nullptr;
    }

    const MethodFunc* method = m_builtins.FindMemberMethod(ctx.typeName + "::" + methodName);
    if (!method)
    {
        Error("Member method call error: '{}' has no method '{}'\n", ctx.typeName, methodName);
        return nullptr;
    }

    return (*method)(*this, ctx);
}

llvm::Value *Compiler::Compile_ReturnNode(ReturnNode *node)
{
    if (!m_functionScopeBase)
    {
        Error("'return' is only allowed inside a function\n");
        m_hadError = true;
        return nullptr;
    }

    llvm::Type* retTy = builder.GetInsertBlock()->getParent()->getReturnType();
    const bool voidReturn = retTy->isVoidTy() && !m_currentStructRetPtr;

    if (node->GetNodeToReturn().has_value())
    {
        std::shared_ptr<Node> retExpr = node->GetNodeToReturn().value();

        if (voidReturn)
        {
            Error("A procedure (': void') can't return a value\n");
            return nullptr;
        }

        llvm::Value* val = CompileNode(retExpr);
        if (!val)
            return nullptr;

        if (val->getType()->isVoidTy())
        {
            Error("'return' needs a value, but '{}' calls a procedure (': void')\n", retExpr->Repr());
            return nullptr;
        }

        // returning a plain variable hands its buffer over to the caller, so it must not be freed here
        const VarInfo* keep = nullptr;
        if (auto* va = dynamic_cast<VarAccessNode*>(retExpr.get()); va && !va->GetIsNamespaced())
            keep = FindVariable(std::get<std::string>(va->GetVarNameToken().GetValue()));

        val = OwnedReturnArray(retExpr, val);
        if (!val)
            return nullptr;

        FlushPendingWriteBacks();
        if (m_currentReturnLenOutSlot)
            EmitReturnLenWriteBack(retExpr);

        FreeHeapValuesForReturn(keep, val);

        if (m_currentStructRetPtr)
        {
            builder.CreateStore(val, m_currentStructRetPtr);
            return builder.CreateRetVoid();
        }
        return builder.CreateRet(val);
    }

    if (m_currentReturnLenOutSlot)
    {
        Error("A function returning a '[dyn]' array must return an array\n");
        return nullptr;
    }

    FlushPendingWriteBacks();
    FreeHeapValuesForReturn(nullptr, nullptr);

    if (m_currentStructRetPtr || retTy->isVoidTy())
        return builder.CreateRetVoid();

    return builder.CreateRet(llvm::Constant::getNullValue(retTy));
}

llvm::Value *Compiler::Compile_ContinueNode(ContinueNode *node)
{
    if (m_loopStack.empty())
    {
        Error("Continue outside loop\n");
        return nullptr;
    }

    builder.CreateBr(m_loopStack.back().continueBB);

    // Create dead block so IR stays valid
    llvm::BasicBlock* deadBB = llvm::BasicBlock::Create(context, "aftercontinue", builder.GetInsertBlock()->getParent());
    builder.SetInsertPoint(deadBB);

    return nullptr;
}

llvm::Value *Compiler::Compile_BreakNode(BreakNode *node)
{
    if (m_loopStack.empty())
    {
        Error("Break outside loop\n");
        return nullptr;
    }

    builder.CreateBr(m_loopStack.back().breakBB);

    // Create dead block so IR stays valid
    llvm::BasicBlock* deadBB = llvm::BasicBlock::Create(context, "afterbreak", builder.GetInsertBlock()->getParent());
    builder.SetInsertPoint(deadBB);

    return nullptr;
}

llvm::Value *Compiler::Compile_ModuleNode(ModuleNode *node)
{
    std::filesystem::path filepath(std::get<std::string>(node->GetFilepathToken().GetValue()));

    // if path is relative, resolve it based on importing file's directory
    if (!filepath.is_absolute())
    {
        std::filesystem::path base(m_mainFilepath);
        filepath = base.parent_path() / filepath;
    }

    if (!std::filesystem::exists(filepath))
    {
        Error("Module not found: {}\n", filepath.string());
        return nullptr;
    }

    // normalize (e.g. resolve "..", ".")
    filepath = std::filesystem::canonical(filepath);

    // read source
    std::ifstream file(filepath);
    if (!file.is_open())
    {
        Error("Could not open module file: {}\n", filepath.string());
        return nullptr;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string fileContent = buffer.str();
    file.close();

    // info
    fmt::print(fmt::fg(fmt::color::cyan) | fmt::emphasis::bold, "Compiling ");
    std::cout << filepath.filename() << "\n";

    // lex source
    Lexer lexer(filepath.string(), fileContent);
    auto lexResult = lexer.MakeTokens();
    if (lexResult.error != nullptr)
    {
        Helper::PrintErrorString(lexResult.error.get());
        Error("Lexer error in module!\n");
        return nullptr;
    }

    // parse lexResult
    Parser parser(lexResult.tokens);
    auto parseResult = parser.Parse();
    parser.PrintWarnings();
    if (parseResult.HasError())
    {
        Helper::PrintErrorString(parseResult.GetErrorPtr());
        Error("Parser error in module!\n");
        return nullptr;
    }

    const std::string alias = node->GetAlias();

    m_modules.push_back(std::make_unique<ProgramModule>());
    ProgramModule* importer = m_module;
    importer->imports[alias] = m_modules.back().get();
    m_module = m_modules.back().get();

    // swap in the module's filepath so any nested #module directives inside this file resolve relative to *it*, not the importer
    std::string savedFilepath = m_mainFilepath;
    m_mainFilepath = filepath.string();

    // module-level code runs outside of any function
    auto savedScopes = std::move(m_scopes);
    auto savedFunctionScopeBase = m_functionScopeBase;
    m_scopes.clear();
    m_functionScopeBase.reset();

    CompileNode(parseResult.GetNode());

    m_scopes = std::move(savedScopes);
    m_functionScopeBase = savedFunctionScopeBase;

    m_mainFilepath = savedFilepath;
    m_module = importer;

    // info
    fmt::print(fmt::fg(fmt::color::lime_green) | fmt::emphasis::bold, "Compiled ");
    std::cout << filepath.filename() << "\n";

    return nullptr;
}

llvm::Value *Compiler::Compile_LinkNode(LinkNode *node)
{
    std::filesystem::path filepath(std::get<std::string>(node->GetFilepathToken().GetValue()));

    // resolve relative paths against the current source file
    if (!filepath.is_absolute())
    {
        std::filesystem::path base(m_mainFilepath);
        filepath = base.parent_path() / filepath;
    }

    if (!std::filesystem::exists(filepath))
    {
        Error("Link file not found: '{}'\n", filepath.string());
        return nullptr;
    }

    // normalize
    filepath = std::filesystem::canonical(filepath);

    m_module->libraries[node->GetAlias()].path = filepath.string();

    return nullptr;
}

llvm::Value *Compiler::Compile_ExternNode(ExternNode *node)
{
    const std::string& moduleAlias = node->GetModuleAlias();
    const std::string& functionName = node->GetFunctionName();
    const std::string& signature = node->GetSignature();

    // validate that the library was linked first
    if (m_module->libraries.find(moduleAlias) == m_module->libraries.end())
    {
        Error("Extern error: linked module alias '{}' not found. Did you forgot '#link \"lib.so\" as {}'\n", moduleAlias, moduleAlias);
        return nullptr;
    }

    // parse signature "returnType(arg1, arg2, ...)"
    auto openParen = signature.find('(');
    auto closeParen = signature.find(')');

    if (openParen == std::string::npos || closeParen == std::string::npos || closeParen < openParen)
    {
        Error("Extern error: invalid signature '{}' for function '{}'\n", signature, functionName);
        return nullptr;
    }

    std::string returnTypeString = signature.substr(0, openParen);
    std::string argsString = signature.substr(openParen + 1, closeParen - openParen - 1);

    // trim whitespace from the return type string
    auto trimStr = [](std::string& s) { s.erase(0, s.find_first_not_of(" \t")); s.erase(s.find_last_not_of(" \t") + 1); };
    trimStr(returnTypeString);

    // Logical (pre-ABI) types, the rest of the compiler reasons in terms of these
    // The real LLVM function signature is derived from these below via platform ABI classification
    llvm::Type* logicalReturnType;
    if (const StructInfo* retStruct = FindStruct(returnTypeString))
        logicalReturnType = static_cast<llvm::Type*>(retStruct->type);
    else
        logicalReturnType = StringToLLVMType(returnTypeString);

    std::vector<llvm::Type*> logicalArgTypes;
    std::vector<std::string> argTypeNames;
    if (!argsString.empty())
    {
        std::stringstream ss(argsString);
        std::string typeToken;
        while (std::getline(ss, typeToken, ','))
        {
            trimStr(typeToken);
            argTypeNames.push_back(typeToken);
            // Extern functions follow C ABI -> structs are passed by value, so map a struct name to its struct type, not a pointer
            const StructInfo* argStruct = FindStruct(typeToken);
            llvm::Type* argTy = argStruct ? static_cast<llvm::Type*>(argStruct->type) : StringToLLVMType(typeToken);
            logicalArgTypes.push_back(argTy);
        }
    }

    // lowering ABI: coerce struct-by-value types into whatever the real C ABI expects,
    // so calls match System V x86-64 (Linux .so) or Microsoft x64 (Windows .dll) regardless of struct size
    AbiClassifier::FunctionAbi abi;
    std::vector<llvm::Type*> abiArgTypes;
    std::vector<std::pair<unsigned, llvm::StructType*>> byvalIndices; // SysV only
    bool sysV = !llvm::Triple(module->getTargetTriple()).isOSWindows();

    llvm::Type* abiReturnType = logicalReturnType;
    if (auto* retStruct = llvm::dyn_cast<llvm::StructType>(logicalReturnType))
    {
        AbiClassifier::StructAbiInfo retAbi = m_abi.Classify(retStruct);
        abi.returnAbi = retAbi;

        if (retAbi.kind == AbiClassifier::PassKind::Direct)
        {
            abiReturnType = retAbi.coercedType;
        }
        else
        {
            abiReturnType = llvm::Type::getVoidTy(context);
            abiArgTypes.push_back(llvm::PointerType::get(context, 0)); // hidden sret pointer
        }
    }

    for (llvm::Type* argTy : logicalArgTypes)
    {
        if (auto* argStruct = llvm::dyn_cast<llvm::StructType>(argTy))
        {
            AbiClassifier::StructAbiInfo argAbi = m_abi.Classify(argStruct);
            abi.paramAbi.push_back(argAbi);

            if (argAbi.kind == AbiClassifier::PassKind::Direct)
            {
                abiArgTypes.push_back(argAbi.coercedType);
            }
            else
            {
                unsigned idx = static_cast<unsigned>(abiArgTypes.size());
                abiArgTypes.push_back(llvm::PointerType::get(context, 0));
                if (sysV) // Windows passes large structs as a plain pointer, no byval semantics
                    byvalIndices.emplace_back(idx, argStruct);
            }
        }
        else
        {
            abi.paramAbi.push_back(std::nullopt);
            abiArgTypes.push_back(argTy);
        }
    }

    // declare or reuse the function in the LLVM module
    llvm::Function* func = module->getFunction(functionName);
    if (!func)
    {
        llvm::FunctionType* funcType = llvm::FunctionType::get(abiReturnType, abiArgTypes, /*isVarArg=*/false);
        func = llvm::Function::Create(funcType, llvm::Function::ExternalLinkage, functionName, module.get());

        if (abi.returnAbi.has_value() && abi.returnAbi->kind == AbiClassifier::PassKind::Indirect)
            func->addParamAttr(0, llvm::Attribute::getWithStructRetType(context, llvm::cast<llvm::StructType>(logicalReturnType)));

        for (auto& [idx, structTy] : byvalIndices)
            func->addParamAttr(idx, llvm::Attribute::getWithByValType(context, structTy));
    }
    else
    {
        llvm::FunctionType* existing = func->getFunctionType();
        if (existing->getReturnType() != abiReturnType || existing->getNumParams() != abiArgTypes.size())
        {
            Error("Extern error: conflicting declarations for '{}'\n", functionName);
            return nullptr;
        }
    }

    m_module->libraries[moduleAlias].functions[functionName].function = func;
    m_module->libraries[moduleAlias].functions[functionName].returnTypeName = returnTypeString;
    m_module->libraries[moduleAlias].functions[functionName].paramTypeNames = argTypeNames;
    m_module->libraries[moduleAlias].functions[functionName].abi = abi;

    return nullptr;
}

llvm::Value *Compiler::Compile_StructDefNode(StructDefNode *node)
{
    std::string structName = std::get<std::string>(node->GetVarNameTok().GetValue());

    // avoid reregistering the same struct type
    if (m_module->structs.FindDefinition(structName))
    {
        fmt::print(fmt::fg(fmt::color::yellow) | fmt::emphasis::bold, "Struct warning: '" + structName + "' is already defined; Ignoring redefinition\n");
        return nullptr;
    }

    // build the ordered list of llvm field types
    std::vector<llvm::Type*> fieldTypes;
    int listFieldCount = 0;
    for (const auto& attr : node->GetAttributeToks())
    {
        if (auto arr = ParseArrayTypeName(attr.attributeType))
        {
            if (attr.defaultValueNode != nullptr)
            {
                Error("Struct '{}': array field '{}' can't have a default value yet\n", structName, attr.attributeName);
                return nullptr;
            }

            if (arr->isDynamic)
            {
                fieldTypes.push_back(llvm::PointerType::get(arr->elementType, 0)); // the buffer; its length is a hidden field below
                ++listFieldCount;
            }
            else
                fieldTypes.push_back(llvm::ArrayType::get(arr->elementType, arr->fixedSize)); // stored inline
        }
        else
            fieldTypes.push_back(StringToLLVMType(attr.attributeType));
    }

    // one hidden i32 length per '[dyn]' field, after all declared fields so every declared field keeps its index
    for (int i = 0; i < listFieldCount; ++i)
        fieldTypes.push_back(builder.getInt32Ty());

    // create a named (non-opaque) struct type in this context
    llvm::StructType* structType = llvm::StructType::create(context, fieldTypes, structName);

    m_module->structs.structDefinitions[structName] = { structType, node->GetAttributeToks(), node->GetIsPublic() };

    return nullptr;
}

void Compiler::EmitRuntimeAssert(llvm::Value *cond, const std::string &msg)
{
    if (m_bareMetal || !m_runtime.printf || !m_runtime.exit)
        return;

    llvm::Function* fn = builder.GetInsertBlock()->getParent();
    llvm::BasicBlock* failBB = llvm::BasicBlock::Create(context, "assert.fail", fn);
    llvm::BasicBlock* okBB   = llvm::BasicBlock::Create(context, "assert.ok", fn);

    builder.CreateCondBr(cond, okBB, failBB);

    builder.SetInsertPoint(failBB);
    llvm::Value* fmt = builder.CreateGlobalStringPtr("%s\n", "assertFmt");
    llvm::Value* message = builder.CreateGlobalStringPtr(msg, "assertMsg");
    builder.CreateCall(m_runtime.printf, { fmt, message });
    builder.CreateCall(m_runtime.exit, { builder.getInt32(1) });
    builder.CreateUnreachable();

    builder.SetInsertPoint(okBB);
}

void Compiler::PushScope()
{
    m_scopes.emplace_back();
}

void Compiler::PopScope()
{
    for (auto& [name, info] : m_scopes.back())
    {
        m_module->structs.varToType.erase(name);
        m_arrays.erase(name);
    }
    m_scopes.pop_back();
}

VarInfo *Compiler::FindVariable(const std::string &name)
{
    for (auto it = m_scopes.rbegin(); it != m_scopes.rend(); ++it)
    {
        if (it->contains(name))
            return &(*it)[name];
    }
    
    auto globalIt = m_module->variables.find(name);
    return globalIt == m_module->variables.end() ? nullptr : &globalIt->second;
}

void Compiler::SetVariable(const std::string &name, VarInfo info)
{
    // outside of any scope this is a module-level (global) variable
    if (m_scopes.empty())
        m_module->variables[name] = info;
    else
        m_scopes.back()[name] = info;
}

void Compiler::FlushPendingWriteBacks()
{
    for (auto& wb : m_pendingWriteBacks)
    {
        llvm::Value* cur = builder.CreateLoad(wb.local->getAllocatedType(), wb.local, "wb");
        builder.CreateStore(cur, wb.outSlot);
    }
}

// Writes the current length of the returned array into this function's hidden __outLen parameter
void Compiler::EmitReturnLenWriteBack(std::shared_ptr<Node> returnedNode)
{
    if (!m_currentReturnLenOutSlot)
        return;

    if (auto va = dynamic_cast<VarAccessNode*>(returnedNode.get()); va && !va->GetIsNamespaced())
    {
        std::string varName = std::get<std::string>(va->GetVarNameToken().GetValue());
        auto arrIt = m_arrays.find(varName);
        if (arrIt != m_arrays.end())
        {
            llvm::Value* curLen = builder.CreateLoad(builder.getInt32Ty(), arrIt->second.lengthAlloca, "retLen");
            builder.CreateStore(curLen, m_currentReturnLenOutSlot);
            return;
        }
    }

    Error("internal error: '[dyn]' return reached the length write-back without a tracked array\n");
}

// a fresh stack copy of a struct / fixed-size array, for by-value parameters
llvm::Value *Compiler::CopyToTemp(llvm::Type *ty, llvm::Value *srcPtr, const std::string &name)
{
    llvm::AllocaInst* tmp = CreateEntryBlockAlloca(name, ty);
    const llvm::DataLayout& dl = module->getDataLayout();
    llvm::Align align = dl.getABITypeAlign(ty);
    builder.CreateMemCpy(tmp, align, srcPtr, align, dl.getTypeAllocSize(ty));
    return tmp;
}

void Compiler::FreeLocalHeapValues()
{
    if (m_scopes.empty())
        return;

    auto& scope = m_scopes.back();

    for (auto& [name, info] : scope)
    {
        FreeStructListFields(name, info);

        if (!info.isHeapAllocated)
            continue;

        llvm::Value* loaded = builder.CreateLoad(info.alloca->getAllocatedType(), info.alloca, name);

        builder.CreateCall(m_runtime.free, { loaded });
    }
}

// frees every heap-owned local from the innermost scope down to the function's own scope, so an early
// 'return' doesn't leak. 'keep' is the variable being returned: its buffer is handed to the caller instead
// and anything whose buffer is the returned pointer (reached through another name) is skipped at runtime
void Compiler::FreeHeapValuesForReturn(const VarInfo *keep, llvm::Value *retVal)
{
    llvm::Function* fn = builder.GetInsertBlock()->getParent();
    const bool canAlias = retVal && retVal->getType()->isPointerTy();

    for (size_t s = m_scopes.size(); s-- > *m_functionScopeBase; )
    {
        for (auto& [name, info] : m_scopes[s])
        {
            FreeStructListFields(name, info);

            if (!info.isHeapAllocated || &info == keep)
                continue;

            llvm::Value* loaded = builder.CreateLoad(info.alloca->getAllocatedType(), info.alloca, name);

            if (!canAlias || !loaded->getType()->isPointerTy())
            {
                builder.CreateCall(m_runtime.free, { loaded });
                continue;
            }

            llvm::BasicBlock* freeBB = llvm::BasicBlock::Create(context, "retfree", fn);
            llvm::BasicBlock* contBB = llvm::BasicBlock::Create(context, "retfree.cont", fn);

            builder.CreateCondBr(builder.CreateICmpEQ(loaded, retVal), contBB, freeBB);

            builder.SetInsertPoint(freeBB);
            builder.CreateCall(m_runtime.free, { loaded });
            builder.CreateBr(contBB);

            builder.SetInsertPoint(contBB);
        }
    }
}

// frees the heap buffers of every '[dyn]' field of a struct local. A pointer to someone else's struct
void Compiler::FreeStructListFields(const std::string &name, const VarInfo &info)
{
    if (!info.alloca) // global
        return;

    auto typeIt = m_module->structs.varToType.find(name);
    auto* structTy = llvm::dyn_cast<llvm::StructType>(info.alloca->getAllocatedType());
    const StructInfo* structInfo = typeIt == m_module->structs.varToType.end() ? nullptr : FindStruct(typeIt->second);
    if (!structTy || !structInfo || !structInfo->HasListFields())
        return;

    const auto& fields = structInfo->fields;
    for (int i = 0; i < (int)fields.size(); ++i)
    {
        if (structInfo->ListLenIndex(i) < 0)
            continue;

        llvm::Value* bufPtr = builder.CreateStructGEP(structTy, info.alloca, (unsigned)i, fields[i].attributeName + "FreePtr");
        builder.CreateCall(m_runtime.free, { builder.CreateLoad(structTy->getElementType((unsigned)i), bufPtr, fields[i].attributeName) });
    }
}

std::string Compiler::ScanForStructParamUsage(const std::string &paramName, std::shared_ptr<Node> body)
{
    if (!body)
        return "";

    // paramName::field (read access)
    if (auto* va = dynamic_cast<VarAccessNode*>(body.get()))
    {
        if (va->GetIsNamespaced() && va->GetNamespaceName().value() == paramName)
        {
            std::string fieldName = std::get<std::string>(va->GetVarNameToken().GetValue());
            for (auto& [typeName, structInfo] : m_module->structs.structDefinitions)
            {
                for (auto& field : structInfo.fields)
                {
                    if (field.attributeName == fieldName)
                        return typeName;
                }
            }
        }
        return "";
    }

    // paramName::field = value (write access)
    if (auto* assign = dynamic_cast<VarAssignNode*>(body.get()))
    {
        if (assign->GetIsNamespaced() && assign->GetNamespaceName().value() == paramName)
        {
            std::string fieldName = std::get<std::string>(assign->GetVarNameToken().GetValue());
            for (auto& [typeName, structInfo] : m_module->structs.structDefinitions)
            {
                for (auto& field : structInfo.fields)
                {
                    if (field.attributeName == fieldName)
                        return typeName;
                }
            }
        }
        if (auto r = ScanForStructParamUsage(paramName, assign->GetValueNode()); !r.empty())
            return r;
        return "";
    }

    // --- recurse into child nodes ---

    if (auto* list = dynamic_cast<ListNode*>(body.get()))
    {
        for (auto& elem : list->GetElementNodes())
            if (auto r = ScanForStructParamUsage(paramName, elem); !r.empty())
                return r;
        return "";
    }

    if (auto* call = dynamic_cast<CallNode*>(body.get()))
    {
        // whole-value forwarding
        if (auto* callee = dynamic_cast<VarAccessNode*>(call->GetNodeToCall().get());
            callee && callee->GetIsNamespaced())
        {
            const std::string ns = callee->GetNamespaceName().value();
            const std::string fnName = std::get<std::string>(callee->GetVarNameToken().GetValue());

            auto externIt = m_module->libraries.find(ns);
            if (externIt != m_module->libraries.end() && externIt->second.functions.count(fnName))
            {
                auto argNodes = call->GetArgNodes();
                auto& paramTypeNames = m_module->libraries[ns].functions[fnName].paramTypeNames;

                for (size_t i = 0; i < argNodes.size() && i < paramTypeNames.size(); ++i)
                {
                    auto* va = dynamic_cast<VarAccessNode*>(argNodes[i].get());
                    if (va && !va->GetIsNamespaced() && std::get<std::string>(va->GetVarNameToken().GetValue()) == paramName && FindStruct(paramTypeNames[i]))
                        return paramTypeNames[i];
                }
            }
        }

        for (auto& arg : call->GetArgNodes())
            if (auto r = ScanForStructParamUsage(paramName, arg); !r.empty())
                return r;
        return "";
    }

    if (auto* bin = dynamic_cast<BinOpNode*>(body.get()))
    {
        if (auto r = ScanForStructParamUsage(paramName, bin->GetLeftNode());  !r.empty()) return r;
        if (auto r = ScanForStructParamUsage(paramName, bin->GetRightNode()); !r.empty()) return r;
        return "";
    }

    if (auto* un = dynamic_cast<UnaryOpNode*>(body.get()))
        return ScanForStructParamUsage(paramName, un->GetNode());

    if (auto* ret = dynamic_cast<ReturnNode*>(body.get()))
        return ret->GetNodeToReturn().has_value()
                   ? ScanForStructParamUsage(paramName, ret->GetNodeToReturn().value())
                   : "";

    if (auto* ifNode = dynamic_cast<IfNode*>(body.get()))
    {
        for (auto& c : ifNode->GetCases())
            if (auto r = ScanForStructParamUsage(paramName, c.GetExpr()); !r.empty())
                return r;
        if (ifNode->GetElseCase())
            return ScanForStructParamUsage(paramName, ifNode->GetElseCase());
        return "";
    }

    if (auto* whileNode = dynamic_cast<WhileNode*>(body.get()))
    {
        if (auto r = ScanForStructParamUsage(paramName, whileNode->GetConditionNode()); !r.empty())
            return r;
        return ScanForStructParamUsage(paramName, whileNode->GetBodyNode());
    }

    if (auto* forNode = dynamic_cast<ForNode*>(body.get()))
        return ScanForStructParamUsage(paramName, forNode->GetBodyNode());

    return "";
}

llvm::Type *Compiler::GetLogicalFunctionReturnType(llvm::Function *func)
{
    if (func->arg_size() > 0 && func->hasParamAttribute(0, llvm::Attribute::StructRet))
        return func->getParamStructRetType(0);
    return func->getReturnType();
}

// returns the LLVM type a single expression will produce. 'locals' carries variable types tracked by InferReturnTypeBlock
llvm::Type *Compiler::InferenceExprType(std::shared_ptr<Node> node, const LocalTypeMap &locals, const std::unordered_map<std::string, llvm::Type *> &paramArrayElemTypes)
{
    if (!node)
        return builder.getInt32Ty();

    // if literals
    if (dynamic_cast<NumberNode*>(node.get()))
        return builder.getInt32Ty();

    if (dynamic_cast<StringNode*>(node.get()))
        return llvm::PointerType::get(builder.getInt8Ty(), 0);

    // ListNode (array literals)
    if (dynamic_cast<ListNode*>(node.get()))
        return llvm::PointerType::get(builder.getInt8Ty(), 0);

    // unary operation (same type as operand)
    if (auto u = dynamic_cast<UnaryOpNode*>(node.get()))
        return InferenceExprType(u->GetNode(), locals, paramArrayElemTypes);

    // binary operation (ptr if either side is ptr)
    if (auto b = dynamic_cast<BinOpNode*>(node.get()))
    {
        llvm::Type* L = InferenceExprType(b->GetLeftNode(),  locals, paramArrayElemTypes);
        llvm::Type* R = InferenceExprType(b->GetRightNode(), locals, paramArrayElemTypes);
        if (L->isPointerTy() || R->isPointerTy())
            return llvm::PointerType::get(builder.getInt8Ty(), 0);
        else
            return builder.getInt32Ty();
    }

    // variable access
    if (auto va = dynamic_cast<VarAccessNode*>(node.get()))
    {
        std::string name = std::get<std::string>(va->GetVarNameToken().GetValue());

        // 0. compiler constants
        if (!va->GetIsNamespaced())
        {
            if (llvm::Constant* constant = m_builtins.FindConstant(name))
                return constant->getType();
        }
 
        // 1. pre-pass local map (variables assigned above this point in the body)
        auto it = locals.find(name);
        if (it != locals.end())
            return it->second;
 
        // 2. already-compiled outer scope allocas (e.g. captured from enclosing func)
        VarInfo* var = FindVariable(name);
        if (var)
            return var->Type();

        // this function's own array parameter, used bare (e.g. 'return nameList') rather than indexed which is not registered in m_arrays/FindVariable yet at inference time
        auto paramArrIt = paramArrayElemTypes.find(name);
        if (paramArrIt != paramArrayElemTypes.end())
            return llvm::PointerType::get(paramArrIt->second, 0);
 
        return builder.getInt32Ty();
    }

    // function call: use the callee's declared return type
    if (auto call = dynamic_cast<CallNode*>(node.get()))
    {
        if (auto va = dynamic_cast<VarAccessNode*>(call->GetNodeToCall().get()))
        {
            if (va->GetIsNamespaced())
            {
                const std::string namespaceName = va->GetNamespaceName().value();
                std::string calleeName = std::get<std::string>(va->GetVarNameToken().GetValue());

                // extern (C ABI) function: use the logical return-type name recorded at #extern-declaration time,
                // the LLVM function's actual return type may be ABI-coerced or indirect and no longer matches the language-level type
                auto externModIt = m_module->libraries.find(namespaceName);
                if (externModIt != m_module->libraries.end() && externModIt->second.functions.count(calleeName))
                {
                    const std::string& retTypeName = m_module->libraries[namespaceName].functions[calleeName].returnTypeName;
                    if (const StructInfo* retStruct = FindStruct(retTypeName))
                        return retStruct->type;
                    return StringToLLVMType(retTypeName);
                }

                // cross-module Eugen++ function
                auto* importedModule = m_module->FindImport(namespaceName);
                if (importedModule && importedModule->functions.count(calleeName))
                    return GetLogicalFunctionReturnType(importedModule->functions.at(calleeName).function);

                return builder.getInt32Ty();
            }

            std::string name = std::get<std::string>(va->GetVarNameToken().GetValue());
            auto it = m_module->functions.find(name);
            if (it != m_module->functions.end())
                return GetLogicalFunctionReturnType(it->second.function);
        }
        return builder.getInt32Ty(); // forward/unknown call, assume i32
    }

    // index: use the type from the element
    if (auto idx = dynamic_cast<IndexGetNode*>(node.get()))
    {
        if (auto listVa = dynamic_cast<VarAccessNode*>(idx->GetListNode().get()); listVa && !listVa->GetIsNamespaced())
        {
            std::string listName = std::get<std::string>(listVa->GetVarNameToken().GetValue());

            // this function's own array parameter -> not registered in m_arrays yet at inference time
            auto paramIt = paramArrayElemTypes.find(listName);
            if (paramIt != paramArrayElemTypes.end())
                return paramIt->second;
        }

        std::string elemLangType = GetExprLangType(node);
        if (!elemLangType.empty())
        {
            llvm::Type* t = StringToLLVMType(elemLangType);
            if (t)
                return t;
        }
        return builder.getInt32Ty();
    }
 
    return builder.getInt32Ty();
}

//  Arrow functions (autoReturn=true):  body IS the expression.
//  Block functions (autoReturn=false): walk statements for return.
llvm::Type *Compiler::InferenceReturnType(std::shared_ptr<Node> body, bool autoReturn, const std::unordered_map<std::string, llvm::Type *> &paramArrayElemTypes)
{
    if (autoReturn)
        return InferenceExprType(body, {}, paramArrayElemTypes); // body = single expr, no locals needed
 
    LocalTypeMap locals;
    llvm::Type* t = InferenceReturnTypeBlock(body, locals, paramArrayElemTypes);
    return t ? t : llvm::Type::getVoidTy(context);
}

// walks the body of a block function. Tracks VarAssignNodes into 'locals' so subsequent expression inference can resolve variable types without compiled allocas
llvm::Type *Compiler::InferenceReturnTypeBlock(std::shared_ptr<Node> node, LocalTypeMap &locals, const std::unordered_map<std::string, llvm::Type *> &paramArrayElemTypes)
{
    if (!node)
        return nullptr;
 
    // explicit return statement
    if (auto ret = dynamic_cast<ReturnNode*>(node.get()))
    {
        if (ret->GetNodeToReturn().has_value())
            return InferenceExprType(ret->GetNodeToReturn().value(), locals, paramArrayElemTypes);
        return nullptr;
    }
 
    // statement list (ListNode used as block body)
    if (auto list = dynamic_cast<ListNode*>(node.get()))
    {
        for (auto& stmt : list->GetElementNodes())
        {
            // track variable assignments so later stmts can use the type
            if (auto assign = dynamic_cast<VarAssignNode*>(stmt.get()))
            {
                std::string varName = std::get<std::string>(assign->GetVarNameToken().GetValue());
                locals[varName] = InferenceExprType(assign->GetValueNode(), locals, paramArrayElemTypes);
                continue;
            }
 
            // a 'return <value>' here or in nested control flow
            if (llvm::Type* t = InferenceReturnTypeBlock(stmt, locals, paramArrayElemTypes))
                return t;
        }
 
        return nullptr; // no explicit return found
    }
 
    // control flow: recurse into branches
    if (auto ifNode = dynamic_cast<IfNode*>(node.get()))
    {
        for (auto& c : ifNode->GetCases())
        {
            if (llvm::Type* t = InferenceReturnTypeBlock(c.GetExpr(), locals, paramArrayElemTypes))
                return t;
        }
        
        return InferenceReturnTypeBlock(ifNode->GetElseCase(), locals, paramArrayElemTypes);
    }
 
    if (auto forNode = dynamic_cast<ForNode*>(node.get()))
        return InferenceReturnTypeBlock(forNode->GetBodyNode(), locals, paramArrayElemTypes);
 
    if (auto whileNode = dynamic_cast<WhileNode*>(node.get()))
        return InferenceReturnTypeBlock(whileNode->GetBodyNode(), locals, paramArrayElemTypes);
 
    return nullptr;
}

llvm::Function *Compiler::DeclareExternalFunction(const std::string &symbolName, llvm::Type *returnType, std::vector<llvm::Type *> paramTypes, bool isVarArg)
{
    llvm::FunctionType* funcType = llvm::FunctionType::get(returnType, paramTypes, isVarArg);
    return llvm::Function::Create(funcType, llvm::Function::ExternalLinkage, symbolName, module.get());
}

void Compiler::DeclareRuntimeFunctions()
{
    llvm::Type* i8p    = builder.getInt8Ty()->getPointerTo();
    llvm::Type* i32    = builder.getInt32Ty();
    llvm::Type* i64    = builder.getInt64Ty();
    llvm::Type* voidTy = llvm::Type::getVoidTy(context);

    if (m_bareMetal)
    {
        // create own strlen when no libc, because of frequent ussage in baremetal programs
        auto* strlenTy = llvm::FunctionType::get(i64, { i8p }, false);
        m_runtime.strlen = llvm::Function::Create(strlenTy, llvm::GlobalValue::InternalLinkage, "__epp_strlen",module.get());
        m_runtime.strlen->addFnAttr(llvm::Attribute::NoImplicitFloat);
        m_runtime.strlen->addFnAttr(llvm::Attribute::NoRedZone);

        llvm::Argument* str = m_runtime.strlen->getArg(0);
        str->setName("str");

        llvm::BasicBlock* entryBB = llvm::BasicBlock::Create(context, "entry", m_runtime.strlen);
        llvm::BasicBlock* loopBB  = llvm::BasicBlock::Create(context, "loop", m_runtime.strlen);
        llvm::BasicBlock* stepBB  = llvm::BasicBlock::Create(context, "step", m_runtime.strlen);
        llvm::BasicBlock* doneBB  = llvm::BasicBlock::Create(context, "done", m_runtime.strlen);

        llvm::IRBuilder<> strlenBuilder(context);
        strlenBuilder.SetInsertPoint(entryBB);
        llvm::AllocaInst* lenSlot = strlenBuilder.CreateAlloca(i64, nullptr, "len");
        strlenBuilder.CreateStore(llvm::ConstantInt::get(i64, 0), lenSlot);
        strlenBuilder.CreateBr(loopBB);

        strlenBuilder.SetInsertPoint(loopBB);
        llvm::Value* len = strlenBuilder.CreateLoad(i64, lenSlot, "index");
        llvm::Value* charPtr = strlenBuilder.CreateGEP(builder.getInt8Ty(), str, len, "charPtr");
        llvm::Value* ch = strlenBuilder.CreateLoad(builder.getInt8Ty(), charPtr, "ch");
        llvm::Value* isNull = strlenBuilder.CreateICmpEQ(ch, llvm::ConstantInt::get(builder.getInt8Ty(), 0), "isNull");
        strlenBuilder.CreateCondBr(isNull, doneBB, stepBB);

        strlenBuilder.SetInsertPoint(stepBB);
        llvm::Value* nextLen = strlenBuilder.CreateAdd(len, llvm::ConstantInt::get(i64, 1), "nextLen");
        strlenBuilder.CreateStore(nextLen, lenSlot);
        strlenBuilder.CreateBr(loopBB);

        strlenBuilder.SetInsertPoint(doneBB);
        strlenBuilder.CreateRet(len);

        return; // return because of lack of libc
    }

    m_runtime.exit = DeclareExternalFunction("exit", voidTy, { i32 });
    m_runtime.concat = DeclareExternalFunction("concat", i8p, { i8p, i8p });
    m_runtime.intToStr = DeclareExternalFunction("int_to_string", i8p, { i32 });
    m_runtime.free = DeclareExternalFunction("free", voidTy, { i8p });
    m_runtime.printf = DeclareExternalFunction("printf", i32, { i8p }, true);
    m_runtime.malloc = DeclareExternalFunction("malloc", i8p, { i64 });
    m_runtime.strlen = DeclareExternalFunction("strlen", i64, { i8p });
}

void Compiler::RegisterBuiltins()
{
    // # constants
    {
        m_builtins.constants["true"] = llvm::ConstantInt::get(builder.getInt1Ty(), 1);
        m_builtins.constants["false"] = llvm::ConstantInt::get(builder.getInt1Ty(), 0);

        m_builtins.constants["null"] = llvm::ConstantPointerNull::get(llvm::PointerType::get(builder.getInt8Ty(), 0));

        m_builtins.constants["math_pi"] = llvm::ConstantFP::get(builder.getDoubleTy(), 3.141592653589793);
    }

    // # compile-time functions
    {
        m_builtins.AddCompileTime("type_of", 1, [](Compiler& c, CallNode* node) -> llvm::Value*
        {
            std::shared_ptr<Node> arg = node->GetArgNodes()[0];

            // checks if type_of(method()) or type_of(...::method()) is passed in
            if (NodeContainsCall(arg))
            {
                std::cerr << "type_of: the argument must not contain a function or method call. type_of never evaluates its argument, so the call would silently not run\n";
                return nullptr;
            }

            std::string typeName = c.ResolveStaticTypeName(arg);
            if (typeName == "unknown")
            {
                std::cerr << "type_of: could not determine the type of the argument at compile time\n";
                return nullptr;
            }
            
            return c.builder.CreateGlobalStringPtr(typeName, "typeOfTmp");
        });
    }

    // # member methods
    {
        // string::length()
        m_builtins.AddMemberMethod("string", "length", [](Compiler& c, MemberCallContext& ctx) -> llvm::Value*
        {
            if (!ctx.node->GetArgNodes().empty())
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::length()' takes no arguments\n";
                return nullptr;
            }
            llvm::Value* strVal = c.builder.CreateLoad(ctx.ownerVar->Type(), ctx.ownerVar->Ptr(), ctx.ownerName);
            llvm::Value* len64 = c.builder.CreateCall(c.m_runtime.strlen, { strVal }, ctx.ownerName + "Len");
            return c.builder.CreateTrunc(len64, c.builder.getInt32Ty(), ctx.ownerName + "LenI32");
        });
        
        // arr::length()
        m_builtins.AddMemberMethod("array", "length", [](Compiler& c, MemberCallContext& ctx) -> llvm::Value*
        {
            if (!ctx.node->GetArgNodes().empty())
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::length()' takes no arguments\n";
                return nullptr;
            }

            // read the runtime counter
            if (ctx.arrayInfo->isDynamic)
                return c.builder.CreateLoad(c.builder.getInt32Ty(), ctx.arrayInfo->lengthAlloca, ctx.ownerName + "Len");

            // compile-time constant
            return llvm::ConstantInt::get(c.builder.getInt32Ty(), (uint64_t)ctx.arrayInfo->length);
        });

        // arr::append(x) dyn arrays: Reallocs to exactly (length+1) elements each call
        m_builtins.AddMemberMethod("array", "append", [](Compiler& c, MemberCallContext& ctx) -> llvm::Value*
        {
            if (!ctx.arrayInfo->isDynamic)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::append()' -> cannot append to a fixed-size array\n";
                return nullptr;
            }
            if (ctx.node->GetArgNodes().size() != 1)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::append()' -> expects 1 argument\n";
                return nullptr;
            }

            llvm::Type* elemTy = ctx.arrayInfo->elementType;
            llvm::Value* newElem = c.CompileNode(ctx.node->GetArgNodes()[0]);
            if (!newElem)
                return nullptr;
            if (newElem->getType() != elemTy && newElem->getType()->isIntegerTy() && elemTy->isIntegerTy())
                newElem = c.builder.CreateIntCast(newElem, elemTy, true, "appendElemCast");
            if (newElem->getType() != elemTy)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::append()' -> element type mismatch\n";
                return nullptr;
            }

            const llvm::DataLayout& dl = c.module->getDataLayout();
            llvm::Constant* elemSize = llvm::ConstantInt::get(c.builder.getInt64Ty(), dl.getTypeAllocSize(elemTy));

            llvm::Value* curLen   = c.builder.CreateLoad(c.builder.getInt32Ty(), ctx.arrayInfo->lengthAlloca, ctx.ownerName + "Len");
            llvm::Value* newLen   = c.builder.CreateAdd(curLen, c.builder.getInt32(1), ctx.ownerName + "NewLen");
            llvm::Value* curLen64 = c.builder.CreateZExt(curLen, c.builder.getInt64Ty());
            llvm::Value* newLen64 = c.builder.CreateZExt(newLen, c.builder.getInt64Ty());

            llvm::Value* newRaw  = c.builder.CreateCall(c.m_runtime.malloc, { c.builder.CreateMul(newLen64, elemSize) }, ctx.ownerName + "Raw");
            llvm::Value* newBase = c.builder.CreateBitCast(newRaw, llvm::PointerType::get(elemTy, 0), ctx.ownerName + "Ptr");
            llvm::Value* oldBase = c.builder.CreateLoad(llvm::PointerType::get(elemTy, 0), ctx.ownerVar->alloca, ctx.ownerName);

            llvm::Align align(dl.getABITypeAlign(elemTy));
            c.builder.CreateMemCpy(newBase, align, oldBase, align, c.builder.CreateMul(curLen64, elemSize));

            llvm::Value* elemPtr = c.builder.CreateGEP(elemTy, newBase, curLen, ctx.ownerName + "AppendPtr");
            c.builder.CreateStore(newElem, elemPtr);

            llvm::Value* oldRaw = c.builder.CreateBitCast(oldBase, c.builder.getInt8Ty()->getPointerTo(), ctx.ownerName + "OldRaw");
            c.builder.CreateCall(c.m_runtime.free, { oldRaw });
            c.m_heapValues.erase(oldBase);
            c.m_heapValues.insert(newBase);

            c.builder.CreateStore(newBase, ctx.ownerVar->alloca);
            c.builder.CreateStore(newLen, ctx.arrayInfo->lengthAlloca);

            return newLen;
        });

        // arr::pop_back() dyn arrays: Removes and returns the last element
        m_builtins.AddMemberMethod("array", "pop_back", [](Compiler& c, MemberCallContext& ctx) -> llvm::Value*
        {
            if (!ctx.arrayInfo->isDynamic)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::pop_back()' -> cannot pop from a fixed-size array\n";
                return nullptr;
            }
            if (!ctx.node->GetArgNodes().empty())
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::pop_back()' -> takes no arguments\n";
                return nullptr;
            }

            llvm::Type* elemTy = ctx.arrayInfo->elementType;
            llvm::Value* curLen = c.builder.CreateLoad(c.builder.getInt32Ty(), ctx.arrayInfo->lengthAlloca, ctx.ownerName + "Len");
            llvm::Value* newLen = c.builder.CreateSub(curLen, c.builder.getInt32(1), ctx.ownerName + "NewLen");

            llvm::Value* base = c.builder.CreateLoad(llvm::PointerType::get(elemTy, 0), ctx.ownerVar->alloca, ctx.ownerName);
            llvm::Value* elemPtr = c.builder.CreateGEP(elemTy, base, newLen, ctx.ownerName + "PopPtr");
            llvm::Value* popped = c.builder.CreateLoad(elemTy, elemPtr, ctx.ownerName + "Popped");

            c.builder.CreateStore(newLen, ctx.arrayInfo->lengthAlloca);

            return popped;
        });

        m_builtins.AddMemberMethod("array", "pop", [](Compiler& c, MemberCallContext& ctx) -> llvm::Value*
        {
            if (!ctx.arrayInfo->isDynamic)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::pop()' -> cannot pop from a fixed-size array\n";
                return nullptr;
            }
            if (ctx.node->GetArgNodes().size() != 1)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::pop()' -> takes in 1 argument as index\n";
                return nullptr;
            }

            llvm::Value* index = c.CompileNode(ctx.node->GetArgNodes()[0]);
            if (!index)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::pop()' -> could not compile the index to an llvm::Value\n";
                return nullptr;
            }
            if (index->getType() != c.builder.getInt32Ty())
            {
                index = c.builder.CreateIntCast(index, c.builder.getInt32Ty(), true, "idxCast");
            }

            llvm::Value* curLen = c.builder.CreateLoad(c.builder.getInt32Ty(), ctx.arrayInfo->lengthAlloca, ctx.ownerName + "Len");

            // Bounds check: 0 <= index < curLen
            llvm::Value* inBounds = c.builder.CreateICmpULT(index, curLen, "inBounds");
            c.EmitRuntimeAssert(inBounds, "Runtime error: index out of bounds in '" + ctx.ownerName + "::pop()'");

            llvm::Type* elemTy = ctx.arrayInfo->elementType;
            llvm::Value* newLen = c.builder.CreateSub(curLen, c.builder.getInt32(1), ctx.ownerName + "NewLen");

            llvm::Value* base = c.builder.CreateLoad(llvm::PointerType::get(elemTy, 0), ctx.ownerVar->alloca, ctx.ownerName);

            llvm::Value* popPtr = c.builder.CreateGEP(elemTy, base, index, ctx.ownerName + "PopPtr");
            llvm::Value* popped = c.builder.CreateLoad(elemTy, popPtr, ctx.ownerName + "Popped");

            llvm::Value* nextIdx = c.builder.CreateAdd(index, c.builder.getInt32(1), "nextIdx");
            llvm::Value* srcPtr = c.builder.CreateGEP(elemTy, base, nextIdx, "shiftSrc");

            llvm::Value* elemsToMove = c.builder.CreateSub(newLen, index, "elemsToMove");

            const llvm::DataLayout& dl = c.module->getDataLayout();
            uint64_t elemSizeBytes = dl.getTypeAllocSize(elemTy);
            llvm::Align elemAlign = dl.getABITypeAlign(elemTy);

            llvm::Value* elemsToMove64 = c.builder.CreateZExt(elemsToMove, c.builder.getInt64Ty(), "elemsToMove64");
            llvm::Value* bytesToMove = c.builder.CreateMul(elemsToMove64, c.builder.getInt64(elemSizeBytes), "bytesToMove");

            c.builder.CreateMemMove(popPtr, elemAlign, srcPtr, elemAlign, bytesToMove);

            c.builder.CreateStore(newLen, ctx.arrayInfo->lengthAlloca);

            return popped;
        });

        // arr::extend(other) dyn arrays only. `other` must be another array variable of the same element type (fixed/dyn)
        // Returns the new length
        m_builtins.AddMemberMethod("array", "extend", [](Compiler& c, MemberCallContext& ctx) -> llvm::Value*
        {
            if (!ctx.arrayInfo->isDynamic)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::extend()' -> cannot extend a fixed-size array\n";
                return nullptr;
            }
            if (ctx.node->GetArgNodes().size() != 1)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::extend()' -> expects 1 argument (another array)\n";
                return nullptr;
            }

            auto* otherVA = dynamic_cast<VarAccessNode*>(ctx.node->GetArgNodes()[0].get());
            if (!otherVA || otherVA->GetIsNamespaced())
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::extend()' -> argument must be another array variable\n";
                return nullptr;
            }
            std::string otherName = std::get<std::string>(otherVA->GetVarNameToken().GetValue());

            VarInfo* otherVar = c.FindVariable(otherName);
            auto otherIt = c.m_arrays.find(otherName);
            if (!otherVar || otherIt == c.m_arrays.end())
            {
                std::cerr << "Method error: '" << otherName << "' is not a known array variable\n";
                return nullptr;
            }

            ArrayInfo& otherInfo = otherIt->second;
            llvm::Type* elemTy = ctx.arrayInfo->elementType;
            if (otherInfo.elementType != elemTy)
            {
                std::cerr << "Method error: '" << ctx.ownerName << "::extend()' -> element type mismatch with '" << otherName << "'\n";
                return nullptr;
            }

            const llvm::DataLayout& dl = c.module->getDataLayout();
            llvm::Constant* elemSize = llvm::ConstantInt::get(c.builder.getInt64Ty(), dl.getTypeAllocSize(elemTy));
            llvm::Align align(dl.getABITypeAlign(elemTy));

            llvm::Value* curLen = c.builder.CreateLoad(c.builder.getInt32Ty(), ctx.arrayInfo->lengthAlloca, ctx.ownerName + "Len");
            llvm::Value* otherLen = otherInfo.isDynamic
                ? static_cast<llvm::Value*>(c.builder.CreateLoad(c.builder.getInt32Ty(), otherInfo.lengthAlloca, otherName + "Len"))
                : static_cast<llvm::Value*>(llvm::ConstantInt::get(c.builder.getInt32Ty(), (uint64_t)otherInfo.length));

            llvm::Value* newLen = c.builder.CreateAdd(curLen, otherLen, ctx.ownerName + "NewLen");
            llvm::Value* curLen64   = c.builder.CreateZExt(curLen, c.builder.getInt64Ty());
            llvm::Value* otherLen64 = c.builder.CreateZExt(otherLen, c.builder.getInt64Ty());
            llvm::Value* newLen64   = c.builder.CreateZExt(newLen, c.builder.getInt64Ty());

            llvm::Value* newRaw  = c.builder.CreateCall(c.m_runtime.malloc, { c.builder.CreateMul(newLen64, elemSize) }, ctx.ownerName + "Raw");
            llvm::Value* newBase = c.builder.CreateBitCast(newRaw, llvm::PointerType::get(elemTy, 0), ctx.ownerName + "Ptr");
            llvm::Value* oldBase = c.builder.CreateLoad(llvm::PointerType::get(elemTy, 0), ctx.ownerVar->alloca, ctx.ownerName);

            c.builder.CreateMemCpy(newBase, align, oldBase, align, c.builder.CreateMul(curLen64, elemSize));

            llvm::Value* otherBase = c.GetArrayElementPtr(otherVar->alloca, elemTy, otherInfo.length, otherInfo.isDynamic,
                                                            c.builder.getInt32(0), otherName);
            llvm::Value* destPtr = c.builder.CreateGEP(elemTy, newBase, curLen, ctx.ownerName + "ExtendDestPtr");
            c.builder.CreateMemCpy(destPtr, align, otherBase, align, c.builder.CreateMul(otherLen64, elemSize));

            llvm::Value* oldRaw = c.builder.CreateBitCast(oldBase, c.builder.getInt8Ty()->getPointerTo(), ctx.ownerName + "OldRaw");
            c.builder.CreateCall(c.m_runtime.free, { oldRaw });
            c.m_heapValues.erase(oldBase);
            c.m_heapValues.insert(newBase);

            c.builder.CreateStore(newBase, ctx.ownerVar->alloca);
            c.builder.CreateStore(newLen, ctx.arrayInfo->lengthAlloca);

            return newLen;
        });
    }

    // # functions
    {
        if (m_bareMetal)
        return; // they require libc

        llvm::Type* i8p    = builder.getInt8Ty()->getPointerTo();
        llvm::Type* i32    = builder.getInt32Ty();
        llvm::Type* i64    = builder.getInt64Ty();
        llvm::Type* voidTy = llvm::Type::getVoidTy(context);

        const bool isWindows = llvm::Triple(module->getTargetTriple()).isOSWindows();
        llvm::Function* systemFunc = DeclareExternalFunction("system", i32, { i8p });

        auto& functions = m_builtins.functions;
        functions["free"]       = std::make_unique<BuiltinFree>(m_runtime.free);
        functions["print"]      = std::make_unique<BuiltinPrint>(m_runtime.printf, false);
        functions["println"]    = std::make_unique<BuiltinPrint>(m_runtime.printf, true);
        functions["input_str"]  = std::make_unique<BuiltinInputStr>(DeclareExternalFunction("input_str", i8p, {}));
        functions["input_num"]  = std::make_unique<BuiltinInputNum>(DeclareExternalFunction("input_num", i32, {}));
        functions["clear"]      = std::make_unique<BuiltinClear>(systemFunc, isWindows);
        functions["system"]     = std::make_unique<BuiltinSystem>(systemFunc);
        functions["random"]     = std::make_unique<BuiltinRandom>(DeclareExternalFunction("rand", i32, {}));
        functions["randomize"]  = std::make_unique<BuiltinRandomize>(DeclareExternalFunction("srand", voidTy, { i32 }), DeclareExternalFunction("time", i64, { i64->getPointerTo() }));
    }
}

llvm::AllocaInst *Compiler::CreateEntryBlockAlloca(const std::string &name, llvm::Type *type)
{
    llvm::Function* func = builder.GetInsertBlock()->getParent();
    
    llvm::IRBuilder<> tmpBuilder(&func->getEntryBlock(), func->getEntryBlock().begin());

    return tmpBuilder.CreateAlloca(type, nullptr, name);
}

llvm::Value *Compiler::IntToString(llvm::Value *val)
{
    llvm::Value* intToStrVal = builder.CreateCall(m_runtime.intToStr, { val }, "intStrTmp");
    m_heapValues.insert(intToStrVal);
    return intToStrVal;
}

const StructInfo *Compiler::FindStruct(const std::string &typeName)
{
    auto lookup = m_module->FindStruct(typeName);
    if (lookup.isPrivate)
    {
        const size_t sep = typeName.rfind("::");
        const std::string alias = typeName.substr(0, sep);
        const std::string structName = typeName.substr(sep + 2);

        Error("Struct '{}' is not public in module '{}' and therefore cannot be used\nDeclare it like \"{} :: struct\" to make it public\n", structName, alias, structName);
    }

    return lookup.info;
}

// Supported primitive names:
//   bool                        -> i8 (C ABI width)
//   u8 / i8
//   u16 / i16
//   u32 / i32
//   int                         -> i32
//   u64 / i64
//   f16
//   f32
//   f64
//   float                       -> f32
//   double                      -> f64
//   string                      -> ptr (i8*)
//   char                        -> i8
//   void                        -> void
//   <StructName>                -> ptr to the registered StructType
llvm::Type *Compiler::StringToLLVMType(const std::string &typeName)
{
    if (llvm::Type* ty = TryStringToLLVMType(typeName))
        return ty;

    Error("StringToLLVMType: unknown type '{}'\n", typeName);

    return builder.getInt32Ty();
}

// Silent lookup: returns nullptr for an unknown type name
llvm::Type *Compiler::TryStringToLLVMType(const std::string &typeName)
{
    // 8-bit integers (bool is stored as i8 here)
    if (typeName == "bool" || typeName == "u8" || typeName == "i8" || typeName == "char")
        return builder.getInt8Ty();

    // 16-bit integers
    if (typeName == "u16" || typeName == "i16")
        return builder.getInt16Ty();

    // 32-bit integers
    if (typeName == "int" || typeName == "i32" || typeName == "u32")
        return builder.getInt32Ty();

    // 64-bit integers
    if (typeName == "i64" || typeName == "u64")
        return builder.getInt64Ty();

    // 16-bit floating-point
    if (typeName == "f16")
        return builder.getHalfTy(); // 16-bit IEEE half

    // 32-bit floating-point
    if (typeName == "f32" || typeName == "float")
        return builder.getFloatTy(); // 32-bit IEEE float

    if (typeName == "double" || typeName == "f64")
        return builder.getDoubleTy();

    // pointer-like / strings
    if (typeName == "string")
        return llvm::PointerType::get(builder.getInt8Ty(), 0);

    // void
    if (typeName == "void")
        return llvm::Type::getVoidTy(context);

    // named struct defined earlier. Passed by pointer when used as a parameter
    if (const StructInfo* structInfo = FindStruct(typeName))
        return llvm::PointerType::get(structInfo->type, 0);

    return nullptr;
}

std::string Compiler::LLVMTypeToString(llvm::Type *type)
{
    if (!type)              return "unknown";
    if (type->isVoidTy())   return "void";
    if (type->isFloatTy())  return "float";
    if (type->isDoubleTy()) return "double";

    if (auto* intTy = llvm::dyn_cast<llvm::IntegerType>(type))
    {
        if (intTy->getBitWidth() == 1)
            return "bool";
        else
            return "int" + std::to_string(intTy->getBitWidth());
    }

    if (type->isStructTy())
    {
        std::string structName = m_module->structs.NameOf(type);
        return structName.empty() ? "struct" : structName;
    }

    if (type->isPointerTy())
        return "string";

    return "unknown";
}

bool Compiler::IsNumericTypeName(const std::string &typeName)
{
    llvm::Type* ty = TryStringToLLVMType(typeName);
    return ty && (ty->isIntegerTy() || ty->isFloatingPointTy());
}

bool Compiler::ArgTypeCompatible(const std::string &declaredType, const std::string &actualType)
{
    if (declaredType.empty() || actualType.empty() || actualType == "unknown")
        return true;

    if (declaredType == actualType)
        return true;

    auto declaredArr = ParseArrayTypeName(declaredType);
    auto actualArr   = ParseArrayTypeName(actualType);
    if (declaredArr.has_value() || actualArr.has_value())
    {
        if (!declaredArr.has_value() || !actualArr.has_value())
            return false;
        return declaredArr->elementTypeName == actualArr->elementTypeName;
    }

    return IsNumericTypeName(declaredType) && IsNumericTypeName(actualType);
}

llvm::Value *Compiler::Compile_CharToHeapString(llvm::Value *charVal)
{
    llvm::Value* raw = builder.CreateCall(m_runtime.malloc, { builder.getInt64(2) }, "charStrRaw");
    builder.CreateStore(charVal, raw);

    llvm::Value* nulPtr = builder.CreateGEP(builder.getInt8Ty(), raw, builder.getInt32(1));
    builder.CreateStore(builder.getInt8(0), nulPtr);

    return raw;
}

llvm::Value *Compiler::Compile_CharArrayFromString(VarAssignNode *node, const std::string &name, ArrayTypeInfo& info)
{
    llvm::Value* rhs = CompileNode(node->GetValueNode());
    if (!rhs)
        return nullptr;

    if (rhs->getType() != builder.getInt8Ty()->getPointerTo())
    {
        Error("Array variable '{}' (char[{}]) must be initialized with a list literal or a string-valued expression\n", name, info.fixedSize);
        return nullptr;
    }

    llvm::Value* srcLen64 = builder.CreateCall(m_runtime.strlen, { rhs }, name + "InitLen");
    llvm::Value* srcLen32 = builder.CreateTrunc(srcLen64, builder.getInt32Ty(), name + "InitLenI32");
    EmitRuntimeAssert(builder.CreateICmpEQ(srcLen32, builder.getInt32(info.fixedSize)), "'" + name + "' expects exactly " + std::to_string(info.fixedSize) + " character(s)");

    VarInfo* existing = FindVariable(name);
    llvm::ArrayType* arrTy = llvm::ArrayType::get(builder.getInt8Ty(), (uint64_t)info.fixedSize);
    llvm::AllocaInst* alloca;

    if (existing)
        alloca = existing->alloca;
    else
    {
        alloca = CreateEntryBlockAlloca(name, arrTy);
        SetVariable(name, { alloca, false });
    }

    for (int i = 0; i < info.fixedSize; i++)
    {
        llvm::Value* srcPtr = builder.CreateGEP(builder.getInt8Ty(), rhs, builder.getInt32(i), name + "InitSrc");
        llvm::Value* byteVal = builder.CreateLoad(builder.getInt8Ty(), srcPtr, name + "InitByte");
        llvm::Value* dstPtr = builder.CreateGEP(arrTy, alloca, { builder.getInt32(0), builder.getInt32(i) }, name + "InitDst");
        builder.CreateStore(byteVal, dstPtr);
    }

    m_arrays[name] = { builder.getInt8Ty(), false, info.fixedSize, nullptr, "char" };

    return alloca;
}

bool Compiler::Compile_CallArguments(llvm::Function *func, const FunctionInfo &funcInfo, const std::string &displayName, CallNode *node, std::vector<llvm::Value *> &args, const std::string &moduleAlias)
{
    const size_t requiredParamCount = funcInfo.paramTypeNames.size();
    std::vector<std::shared_ptr<Node>> argNodes = node->GetArgNodes();

    if (argNodes.size() > requiredParamCount)
    {
        Error("Function '{}' takes at most {} argument(s). Got {}\n", displayName, requiredParamCount, argNodes.size());
        return false;
    }

    std::unordered_map<std::string, bool> passedVars; // variable name -> passed to a 'ref' parameter?

    for (size_t i = 0; i < argNodes.size(); ++i)
    {
        auto& argNode = argNodes[i];
        std::string declaredType = funcInfo.paramTypeNames[i];
        if (!moduleAlias.empty())
        {
            // the declared type is relative to the module the function belongs to, the caller knows that module's public structs as 'alias::Name'
            const std::string base = declaredType.substr(0, declaredType.find('['));
            ProgramModule* owner = m_module->FindImport(moduleAlias);
            const StructInfo* ownStruct = owner ? owner->structs.FindDefinition(base) : nullptr;
            if (ownStruct && ownStruct->isPublic)
                declaredType = moduleAlias + "::" + base + declaredType.substr(base.size());
        }

        const bool byRef = i < funcInfo.paramByRef.size() && funcInfo.paramByRef[i];

        auto fail = [&](const std::string& why)
        {
            Error("Function '{}' argument {}: {}\n", displayName, (i + 1), why);
            return false;
        };

        std::string actualType = ResolveStaticTypeName(argNode);
        if (!declaredType.empty() && !ArgTypeCompatible(declaredType, actualType))
            return fail("expects type '" + declaredType + "' but got '" + actualType + "'");

        auto declaredArr = ParseArrayTypeName(declaredType);

        VarInfo* var = nullptr;
        std::string varName;
        if (auto* va = dynamic_cast<VarAccessNode*>(argNode.get()); va && !va->GetIsNamespaced())
        {
            varName = std::get<std::string>(va->GetVarNameToken().GetValue());
            var = FindVariable(varName);
        }

        if (byRef && !var)
            return fail("a 'ref' parameter needs a plain variable as its argument");

        if (var)
        {
            // the same variable can't reach two parameters when one is 'ref': the copy-out would clobber the other
            auto seen = passedVars.find(varName);
            if (seen != passedVars.end() && (seen->second || byRef))
                return fail("'" + varName + "' is also passed to another parameter of this call and one of them is 'ref'");
            passedVars[varName] = byRef;

            llvm::Type* allocTy = var->Type();

            // struct variable: the struct itself, or a pointer to it when it is a parameter of the enclosing function
            llvm::Type* structTy = nullptr;
            llvm::Value* structPtr = nullptr;
            if (allocTy->isStructTy())
            {
                structTy = allocTy;
                structPtr = var->alloca;
            }
            else if (allocTy->isPointerTy())
            {
                auto tIt = m_module->structs.varToType.find(varName);
                const StructInfo* varStruct = tIt == m_module->structs.varToType.end() ? nullptr : FindStruct(tIt->second);
                if (varStruct)
                {
                    structTy = varStruct->type;
                    structPtr = builder.CreateLoad(allocTy, var->alloca, varName);
                }
            }
            if (structTy)
            {
                args.push_back(byRef ? structPtr : CopyToTemp(structTy, structPtr, varName + "Copy"));
                continue;
            }

            // fixed-size array variable (a real stack array)
            if (allocTy->isArrayTy())
            {
                if (declaredArr && declaredArr->isDynamic)
                    return fail("a fixed-size array can't be passed to a '[dyn]' parameter");

                args.push_back(byRef ? static_cast<llvm::Value*>(var->alloca) : CopyToTemp(allocTy, var->alloca, varName + "Copy"));
                continue;
            }

            // array parameter of ours (a pointer) or a dynamic array variable
            if (declaredArr)
            {
                auto arrIt = m_arrays.find(varName);
                if (arrIt == m_arrays.end())
                    return fail("'" + varName + "' is not a known array");

                llvm::Value* basePtr = builder.CreateLoad(allocTy, var->alloca, varName);

                if (!declaredArr->isDynamic)
                {
                    llvm::Type* arrTy = llvm::ArrayType::get(declaredArr->elementType, declaredArr->fixedSize);
                    args.push_back(byRef ? basePtr : CopyToTemp(arrTy, basePtr, varName + "Copy"));
                    continue;
                }

                if (!arrIt->second.isDynamic)
                    return fail("'" + varName + "' must be a dynamic array for a '[dyn]' parameter");

                llvm::Value* len = builder.CreateLoad(builder.getInt32Ty(), arrIt->second.lengthAlloca, varName + "Len");

                if (byRef)
                {
                    args.push_back(basePtr);
                    args.push_back(len);
                    args.push_back(var->alloca);
                    args.push_back(arrIt->second.lengthAlloca);
                }
                else
                {
                    // by value: give the callee its own heap copy of the buffer
                    const llvm::DataLayout& dl = module->getDataLayout();
                    llvm::Type* elemTy = declaredArr->elementType;
                    llvm::Constant* elemSize = llvm::ConstantInt::get(builder.getInt64Ty(), dl.getTypeAllocSize(elemTy));
                    llvm::Value* bytes = builder.CreateMul(builder.CreateZExt(len, builder.getInt64Ty()), elemSize);

                    llvm::Value* raw = builder.CreateCall(m_runtime.malloc, { bytes }, varName + "Copy");
                    llvm::Value* copyPtr = builder.CreateBitCast(raw, llvm::PointerType::get(elemTy, 0), varName + "CopyPtr");
                    llvm::Align align(dl.getABITypeAlign(elemTy));
                    builder.CreateMemCpy(copyPtr, align, basePtr, align, bytes);

                    args.push_back(copyPtr);
                    args.push_back(len);
                }
                continue;
            }

            // scalar passed by reference: hand over the variable's address, and require the exact LLVM type
            // (a numeric conversion would change the width of what the callee copies back)
            if (byRef)
            {
                if (allocTy != TryStringToLLVMType(declaredType))
                    return fail("a 'ref' parameter needs a variable of exactly type '" + declaredType + "'");

                args.push_back(var->Ptr());
                continue;
            }
        }

        if (declaredArr && declaredArr->isDynamic)
            return fail("only a plain dynamic array variable can be passed for a '[dyn]' parameter right now");

        // by value: scalars, strings, expressions and struct-valued results (already a fresh temporary)
        llvm::Value* argVal = CompileNode(argNode);
        if (!argVal)
            return false;

        if (argVal->getType()->isStructTy())
        {
            llvm::AllocaInst* tmp = CreateEntryBlockAlloca("structArg", argVal->getType());
            builder.CreateStore(argVal, tmp);
            argVal = tmp;
        }
        else if (args.size() < func->getFunctionType()->getNumParams())
            argVal = m_abi.CoerceScalarForParam(argVal, func->getFunctionType()->getParamType(args.size()));

        args.push_back(argVal);
    }

    for (size_t i = argNodes.size(); i < requiredParamCount; ++i)
    {
        std::shared_ptr<Node> defaultNode = i < funcInfo.defaults.size() ? funcInfo.defaults[i] : nullptr;

        if (!defaultNode)
        {
            Error("Function '{}' is missing required argument {} (no default value declared)\n", displayName, (i + 1));
            return false;
        }

        llvm::Value* argVal = CompileNode(defaultNode);
        if (!argVal)
            return false;

        if (argVal->getType()->isStructTy())
        {
            llvm::AllocaInst* tmp = CreateEntryBlockAlloca("structArgDefault", argVal->getType());
            builder.CreateStore(argVal, tmp);
            argVal = tmp;
        }
        else if (args.size() < func->getFunctionType()->getNumParams())
            argVal = m_abi.CoerceScalarForParam(argVal, func->getFunctionType()->getParamType(args.size()));

        args.push_back(argVal);
    }

    return true;
}

std::string Compiler::GetExprLangType(const std::shared_ptr<Node> &node)
{
    if (auto* va = dynamic_cast<VarAccessNode*>(node.get()))
    {
        if (va->GetIsNamespaced())
            return "";
        VarInfo* var = FindVariable(std::get<std::string>(va->GetVarNameToken().GetValue()));
        return var ? var->langType : "";
    }

    if (auto* idx = dynamic_cast<IndexGetNode*>(node.get()))
    {
        auto* va = dynamic_cast<VarAccessNode*>(idx->GetListNode().get());
        if (!va || va->GetIsNamespaced())
            return "";

        std::string name = std::get<std::string>(va->GetVarNameToken().GetValue());

        auto arrIt = m_arrays.find(name);
        if (arrIt != m_arrays.end())
            return arrIt->second.elementLangType;

        VarInfo* var = FindVariable(name);
        if (var && var->Type() == builder.getInt8Ty()->getPointerTo() && !m_module->structs.IsStructVar(name))
            return "char"; // indexing a plain string yields a char

        return "";
    }

    return "";
}

std::optional<ArrayTypeInfo> Compiler::ParseArrayTypeName(const std::string &typeName)
{
    if (typeName.empty() || typeName.back() != ']')
        return std::nullopt;

    size_t bracketPos = typeName.find('[');
    if (bracketPos == std::string::npos)
        return std::nullopt;

    std::string elemTypeName = typeName.substr(0, bracketPos);
    std::string inside = typeName.substr(bracketPos + 1, typeName.size() - bracketPos - 2);

    ArrayTypeInfo info;
    info.elementTypeName = elemTypeName;
    info.elementType = StringToLLVMType(elemTypeName);

    if (inside == "dyn")
    {
        info.isDynamic = true;
        info.fixedSize = 0;
    }
    else
    {
        info.isDynamic = false;
        info.fixedSize = std::stoi(inside);
    }

    return info;
}

llvm::Value *Compiler::CreateFormatString(const std::string &fmt)
{
    builder.CreateGlobalStringPtr(fmt, "fmt");
    return nullptr;
}

llvm::Value *Compiler::GetArrayElementPtr(llvm::AllocaInst *alloca, llvm::Type *elementType, int length, bool isDynamic, llvm::Value *indexVal, const std::string &name)
{
    if (isDynamic)
    {
        llvm::Value* base = builder.CreateLoad(llvm::PointerType::get(elementType, 0), alloca, name);
        return builder.CreateGEP(elementType, base, indexVal, name + "ElemPtr");
    }

    llvm::Value* idx[] = { llvm::ConstantInt::get(builder.getInt32Ty(), 0), indexVal };
    return builder.CreateGEP(llvm::ArrayType::get(elementType, (uint64_t)length), alloca, idx, name + "ElemPtr");
}

// With 'index' it returns a bounds-checked pointer to one element of an array or list field instead
// 'lenPtr' receives the hidden length slot of a '[dyn]' field (nullptr for other fields)
llvm::Value *Compiler::GetStructFieldPtr(const std::string &structVarName, const std::string &fieldName, llvm::Type *&fieldTy, llvm::Value *index, llvm::Value **lenPtr)
{
    const std::string structTypeName = m_module->structs.varToType.at(structVarName);

    const StructInfo* structInfo = FindStruct(structTypeName);
    if (!structInfo)
    {
        Error("No fields known for struct '{}'\n", structTypeName);
        return nullptr;
    }

    int fieldIdx = -1;
    for (int i = 0; i < (int)structInfo->fields.size(); ++i)
        if (structInfo->fields[i].attributeName == fieldName)
        {
            fieldIdx = i;
            break;
        }

    if (fieldIdx < 0)
    {
        Error("Field '{}' not found in struct '{}'\n", fieldName, structTypeName);
        return nullptr;
    }

    VarInfo* var = FindVariable(structVarName);
    if (!var)
    {
        Error("Struct variable '{}' not found\n", structVarName);
        return nullptr;
    }

    llvm::StructType* structTy = structInfo->type;
    llvm::Value* structPtr = var->alloca->getAllocatedType()->isStructTy() ? static_cast<llvm::Value*>(var->alloca)
        : builder.CreateLoad(var->alloca->getAllocatedType(), var->alloca, structVarName);

    fieldTy = structTy->getElementType((unsigned)fieldIdx);
    llvm::Value* fieldPtr = builder.CreateStructGEP(structTy, structPtr, (unsigned)fieldIdx, fieldName + "Ptr");

    const int lenIdx = structInfo->ListLenIndex(fieldIdx);
    llvm::Value* lenFieldPtr = lenIdx >= 0 ? builder.CreateStructGEP(structTy, structPtr, (unsigned)lenIdx, fieldName + "LenPtr") : nullptr;
    if (lenPtr)
        *lenPtr = lenFieldPtr;

    if (!index)
        return fieldPtr;

    // element of a '[dyn]' list field: bounds check against the stored length
    if (lenFieldPtr)
    {
        llvm::Type* elemTy = ParseArrayTypeName(structInfo->fields[fieldIdx].attributeType)->elementType;
        llvm::Value* len = builder.CreateLoad(builder.getInt32Ty(), lenFieldPtr, fieldName + "Len");
        llvm::Value* inBounds = builder.CreateAnd(builder.CreateICmpSGE(index, builder.getInt32(0)), builder.CreateICmpSLT(index, len));
        EmitRuntimeAssert(inBounds, "Index out of bounds accessing '" + structVarName + "::" + fieldName + "'");

        llvm::Value* buf = builder.CreateLoad(llvm::PointerType::get(elemTy, 0), fieldPtr, fieldName);
        fieldTy = elemTy;
        return builder.CreateGEP(elemTy, buf, index, fieldName + "ElemPtr");
    }

    auto* arrTy = llvm::dyn_cast<llvm::ArrayType>(fieldTy);
    if (!arrTy)
    {
        Error("Field '{}' of struct '{}' is not an array\n", fieldName, structTypeName);
        return nullptr;
    }

    llvm::Value* inBounds = builder.CreateAnd(builder.CreateICmpSGE(index, builder.getInt32(0)), builder.CreateICmpSLT(index, builder.getInt32((uint32_t)arrTy->getNumElements())));
    EmitRuntimeAssert(inBounds, "Index out of bounds accessing '" + structVarName + "::" + fieldName + "'");

    fieldTy = arrTy->getElementType();
    return builder.CreateInBoundsGEP(arrTy, fieldPtr, { builder.getInt32(0), index }, fieldName + "ElemPtr");
}

// A '[dyn]' function hands its result to the caller as an independently owned buffer. A local or by-value
// parameter is simply handed over, but a 'ref' parameter's buffer still belongs to the caller's variable,
// so returning it would alias it (double free). Return a copy in that case
llvm::Value *Compiler::OwnedReturnArray(std::shared_ptr<Node> returnedNode, llvm::Value* val)
{
    if (!m_currentReturnLenOutSlot) // not a '[dyn]'-returning function
        return val;

    auto fail = [&](const std::string& why) -> llvm::Value*
    {
        Error("A function returning a '[dyn]' array {}\n", why);
        m_hadError = true;
        return nullptr;
    };

    auto* va = dynamic_cast<VarAccessNode*>(returnedNode.get());
    if (!va || va->GetIsNamespaced())
        return fail("must return a plain array variable (e.g. 'return nameList;')");

    const std::string varName = std::get<std::string>(va->GetVarNameToken().GetValue());
    VarInfo* var = FindVariable(varName);
    auto arrIt = m_arrays.find(varName);
    if (!var || arrIt == m_arrays.end())
        return fail("must return a tracked array variable, but '" + varName + "' is not one");

    bool isRefParam = std::any_of(m_pendingWriteBacks.begin(), m_pendingWriteBacks.end(), [&](const PendingWriteBack& wb) { return wb.local == var->alloca; });

    if (!isRefParam)
    {
        // a by-value parameter or a local '[dyn]' array: its buffer is ours and moves to the caller.
        // Anything else (e.g. a fixed-size array, which lives on a stack) can't be handed over
        if (!var->isHeapAllocated)
            return fail("can only return a heap-owned '[dyn]' array, but '" + varName + "' is not one");
        return val;
    }

    // a 'ref' parameter's buffer still belongs to the caller's variable, so return a copy
    const llvm::DataLayout& dl = module->getDataLayout();
    llvm::Type* elemTy = arrIt->second.elementType;
    llvm::Value* len = builder.CreateLoad(builder.getInt32Ty(), arrIt->second.lengthAlloca, varName + "RetLen");
    llvm::Constant* elemSize = llvm::ConstantInt::get(builder.getInt64Ty(), dl.getTypeAllocSize(elemTy));
    llvm::Value* bytes = builder.CreateMul(builder.CreateZExt(len, builder.getInt64Ty()), elemSize);

    llvm::Value* raw = builder.CreateCall(m_runtime.malloc, { bytes }, varName + "RetCopy");
    llvm::Value* copyPtr = builder.CreateBitCast(raw, llvm::PointerType::get(elemTy, 0), varName + "RetCopyPtr");
    llvm::Align align(dl.getABITypeAlign(elemTy));
    builder.CreateMemCpy(copyPtr, align, val, align, bytes);

    return copyPtr;
}

bool Compiler::NodeContainsCall(const std::shared_ptr<Node> &node)
{
    if (!node)
        return false;

    if (dynamic_cast<CallNode*>(node.get()))
        return true;

    if (auto* bin = dynamic_cast<BinOpNode*>(node.get()))
        return NodeContainsCall(bin->GetLeftNode()) || NodeContainsCall(bin->GetRightNode());

    if (auto* un = dynamic_cast<UnaryOpNode*>(node.get()))
        return NodeContainsCall(un->GetNode());

    if (auto* idx = dynamic_cast<IndexGetNode*>(node.get()))
        return NodeContainsCall(idx->GetListNode()) || NodeContainsCall(idx->GetIndexNode());

    if (auto* list = dynamic_cast<ListNode*>(node.get()))
    {
        for (auto& elem : list->GetElementNodes())
            if (NodeContainsCall(elem))
                return true;
    }

    return false;
}

std::string Compiler::ResolveStaticTypeName(const std::shared_ptr<Node> &node)
{
    // literals
    if (auto* num = dynamic_cast<NumberNode*>(node.get()))
        return std::holds_alternative<int>(num->GetToken().GetValue()) ? "int" : "float";

    if (auto* str = dynamic_cast<StringNode*>(node.get()))
        return str->GetIsChar() ? "char" : "string";

    if (auto* list = dynamic_cast<ListNode*>(node.get()))
    {
        auto elems = list->GetElementNodes();
        std::string elemType = elems.empty() ? "void" : ResolveStaticTypeName(elems[0]);
        return elemType + "[" + std::to_string(elems.size()) + "]";
    }

    // variables
    if (auto* va = dynamic_cast<VarAccessNode*>(node.get()))
    {
        if (va->GetIsNamespaced())
            return "unknown";

        std::string varName = std::get<std::string>(va->GetVarNameToken().GetValue());

        auto arrIt = m_arrays.find(varName);
        if (arrIt != m_arrays.end())
        {
            const ArrayInfo& info = arrIt->second;
            return info.elementLangType + "[" + (info.isDynamic ? std::string("dyn") : std::to_string(info.length)) + "]";
        }

        if (m_module->structs.IsStructVar(varName))
            return m_module->structs.varToType.at(varName);

        VarInfo* var = FindVariable(varName);
        if (!var)
            return "unknown";

        // the declared annotation is authoritative: it distinguishes char/bool/int8, which all lower to i8
        if (!var->langType.empty())
            return var->langType;

        return LLVMTypeToString(var->Type());
    }

    // indexing: array element type, or char when indexing a plain string
    if (dynamic_cast<IndexGetNode*>(node.get()))
    {
        std::string elem = GetExprLangType(node);
        return elem.empty() ? "unknown" : elem;
    }

    // operators: take whichever operand we can name
    if (auto* bin = dynamic_cast<BinOpNode*>(node.get()))
    {
        std::string left = ResolveStaticTypeName(bin->GetLeftNode());
        return left != "unknown" ? left : ResolveStaticTypeName(bin->GetRightNode());
    }

    if (auto* un = dynamic_cast<UnaryOpNode*>(node.get()))
        return ResolveStaticTypeName(un->GetNode());

    // user function call -> its declared return type
    if (auto* call = dynamic_cast<CallNode*>(node.get()))
    {
        if (auto* callee = dynamic_cast<VarAccessNode*>(call->GetNodeToCall().get()); callee && !callee->GetIsNamespaced())
        {
            auto it = m_module->functions.find(std::get<std::string>(callee->GetVarNameToken().GetValue()));
            if (it != m_module->functions.end())
                return LLVMTypeToString(it->second.function->getReturnType());
        }

        return "unknown";
    }

    return "unknown";
}

void Compiler::InitializeTargetInfo()
{
    llvm::InitializeNativeTarget();
    llvm::InitializeNativeTargetAsmPrinter();

    // Bare-metal builds default to 32-bit i386
    std::string targetTriple;
    if (m_bareMetal)
        targetTriple = "i386-unknown-none";
    else
        targetTriple = llvm::sys::getDefaultTargetTriple();

    if (m_bareMetal)
    {
        llvm::Triple triple(targetTriple);
        triple.setOS(llvm::Triple::UnknownOS);
        triple.setEnvironment(llvm::Triple::UnknownEnvironment);
        targetTriple = triple.str();
    }
    module->setTargetTriple(llvm::Triple(targetTriple));

    std::string error;
    const llvm::Target* target = llvm::TargetRegistry::lookupTarget(targetTriple, error);
    if (!target)
    {
        Error("Target lookup failed: {}\n", error);
        return;
    }

    llvm::TargetOptions opt;
    auto RM = m_bareMetal   ? std::optional<llvm::Reloc::Model>(llvm::Reloc::Static)
                            : std::optional<llvm::Reloc::Model>(llvm::Reloc::PIC_);
    auto CM = m_bareMetal   ? std::optional<llvm::CodeModel::Model>(llvm::CodeModel::Kernel) : std::nullopt;

    std::string features = m_bareMetal  ? "-sse,-sse2,-sse3,-ssse3,-sse4.1,-sse4.2,-avx,-avx2,-mmx"
                                        : "";

    m_targetMachine.reset(target->createTargetMachine(llvm::Triple(targetTriple), "generic", features, opt, RM, CM));
    module->setDataLayout(m_targetMachine->createDataLayout());
}

std::string Compiler::DetectLinker()
{
#ifdef _WIN32
    if (std::system("where clang++ >nul 2>&1") == 0)
        return "clang++";
    if (std::system("where g++ >nul 2>&1") == 0)
        return "g++";
#else
    // Linux/macOS
    if (std::system("which clang++ > /dev/null 2>&1") == 0)
        return "clang++";
    if (std::system("which g++ > /dev/null 2>&1") == 0)
        return "g++";
#endif

    return "";
}
