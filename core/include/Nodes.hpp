#pragma once
#include "Token.hpp"
#include <vector>
#include <memory>

class Node; // forward-declaration to use it above declaration

struct ArgNameToken
{
	ArgNameToken(Token argNameTok, bool byReference, std::string typeName, std::shared_ptr<Node> defaultValueNode)
		: argNameTok(argNameTok), byReference(byReference), typeName(std::move(typeName)), defaultValueNode(std::move(defaultValueNode)) {}

	Token argNameTok;
	bool byReference;
	std::string typeName;
	std::shared_ptr<Node> defaultValueNode; // nullptr = no default, paramseter is required
};

struct StructAttributeToken
{
	StructAttributeToken(std::string attributeType, std::string attributeName, std::shared_ptr<Node> defaultValueNode = nullptr)
		: attributeType(attributeType), attributeName(attributeName), defaultValueNode(std::move(defaultValueNode)) {}

	std::string attributeType;
	std::string attributeName;
	std::shared_ptr<Node> defaultValueNode; // nullptr = no default
};

struct FuncAttribute
{
	std::string name;
	std::optional<std::vector<std::string>> args;
};

class Node
{
public:
	virtual std::string Repr() = 0;
	virtual Position GetPosStart() { return posStart; }
	virtual Position GetPosEnd() { return posEnd; }
	virtual ~Node() = default;

	bool GetIsAllowedAtTopLevel() { return isAllowedAtTopLevel; }

protected:
	Position posStart;
	Position posEnd;
	bool isAllowedAtTopLevel = false;
};

class IfCase
{
public:
	IfCase() = default;
	IfCase(std::shared_ptr<Node> condition, std::shared_ptr<Node> expr, bool shouldReturnNull) : condition(std::move(condition)), expr(std::move(expr)), shouldReturnNull(shouldReturnNull) {}

	const std::shared_ptr<Node>& GetCondition() const { return condition; }
	const std::shared_ptr<Node>& GetExpr() const { return expr; }
	bool GetShouldReturnNull() const { return shouldReturnNull; }

private:
	std::shared_ptr<Node> condition { nullptr };
	std::shared_ptr<Node> expr { nullptr };
	bool shouldReturnNull = false;
};

class NumberNode : public Node
{
public:
	NumberNode();
	NumberNode(Token token);

	std::string Repr() override;
	Token GetToken() { return token; };

private:
	Token token;
};

class StringNode : public Node
{
public:
	StringNode();
	StringNode(Token token, bool isChar = false);

	std::string Repr() override;
	Token GetToken() { return token; };
	bool GetIsChar() { return isChar; };

private:
	Token token;
	bool isChar = false;
};

class ListNode : public Node 
{
public:
	ListNode();
	ListNode(std::vector<std::shared_ptr<Node>> elementNodes, Position posStart, Position posEnd);

	std::string Repr() override;
	const std::vector<std::shared_ptr<Node>>& GetElementNodes() const { return elementNodes; }

private:
	std::vector<std::shared_ptr<Node>> elementNodes;
};

class VarAccessNode : public Node
{
public:
	VarAccessNode(Token varNameTok, std::optional<std::string> namespaceName);

	std::string Repr() override;
	Token GetVarNameToken() { return varNameTok; }
	std::optional<std::string> GetNamespaceName() { return namespaceName; }

	bool GetIsNamespaced() const { return namespaceName.has_value(); }

private:
	Token varNameTok;
	std::optional<std::string> namespaceName;
};

class VarAssignNode : public Node
{
public:
	VarAssignNode(Token varNameTok, std::shared_ptr<Node> node, bool isDeclaration, bool isPublic, std::optional<std::string> namespaceName, std::optional<std::string> strictVarDatatype = std::nullopt);

	std::string Repr() override;
	Token GetVarNameToken() { return varNameTok; }
	std::shared_ptr<Node> GetValueNode() { return node; }
	std::optional<std::string> GetStrictVarDatatype() { return strictVarDatatype; }
	std::optional<std::string> GetNamespaceName() { return namespaceName; }
	
