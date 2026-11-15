#include "Nodes.hpp"

NumberNode::NumberNode()
{}

NumberNode::NumberNode(Token token)
{
	this->token = token;

	posStart = token.GetPosStart();
	posEnd = token.GetPosEnd();
}

std::string NumberNode::Repr()
{
	return token.Repr();
}

StringNode::StringNode()
{}

StringNode::StringNode(Token token, bool isChar)
{
	this->token = token;
	this->isChar = isChar;

	posStart = token.GetPosStart();
	posEnd = token.GetPosEnd();
}

std::string StringNode::Repr()
{
	return token.Repr();
}

BinOpNode::BinOpNode(std::shared_ptr<Node> leftNode, Token opToken, std::shared_ptr<Node> rightNode)
{
	this->leftNode = leftNode;
	this->opToken = opToken;
	this->rightNode = rightNode;

	posStart = leftNode->GetPosStart();
	posEnd = rightNode->GetPosEnd();
}

std::string BinOpNode::Repr()
{
	return "(" + leftNode->Repr() + ", " + opToken.Repr() + ", " + rightNode->Repr() + ")";
}

UnaryOpNode::UnaryOpNode(Token opToken, std::shared_ptr<Node> node)
{
	this->opToken = opToken;
	this->node = node;
}

std::string UnaryOpNode::Repr()
{
	return "(" + opToken.Repr() + ", " + node->Repr() + ")";
}

VarAccessNode::VarAccessNode(Token varNameTok, std::optional<std::string> namespaceName)
{
	this->varNameTok = varNameTok;
	this->namespaceName = namespaceName;

	posStart = this->varNameTok.GetPosStart();
	posEnd = this->varNameTok.GetPosEnd();
}

std::string VarAccessNode::Repr()
{
	return "(" + varNameTok.Repr() + ")";
}

VarAssignNode::VarAssignNode(Token varNameTok, std::shared_ptr<Node> node, bool isDeclaration, bool isPublic, std::optional<std::string> namespaceName, std::optional<std::string> strictVarDatatype)
{
	this->varNameTok = varNameTok;
	this->node = node;
	this->strictVarDatatype = strictVarDatatype;
	this->namespaceName = namespaceName;
	this->isDeclaration = isDeclaration;
	this->isPublic = isPublic;

	posStart = this->varNameTok.GetPosStart();
	posEnd = this->varNameTok.GetPosEnd();

	if (!isDeclaration) // early return to save from quite expensive dynamic_cast's, because 'isAllowedAtTopLevel' is irrelevant when not used for declaration
	{
		isAllowedAtTopLevel = false;
		return;
	}

	auto allowedNode = [&]() -> bool
	{
		if (dynamic_cast<NumberNode*>(node.get())) return true;
		if (dynamic_cast<StringNode*>(node.get())) return true;
		if (dynamic_cast<StructDefNode*>(node.get())) return true;
		if (dynamic_cast<ListNode*>(node.get())) return true;

		return false;
	};

	isAllowedAtTopLevel = isDeclaration && allowedNode();
}

std::string VarAssignNode::Repr()
{
	return "(" + varNameTok.Repr() + ", " + node->Repr() + ")";
}

IfNode::IfNode(std::vector<IfCase> cases, std::shared_ptr<Node> elseCase)
{
	this->cases = cases;
	this->elseCase = elseCase;

	if (!cases.empty())
	{
		if (cases[0].GetCondition())
			posStart = cases[0].GetCondition()->GetPosStart();
		else if (cases[0].GetExpr())
			posStart = cases[0].GetExpr()->GetPosStart();

		if (elseCase != nullptr)
		{
			posEnd = elseCase->GetPosEnd();
		}
		else
		{
			// Backward search for last available condition/expr
			for (int i = static_cast<int>(cases.size()) - 1; i >= 0; --i)
			{
				if (cases[i].GetExpr())
				{
					posEnd = cases[i].GetExpr()->GetPosEnd();
					break;
				}
				else if (cases[i].GetCondition())
				{
					posEnd = cases[i].GetCondition()->GetPosEnd();
					break;
				}
			}
		}
	}
}

std::string IfNode::Repr()
{
	std::string repr = "(if ";

	for (auto& ifCase : cases)
	{
		repr += "[Cond: " + ifCase.GetCondition()->Repr();
		repr += ", Expr: " + ifCase.GetExpr()->Repr() + "] ";
	}

	if (elseCase != nullptr)
	{
		repr += "else: " + elseCase->Repr();
	}

	repr += ")";
	return repr;
}

ForNode::ForNode(Token varNameTok, std::shared_ptr<Node> startValueNode, std::shared_ptr<Node> endValueNode, std::shared_ptr<Node> stepValueNode, std::shared_ptr<Node> bodyNode, bool shouldReturnNull)
{
	this->varNameTok = varNameTok;
	this->startValueNode = startValueNode;
	this->endValueNode = endValueNode;
	this->stepValueNode = stepValueNode;
	this->bodyNode = bodyNode;
	this->shouldReturnNull = shouldReturnNull;

	posStart = varNameTok.GetPosStart();
	posEnd = bodyNode == nullptr ? varNameTok.GetPosEnd() : bodyNode->GetPosEnd();
}

std::string ForNode::Repr()
{
	return "for node";
}

WhileNode::WhileNode(std::shared_ptr<Node> conditionNode, std::shared_ptr<Node> bodyNode, bool shouldReturnNull)
{
	this->conditionNode = conditionNode;
	this->bodyNode = bodyNode;
	this->shouldReturnNull = shouldReturnNull;

	posStart = conditionNode->GetPosStart();
	posEnd = bodyNode == nullptr ? conditionNode->GetPosEnd() : bodyNode->GetPosEnd();
}