	const bool GetIsDeclaration() const { return isDeclaration; }
	const bool GetIsPublic() const { return isPublic; }
	const bool GetIsNamespaced() const { return namespaceName.has_value(); }

private:
	Token varNameTok;
	std::shared_ptr<Node> node;
	std::optional<std::string> strictVarDatatype;
	std::optional<std::string> namespaceName;
	bool isDeclaration;
	bool isPublic;
};

class BinOpNode : public Node
{
public:
	BinOpNode(std::shared_ptr<Node> leftNode, Token opToken, std::shared_ptr<Node> rightNode);

	std::string Repr() override;
	std::shared_ptr<Node> GetLeftNode() { return leftNode; };
	Token GetOpToken() { return opToken; };
	std::shared_ptr<Node> GetRightNode() { return rightNode; };

private:
	std::shared_ptr<Node> leftNode;
	Token opToken;
	std::shared_ptr<Node> rightNode;
};

class UnaryOpNode : public Node
{
public:
	UnaryOpNode(Token opToken, std::shared_ptr<Node> node);

	std::string Repr() override;
	Token GetOpToken() { return opToken; }
	std::shared_ptr<Node> GetNode() { return node; }

private:
	Token opToken;
	std::shared_ptr<Node> node;
};

class IfNode : public Node
{
public:
	IfNode(std::vector<IfCase> cases, std::shared_ptr<Node> elseCase);

	std::string Repr() override;
	const std::vector<IfCase>& GetCases() const { return cases; }
	const std::shared_ptr<Node>& GetElseCase() const { return elseCase; }

private:
	std::vector<IfCase> cases;
	std::shared_ptr<Node> elseCase;
};

class ForNode : public Node
{
public:
	ForNode(Token varNameTok, std::shared_ptr<Node> startValueNode, std::shared_ptr<Node> endValueNode, std::shared_ptr<Node> stepValueNode=nullptr, std::shared_ptr<Node> bodyNode=nullptr, bool shouldReturnNull=false);

	std::string Repr() override;
	Token GetVarNameTok() { return varNameTok; }
	std::shared_ptr<Node> GetStartValueNode() { return startValueNode; }
	std::shared_ptr<Node> GetEndValueNode() { return endValueNode; }
	std::shared_ptr<Node> GetStepValueNode() { return stepValueNode; }
	std::shared_ptr<Node> GetBodyNode() { return bodyNode; }
	bool GetShouldReturnNull() const { return shouldReturnNull; }

private:
	Token varNameTok;
	std::shared_ptr<Node> startValueNode;
	std::shared_ptr<Node> endValueNode;
	std::shared_ptr<Node> stepValueNode;
	std::shared_ptr<Node> bodyNode;
	bool shouldReturnNull;
};

class WhileNode : public Node
{
public:
	WhileNode(std::shared_ptr<Node> conditionNode, std::shared_ptr<Node> bodyNode, bool shouldReturnNull);

	std::string Repr() override;
	std::shared_ptr<Node> GetConditionNode() { return conditionNode; }
	std::shared_ptr<Node> GetBodyNode() { return bodyNode; }
	bool GetShouldReturnNull() const { return shouldReturnNull; }

private:
	std::shared_ptr<Node> conditionNode;
	std::shared_ptr<Node> bodyNode;
	bool shouldReturnNull;
};

class FuncDefNode : public Node
{
public:
	FuncDefNode(std::optional<Token> varNameTok, std::vector<ArgNameToken> argNameToks, std::optional<std::string> returnTypeName, std::shared_ptr<Node> bodyNode, bool shouldAutoReturn, bool isPublic);

	std::string Repr() override;
	std::optional<Token> GetVarNameTok() { return varNameTok; }
	const std::vector<ArgNameToken>& ArgNameToks() const { return argNameToks; }
	std::shared_ptr<Node> GetBodyNode() { return bodyNode; }
	bool GetShouldAutoReturn() const { return shouldAutoReturn; }
	const bool GetIsPublic() const { return isPublic; }

	void SetAttributes(std::vector<FuncAttribute> attrs) { attributes = std::move(attrs); }
	const std::vector<FuncAttribute>& GetAttributes() const { return attributes; }