std::string WhileNode::Repr()
{
	return "while node";
}

FuncDefNode::FuncDefNode(std::optional<Token> varNameTok, std::vector<ArgNameToken> argNameToks, std::optional<std::string> returnTypeName, std::shared_ptr<Node> bodyNode, bool shouldAutoReturn, bool isPublic)
{
	this->varNameTok = varNameTok;
	this->argNameToks = argNameToks;
	this->returnTypeName = returnTypeName;
	this->bodyNode = bodyNode;
	this->shouldAutoReturn = shouldAutoReturn;
	this->isPublic = isPublic;
	this->isAllowedAtTopLevel = true;

	if (varNameTok.has_value())
		posStart = varNameTok.value().GetPosStart();
	else if (argNameToks.size() > 0)
		posStart = argNameToks[0].argNameTok.GetPosStart();
	else
		posStart = bodyNode->GetPosStart();

	if (bodyNode != nullptr)
		posEnd = bodyNode->GetPosEnd();
}

std::string FuncDefNode::Repr()
{
	return "<function '" + std::get<std::string>(varNameTok.value().GetValue()) + "'>";
}

CallNode::CallNode(std::shared_ptr<Node> nodeToCall, std::vector<std::shared_ptr<Node>> argNodes)
{
	this->nodeToCall = nodeToCall;
	this->argNodes = argNodes;

	posStart = nodeToCall->GetPosStart();

	if (argNodes.size() > 0)
		posEnd = argNodes.back()->GetPosEnd();
	else
		posEnd = nodeToCall->GetPosEnd();
}

std::string CallNode::Repr()
{
	return "call node";
}

ListNode::ListNode()
{}

ListNode::ListNode(std::vector<std::shared_ptr<Node>> elementNodes, Position posStart, Position posEnd)
{
	this->elementNodes = elementNodes;
	this->posStart = posStart;
	this->posEnd = posEnd;
	this->isAllowedAtTopLevel = true;
}

std::string ListNode::Repr()
{
	std::string result = "[";
	for (size_t i = 0; i < elementNodes.size(); ++i)
	{
		result += elementNodes[i] ? elementNodes[i]->Repr() : "null";
		if (i != elementNodes.size() - 1)
		{
			result += ", ";
		}
	}
	result += "]";
	return result;
}

ReturnNode::ReturnNode(std::optional<std::shared_ptr<Node>> nodeToReturn, Position posStart, Position posEnd)
{
	this->nodeToReturn = nodeToReturn;
	this->posStart = posStart;
	this->posEnd = posEnd;
}

std::string ReturnNode::Repr()
{
	return "return node";
}

ContinueNode::ContinueNode(Position posStart, Position posEnd)
{
	this->posStart = posStart;
	this->posEnd = posEnd;
}

std::string ContinueNode::Repr()
{
	return "continue node";
}

BreakNode::BreakNode(Position posStart, Position posEnd)
{
	this->posStart = posStart;
	this->posEnd = posEnd;
}

std::string BreakNode::Repr()
{
	return "break node";
}

ModuleNode::ModuleNode(Token filepathToken, std::string alias, Position posStart, Position posEnd)
{
	this->filepathToken = filepathToken;
	this->alias = alias;
	this->posStart = posStart;
	this->posEnd = posEnd;
	this->isAllowedAtTopLevel = true;
}

std::string ModuleNode::Repr()
{
	return "module node";
}

LinkNode::LinkNode(Token filepathToken, std::string alias, Position posStart, Position posEnd)
{
	this->filepathToken = filepathToken;
	this->alias = alias;
	this->posStart = posStart;
	this->posEnd = posEnd;
	this->isAllowedAtTopLevel = true;
}

std::string LinkNode::Repr()
{
	return "link node";
}

ExternNode::ExternNode(std::string moduleAlias, std::string functionName, std::string signature, Position posStart, Position posEnd)
{
	this->moduleAlias = moduleAlias;
	this->functionName = functionName;
	this->signature = signature;
	this->posStart = posStart;
	this->posEnd = posEnd;
	this->isAllowedAtTopLevel = true;
}

std::string ExternNode::Repr()
{
	return "extern node";
}

StructDefNode::StructDefNode(Token varNameTok, std::vector<StructAttributeToken> attributeToks, bool isPublic)
{
	this->varNameTok = varNameTok;
	this->attributeToks = attributeToks;
	this->isAllowedAtTopLevel = true;
	this->isPublic = isPublic;
}

std::string StructDefNode::Repr()
{
	return "<STRUCT DEFINITION '" + std::get<std::string>(varNameTok.GetValue()) + "'>";
}

IndexGetNode::IndexGetNode(std::shared_ptr<Node> listNode, std::shared_ptr<Node> indexNode, Position posStart, Position posEnd)
{
	this->posStart = posStart;
	this->posEnd = posEnd;
	this->listNode = listNode;
	this->indexNode = indexNode;
}

std::string IndexGetNode::Repr()
{
    return "(" + listNode->Repr() + "[" + indexNode->Repr() + "])";
}

IndexAssignNode::IndexAssignNode(std::shared_ptr<Node> listNode, std::shared_ptr<Node> indexNode, std::shared_ptr<Node> valueNode, Position posStart, Position posEnd)
{
	this->posStart = posStart;
	this->posEnd = posEnd;
	this->listNode = listNode;
	this->indexNode = indexNode;
	this->valueNode = valueNode;
}

std::string IndexAssignNode::Repr()
{
    return "(" + listNode->Repr() + "[" + indexNode->Repr() + "] = " + valueNode->Repr() + ")";
}