	const std::optional<std::string>& GetReturnTypeName() const { return returnTypeName; }

private:
	std::optional<Token> varNameTok;
	std::vector<ArgNameToken> argNameToks;
	std::shared_ptr<Node> bodyNode;
	bool shouldAutoReturn;
	bool isPublic;

	std::vector<FuncAttribute> attributes;
	std::optional<std::string> returnTypeName;
};

class CallNode : public Node
{
public:
	CallNode(std::shared_ptr<Node> nodeToCall, std::vector<std::shared_ptr<Node>> argNodes);

	std::string Repr() override;
	std::shared_ptr<Node> GetNodeToCall() { return nodeToCall; }
	const std::vector<std::shared_ptr<Node>>& GetArgNodes() const { return argNodes; }

private:
	std::shared_ptr<Node> nodeToCall;
	std::vector<std::shared_ptr<Node>> argNodes;
};

class ReturnNode : public Node
{
public:
	ReturnNode(std::optional<std::shared_ptr<Node>> nodeToReturn, Position posStart, Position posEnd);

	std::string Repr() override;
	std::optional<std::shared_ptr<Node>> GetNodeToReturn() { return nodeToReturn; }

private:
	std::optional<std::shared_ptr<Node>> nodeToReturn;
};

class ContinueNode : public Node
{
public:
	ContinueNode(Position posStart, Position posEnd);

	std::string Repr() override;
};

class BreakNode : public Node
{
public:
	BreakNode(Position posStart, Position posEnd);

	std::string Repr() override;
};

class ModuleNode : public Node
{
public:
	ModuleNode(Token filepathToken, std::string alias, Position posStart, Position posEnd);

	std::string Repr() override;
	Token GetFilepathToken() { return filepathToken; }
	std::string GetAlias() { return alias; }

private:
	Token filepathToken;
	std::string alias;
};

class LinkNode : public Node
{
public:
	LinkNode(Token filepathToken, std::string alias, Position posStart, Position posEnd);

	std::string Repr() override;
	Token GetFilepathToken() { return filepathToken; }
	std::string GetAlias() { return alias; }

private:
	Token filepathToken;
	std::string alias;
};

class ExternNode : public Node
{
public:
	ExternNode(std::string moduleAlias, std::string functionName, std::string signature, Position posStart, Position posEnd);

	std::string Repr() override;
	std::string GetModuleAlias() { return moduleAlias; }
	std::string GetFunctionName() { return functionName; }
	std::string GetSignature() { return signature; }

private:
	std::string moduleAlias;
	std::string functionName;
	std::string signature;
};

class IndexGetNode : public Node
{
public:
	IndexGetNode(std::shared_ptr<Node> listNode, std::shared_ptr<Node> indexNode, Position posStart, Position posEnd);

	std::string Repr() override;
	std::shared_ptr<Node> GetListNode() { return listNode; }
	std::shared_ptr<Node> GetIndexNode() { return indexNode; }

private:
	std::shared_ptr<Node> listNode;
	std::shared_ptr<Node> indexNode;
};

class IndexAssignNode : public Node
{
public:
	IndexAssignNode(std::shared_ptr<Node> listNode, std::shared_ptr<Node> indexNode, std::shared_ptr<Node> valueNode, Position posStart, Position posEnd);

	std::string Repr() override;
	std::shared_ptr<Node> GetListNode() { return listNode; }
	std::shared_ptr<Node> GetIndexNode() { return indexNode; }
	std::shared_ptr<Node> GetValueNode() { return valueNode; }

private:
	std::shared_ptr<Node> listNode;
	std::shared_ptr<Node> indexNode;
	std::shared_ptr<Node> valueNode;
};

class StructDefNode : public Node
{
public:
	StructDefNode(Token varNameTok, std::vector<StructAttributeToken> attributeToks, bool isPublic = false);

	std::string Repr() override;
	Token GetVarNameTok() { return varNameTok; }
	const std::vector<StructAttributeToken>& GetAttributeToks() const { return attributeToks; }
	bool GetIsPublic() const { return isPublic; }

private:
	Token varNameTok;
	std::vector<StructAttributeToken> attributeToks;
	bool isPublic = false;
};