#include "Parser.hpp"
#include <algorithm>
#include <unordered_set>
#include <fmt/core.h>
#include <fmt/color.h>

Parser::Parser(std::vector<Token> tokens)
{
	this->tokens = tokens;
	Advance();
}

Token Parser::Advance()
{
	tokIdx++;
	UpdateCurrentToken();

	return currentToken;
}

Token Parser::Reverse(int amount)
{
	tokIdx -= amount;
	UpdateCurrentToken();

	return currentToken;
}

Token Parser::Peek(int offset)
{
    if (tokIdx + offset < tokens.size())
		return tokens[tokIdx + offset];
	return currentToken; // Return current token when out-of bounds
}

void Parser::UpdateCurrentToken()
{
	if (tokIdx >= 0 && tokIdx < tokens.size())
		currentToken = tokens[tokIdx];
}

ParseResult Parser::Parse()
{
	//std::cout << "Parse!" << std::endl;
	ParseResult res = Statements();
	if (!res.HasError() && currentToken.GetType() != TT_EOF)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected a statement or end of file, got '" + currentToken.GetType() + "'"));
	return res;
}

ParseResult Parser::Statements()
{
	ParseResult res;
	std::vector<std::shared_ptr<Node>> statements;
	Position posStart = currentToken.GetPosStart().Copy();

	while (currentToken.GetType() == TT_NEWLINE)
	{
		Advance();
		res.RegisterAdvancement();
	}

	std::optional<std::shared_ptr<Node>> statement = res.Register(Statement());
	if (res.HasError())
		return res;

	statements.push_back(statement.value());

	bool moreStatements = true;

	while (true)
	{
		int newLineCount = 0;

		while (currentToken.GetType() == TT_NEWLINE)
		{
			Advance();
			res.RegisterAdvancement();
			newLineCount++;
		}
		if (newLineCount == 0)
			moreStatements = false;

		if (!moreStatements)
			break;

		ParseResult statementResult = Statement();	
		if (statementResult.HasError())
		{
			if (statementResult.GetAdvancementCount() == 0)
			{
				// no tokens consumed at all, block just ended here
				moreStatements = false;
				continue;
			}
			
			// partially parsed before failing -> error
			res.Register(statementResult);
			return res;
		}

		statements.push_back(res.Register(statementResult));
	}

	if (statements.size() == 1)
		return res.Success(statements[0]);
	else
		return res.Success(std::make_unique<ListNode>(statements, posStart, currentToken.GetPosEnd().Copy()));
}

ParseResult Parser::Statement()
{
	ParseResult res;
	Position posStart = currentToken.GetPosStart().Copy();

	if (currentToken.Matches(TT_KEYWORD, "return"))
	{
		Token returnTok = currentToken;

		Advance();
		res.RegisterAdvancement();

		// 'return' carries a value unless the statement ends right here
		const bool hasValue = !(currentToken.GetType() == TT_NEWLINE || currentToken.GetType() == TT_RCURLYBRACKET || currentToken.GetType() == TT_EOF
								|| currentToken.Matches(TT_KEYWORD, "else") || currentToken.Matches(TT_KEYWORD, "elif"));

		if (m_returnTypeStack.empty())
			return res.Failure(std::make_unique<InvalidSyntaxError>(returnTok.GetPosStart(), returnTok.GetPosEnd(), "'return' is only allowed inside a method"));

		const std::string& declared = m_returnTypeStack.back();
		if (declared == "void" && hasValue)
			return res.Failure(std::make_unique<InvalidSyntaxError>(returnTok.GetPosStart(), returnTok.GetPosEnd(), "This method has no return type (': void') and can not return a value. Declare ': type' or ': var'"));
		if (declared != "void" && declared != "var" && !hasValue)
			return res.Failure(std::make_unique<InvalidSyntaxError>(returnTok.GetPosStart(), returnTok.GetPosEnd(), "This method returns '" + declared + "', so 'return' needs a value"));

		std::optional<std::shared_ptr<Node>> expr = std::nullopt;
		if (hasValue)
		{
			expr = res.Register(Expr());
			if (res.HasError())
				return res; // a broken return expression is reported as it is, not turned into a bare 'return'
		}

		return res.Success(std::make_unique<ReturnNode>(expr, posStart, currentToken.GetPosEnd().Copy()));
	}

	if (currentToken.Matches(TT_KEYWORD, "continue"))
	{
		Advance();
		res.RegisterAdvancement();

		return res.Success(std::make_unique<ContinueNode>(posStart, currentToken.GetPosEnd().Copy()));
	}

	if (currentToken.Matches(TT_KEYWORD, "break"))
	{
		Advance();
		res.RegisterAdvancement();

		return res.Success(std::make_unique<BreakNode>(posStart, currentToken.GetPosEnd().Copy()));
	}

	if (currentToken.GetType() == TT_LSQUARE)
	{
	    ParseResult attrRes = AttributeList();

	    // skip newlines between "]" and the func/struct keyword
	    while (!attrRes.HasError() && currentToken.GetType() == TT_NEWLINE)
	    {
	        Advance();
	        attrRes.RegisterAdvancement();
	    }

		// method attributes
	    if (!attrRes.HasError() && IsMethodDeclStart())
	    {
	        std::shared_ptr<Node> def = res.Register(FuncDef());
	        if (res.HasError())
	            return res;

	        if (auto* func = dynamic_cast<FuncDefNode*>(def.get()))
	            func->SetAttributes(m_pendingAttributes);

	        // ToDo: Extend struct def to also take in attributes

	        m_pendingAttributes.clear();
	        return res.Success(def);
	    }

	    // wasn't attributes, reverse everything and fall through
	    Reverse(attrRes.GetAdvancementCount());
	}

	if (currentToken.GetType() == TT_HASH)
	{
		std::shared_ptr<Node> importStatement = res.Register(ModuleExternLinkStatement());
		if (res.HasError())
			return res;

		return res.Success(importStatement);
	}

	if (IsStructDeclStart())
	{
		std::shared_ptr<Node> structDef = res.Register(StructDef());
		if (res.HasError())
			return res;

		return res.Success(structDef);
	}

	if (IsMethodDeclStart())
	{
		std::shared_ptr<Node> funcDef = res.Register(FuncDef());
		if (res.HasError())
			return res;

		return res.Success(funcDef);
	}

	std::shared_ptr<Node> expr = res.Register(Expr());
	if (res.HasError())
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected int, float, identifier, var, '+', '-', '(', '[', 'if', 'for', 'while', 'func', 'return', 'continue', 'break' or not"));

	return res.Success(expr);
}

ParseResult Parser::ModuleExternLinkStatement()
{
	ParseResult res;
	Position posStart = currentToken.GetPosStart().Copy();
	bool link = false;

	Advance();
	res.RegisterAdvancement();

	if (currentToken.Matches(TT_KEYWORD, "module"))
		link = false;
	else if (currentToken.Matches(TT_KEYWORD, "link"))
		link = true;
	else if (currentToken.Matches(TT_KEYWORD, "extern"))
	{
		std::shared_ptr<Node> externNode = res.Register(ExternStatement());
		if (res.HasError()) return res;
		return res.Success(externNode);
	}
	else
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'module', 'link' or 'extern'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_STRING)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected string for file path"));

	Token filepathToken = currentToken;

	Advance();
	res.RegisterAdvancement();

	if (!currentToken.Matches(TT_KEYWORD, "as"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'as'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_IDENTIFIER)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected identifier as alias"));

	std::string alias = std::get<std::string>(currentToken.GetValue());

	Advance();
	res.RegisterAdvancement();

	if (!link)
		return res.Success(std::make_unique<ModuleNode>(filepathToken, alias, posStart, currentToken.GetPosEnd().Copy()));
	else
		return res.Success(std::make_unique<LinkNode>(filepathToken, alias, posStart, currentToken.GetPosEnd().Copy()));
}

ParseResult Parser::ExternStatement()
{
	ParseResult res;
	Position posStart = currentToken.GetPosStart().Copy();

	if (!currentToken.Matches(TT_KEYWORD, "extern"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'extern'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_IDENTIFIER)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected module name identifier"));

	std::string moduleAlias = std::get<std::string>(currentToken.GetValue());

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_DBLCOLON)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '::' after module name"));

	Advance(),
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_IDENTIFIER)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected function name identifier after '::'"));

	std::string functionName = std::get<std::string>(currentToken.GetValue());

	Advance();
	res.RegisterAdvancement();

	if (!currentToken.Matches(TT_KEYWORD, "as"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'as'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_STRING)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected signature string like \"int(int, int)\""));

	std::string signature = std::get<std::string>(currentToken.GetValue());

	Advance();
	res.RegisterAdvancement();

	return res.Success(std::make_unique<ExternNode>(moduleAlias, functionName, signature, posStart, currentToken.GetPosEnd().Copy()));
}

namespace
{
	// names of struct types seen so far, so 'name :: Color = ...' can be told apart from the field assignment 'name::field = ...'
	std::unordered_set<std::string>& KnownStructNames()
	{
		static std::unordered_set<std::string> names;
		return names;
	}

	bool IsKnownTypeName(const std::string& name)
	{
		static const std::unordered_set<std::string> builtin = {
			"bool", "char", "string", "int", "float", "double", "void",
			"i8", "u8", "i16", "u16", "i32", "u32", "i64", "u64", "f16", "f32", "f64"
		};
		return builtin.count(name) > 0 || KnownStructNames().count(name) > 0;
	}
}

ParseResult Parser::Expr()
{
	ParseResult res;

	// 'name :: type = value' declares a public variable, Token-wise it looks exactly like the field assignment 'name::field = value',
	// so it only counts as a declaration when what follows '::' is 'var' or a known type name
	auto isPublicVarDecl = [this]() -> bool
	{
		if (currentToken.GetType() != TT_IDENTIFIER || Peek(1).GetType() != TT_DBLCOLON)
			return false;

		Token typeTok = Peek(2);
		if (typeTok.Matches(TT_KEYWORD, "var"))
			return true;

		if (typeTok.GetType() != TT_IDENTIFIER || !std::holds_alternative<std::string>(typeTok.GetValue()))
			return false;

		const std::string next = Peek(3).GetType();
		return IsKnownTypeName(std::get<std::string>(typeTok.GetValue())) && (next == TT_EQ || next == TT_LSQUARE);
	};

	// Handle var declaration
	if (currentToken.GetType() == TT_IDENTIFIER && (Peek().GetType() == TT_COLON || isPublicVarDecl()))
	{
		Token varName = currentToken;
		bool isPublic = false;

		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() == TT_DBLCOLON)
			isPublic = true;

		if (currentToken.GetType() != TT_COLON && !isPublic)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ':' or '::' to declare a variable as public"));

		Advance();
		res.RegisterAdvancement();

		if (currentToken.Matches(TT_KEYWORD, "var"))
		{
			Advance();
			res.RegisterAdvancement();

			if (currentToken.GetType() != TT_EQ)
				return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '='"));

			Advance();
			res.RegisterAdvancement();
			auto expr = res.Register(Expr());

			if (res.HasError())
				return res;

			std::optional<std::string> inferredType = std::nullopt;
			if (auto* strLiteral = dynamic_cast<StringNode*>(expr.get()))
			{
				if (strLiteral->GetIsChar())
					inferredType = "char";
			}

			return res.Success(std::make_shared<VarAssignNode>(varName, expr, true, isPublic, std::nullopt, inferredType));
		}

		// check if var type is validly typed
		std::string strictVarType = "";
		if (!currentToken.HasValue()) return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Variable datatype can not be nothing")); // fail save
		if (std::holds_alternative<std::string>(currentToken.GetValue()))
		{
			strictVarType = std::get<std::string>(currentToken.GetValue());
			if (strictVarType == "")
				return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Variable datatype can not be nothing"));
		}
		else
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Could not parse var type. Type was not a string"));

		Advance();
		res.RegisterAdvancement();

		// check for list
		res.Register(ArraySuffix(strictVarType));
		if (res.HasError())
			return res;
		
		if (currentToken.GetType() == TT_EQ)
		{
			Advance();
			res.RegisterAdvancement();
			auto expr = res.Register(Expr());

			if (res.HasError())
				return res;
			else
				return res.Success(std::make_shared<VarAssignNode>(varName, expr, true, isPublic, std::nullopt, strictVarType));
		}
		else // no direct assignment
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Variables must be initialized"));
	}

	// Handle indexed assignment: 'a[i] = x' and 'stuff::arr[i] = x'
	const bool plainIndex = currentToken.GetType() == TT_IDENTIFIER && Peek(1).GetType() == TT_LSQUARE;
	const bool fieldIndex = currentToken.GetType() == TT_IDENTIFIER && Peek(1).GetType() == TT_DBLCOLON && Peek(2).GetType() == TT_IDENTIFIER && Peek(3).GetType() == TT_LSQUARE;
	if (plainIndex || fieldIndex)
	{
		std::optional<std::shared_ptr<Node>> indexAssign = res.TryRegister(IndexAssignStatement());
		if (indexAssign.has_value())
			return res.Success(indexAssign.value());
		else
			Reverse(res.GetToReverseCount());
	}

	// Handle assignment
	if (currentToken.GetType() == TT_IDENTIFIER && Peek().GetType() == TT_EQ)
	{
		Token varName = currentToken;

		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() != TT_EQ)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '='"));

		Advance();
		res.RegisterAdvancement();

		auto expr = res.Register(Expr());

		if (res.HasError())
			return res;
		else
			return res.Success(std::make_shared<VarAssignNode>(varName, expr, false, false, std::nullopt));
	}

	std::vector<std::pair<std::string, std::string>> ops = {
	{ TT_KEYWORD, "and"},
	{ TT_KEYWORD, "or"}
	};
	std::shared_ptr<Node> node = res.Register(BinOp([this]() {return CompExpr(); }, ops));

	if (res.HasError())
	{
		if (res.GetAdvancementCount() == 0 && !res.GetErrorPtr())
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(),"Expected int, float, identifier, var, '+', '-', '(', '[', 'if', 'for', 'while', 'func' or not"));
		return res;
	}

	return res.Success(node);
}

ParseResult Parser::CompExpr()
{
	ParseResult res;

	if (currentToken.Matches(TT_KEYWORD, "not"))
	{
		Token opToken = currentToken;

		Advance();
		res.RegisterAdvancement();

		std::shared_ptr<Node> node = res.Register(CompExpr());

		if (res.HasError())
			return res;

		return res.Success(std::make_shared<UnaryOpNode>(opToken, node));
	}

	std::vector<std::string> ops = { TT_EQEQ, TT_NEQ, TT_LT, TT_GT, TT_LTEQ, TT_GTEQ };
	std::shared_ptr<Node> node = res.Register(BinOp([this]() {return ArithExpr(); }, ops));

	if (res.HasError())
	{
		if (res.GetAdvancementCount() == 0 && !res.GetErrorPtr())
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected int, float, identifier, var, '+', '-', '(', '[' or 'not'"));
		return res;
	}

	return res.Success(node);
}

ParseResult Parser::ArithExpr()
{
	std::vector<std::string> ops = { TT_PLUS, TT_MINUS, TT_AT };
	return BinOp([this]() {return Term(); }, ops);
}

ParseResult Parser::Term()
{
	std::vector<std::string> ops = { TT_MUL, TT_DIV, TT_MOD };
	return BinOp([this]() {return Factor(); }, ops);
}

ParseResult Parser::Factor()
{
	ParseResult res = ParseResult();
	Token tok = currentToken;

	if (tok.GetType() == TT_PLUS || tok.GetType() == TT_MINUS)
	{
		Advance();
		res.RegisterAdvancement();
		std::shared_ptr<Node> factor = res.Register(Factor());
		if (res.HasError())
			return res;
		return res.Success(std::make_shared<UnaryOpNode>(tok, factor));
	}

	return Power();
}

ParseResult Parser::Power()
{
	std::vector<std::string> ops = { TT_POW };
	return BinOp([this]() {return Call(); }, ops, [this]() {return Factor(); });
}

ParseResult Parser::Call()
{
	ParseResult res;

	std::shared_ptr<Node> atom = res.Register(Atom());
	if (res.HasError())
		return res;

	// postfix indexing: arr[i], and chained arr[i][j]
	while (currentToken.GetType() == TT_LSQUARE)
	{
		Position indexPosStart = atom->GetPosStart();
		
		Advance();
		res.RegisterAdvancement();

		std::shared_ptr<Node> indexExpr = res.Register(Expr());
		if (res.HasError())
			return res;

		if (currentToken.GetType() != TT_RSQUARE)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ']'"));

		Advance();
		res.RegisterAdvancement();

		atom = std::make_shared<IndexGetNode>(atom, indexExpr, indexPosStart, currentToken.GetPosEnd().Copy());
	}

	if (currentToken.GetType() == TT_LPAREN)
	{
		Advance();
		res.RegisterAdvancement();
		
		std::vector<std::shared_ptr<Node>> argNodes;

		if (currentToken.GetType() == TT_RPAREN)
		{
			Advance();
			res.RegisterAdvancement();
		}
		else
		{
			argNodes.push_back(res.Register(Expr()));
			if (res.HasError())
				return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ')', 'var', 'if', 'for', 'while', 'func', 'int', 'float', identifier, '+', '-', '(', '[' or 'not'"));

			while (currentToken.GetType() == TT_COMMA)
			{
				Advance();
				res.RegisterAdvancement();

				argNodes.push_back(res.Register(Expr()));
				if (res.HasError())
					return res;
			}

			if (currentToken.GetType() != TT_RPAREN)
				return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ',' or ')'"));

			Advance();
			res.RegisterAdvancement();
		}

		return res.Success(std::make_shared<CallNode>(atom, argNodes));
	}

	return res.Success(atom);
}

ParseResult Parser::Atom()
{
	ParseResult res = ParseResult();
	Token tok = currentToken;

	if (tok.GetType() == TT_INT || tok.GetType() == TT_FLOAT)
	{
		Advance();
		res.RegisterAdvancement();
		return res.Success(std::make_shared<NumberNode>(tok));
	}
	else if (tok.GetType() == TT_STRING || tok.GetType() == TT_CHAR)
	{
		Advance();
		res.RegisterAdvancement();
		return res.Success(std::make_shared<StringNode>(tok, tok.GetType() == TT_CHAR));
	}
	else if (tok.GetType() == TT_IDENTIFIER)
	{
		Advance();
		res.RegisterAdvancement();
		
		Token varNameTok = tok;

		// Handle Test::func1 and Test::varA = 100 pattern and longer paths like s::names::append
		if (currentToken.GetType() == TT_DBLCOLON)
		{
			std::optional<std::string> namespaceName = std::nullopt;

			while (currentToken.GetType() == TT_DBLCOLON)
			{
				Advance();
				res.RegisterAdvancement();

				if (currentToken.GetType() != TT_IDENTIFIER)
					return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected identifier after '::'"));

				const std::string previous = std::get<std::string>(varNameTok.GetValue());
				namespaceName = namespaceName.has_value() ? namespaceName.value() + "::" + previous : previous;
				varNameTok = currentToken;

				Advance();
				res.RegisterAdvancement();
			}

			if (currentToken.GetType() != TT_EQ)
				return res.Success(std::make_unique<VarAccessNode>(varNameTok, namespaceName));
			else // Handle var assignment through namespace
			{
				Advance();
				res.RegisterAdvancement();

				auto expr = res.Register(Expr());

				if (res.HasError())
					return res;
				else
					return res.Success(std::make_shared<VarAssignNode>(varNameTok, expr, false, false, namespaceName));
			}
		}

		return res.Success(std::make_unique<VarAccessNode>(varNameTok, std::nullopt));
	}
	else if (tok.GetType() == TT_LPAREN)
	{
		Advance();
		res.RegisterAdvancement();
		std::shared_ptr<Node> expr = res.Register(Expr());
		if (res.HasError())
			return res;
		if (currentToken.GetType() == TT_RPAREN)
		{
			Advance();
			res.RegisterAdvancement();
			return res.Success(expr);
		}
		else
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ')'"));
	}
	else if (tok.GetType() == TT_LSQUARE)
	{
		std::shared_ptr<Node> listExpr = res.Register(ListExpr());
		if (res.HasError())
			return res;

		return res.Success(listExpr);
	}
	else if (tok.Matches(TT_KEYWORD, "if"))
	{
		std::shared_ptr<Node> ifExpr = res.Register(IfExpr());
		if (res.HasError())
			return res;
		return res.Success(ifExpr);
	}
	else if (tok.Matches(TT_KEYWORD, "for"))
	{
		std::shared_ptr<Node> forExpr = res.Register(ForExpr());
		if (res.HasError())
			return res;
		return res.Success(forExpr);
	}
	else if (tok.Matches(TT_KEYWORD, "while"))
	{
		std::shared_ptr<Node> whileExpr = res.Register(WhileExpr());
		if (res.HasError())
			return res;
		return res.Success(whileExpr);
	}
	else if (tok.Matches(TT_KEYWORD, "func"))
	{
		std::shared_ptr<Node> funcDef = res.Register(FuncDef(true));
		if (res.HasError())
			return res;
		return res.Success(funcDef);
	}
	else if (tok.Matches(TT_KEYWORD, "struct"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(tok.GetPosStart(), tok.GetPosEnd(), "Structs are declared as 'Name : struct'"));

	return res.Failure(std::make_unique<InvalidSyntaxError>(tok.GetPosStart(), tok.GetPosEnd(), "Expected int, float, identifier, '+', '-', '(', '[', 'if', 'for', 'while', 'func' or 'struct'"));
}

ParseResult Parser::ListExpr()
{
	ParseResult res;
	std::vector<std::shared_ptr<Node>> elementNodes;
	Position posStart = currentToken.GetPosStart().Copy();

	if (currentToken.GetType() != TT_LSQUARE)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '['"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() == TT_RSQUARE)
	{
		Advance();
		res.RegisterAdvancement();
	}
	else
	{
		elementNodes.push_back(res.Register(Expr()));
		if (res.HasError())
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ']', 'var', 'if', 'for', 'while', 'func', 'int', 'float', identifier, '+', '-', '(', '[' or 'not'"));

		while (currentToken.GetType() == TT_COMMA)
		{
			Advance();
			res.RegisterAdvancement();

			elementNodes.push_back(res.Register(Expr()));
			if (res.HasError())
				return res;
		}

		if (currentToken.GetType() != TT_RSQUARE)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ',' or ']'"));

		Advance();
		res.RegisterAdvancement();
	}

	return res.Success(std::make_unique<ListNode>(elementNodes, posStart, currentToken.GetPosEnd().Copy()));
}

ParseResult Parser::IndexAssignStatement()
{
    ParseResult res;
	Position posStart = currentToken.GetPosStart().Copy();

	if (currentToken.GetType() != TT_IDENTIFIER)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected identifier"));

	Token varName = currentToken;
	std::optional<std::string> namespaceName = std::nullopt;

	Advance();
	res.RegisterAdvancement();

	// 'stuff::arr[i] = x': the struct variable is the namespace, the field is the name
	if (currentToken.GetType() == TT_DBLCOLON)
	{
		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() != TT_IDENTIFIER)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected field name after '::'"));

		namespaceName = std::get<std::string>(varName.GetValue());
		varName = currentToken;

		Advance();
		res.RegisterAdvancement();
	}

	if (currentToken.GetType() != TT_LSQUARE)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '['"));

	Advance();
	res.RegisterAdvancement();

	std::shared_ptr<Node> indexExpr = res.Register(Expr());
	if (res.HasError())
		return res;

	if (currentToken.GetType() != TT_RSQUARE)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ']'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_EQ)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '='"));

	Advance();
	res.RegisterAdvancement();

	std::shared_ptr<Node> valueExpr = res.Register(Expr());
	if (res.HasError())
		return res;

	std::shared_ptr<Node> listNode = std::make_shared<VarAccessNode>(varName, namespaceName);
	return res.Success(std::make_shared<IndexAssignNode>(listNode, indexExpr, valueExpr, posStart, currentToken.GetPosEnd().Copy()));
}

ParseResult Parser::ArraySuffix(std::string &typeName)
{
    ParseResult res;

	// 'alias::Struct': a type directly followed by '::' names a struct of a module
	while (currentToken.GetType() == TT_DBLCOLON && Peek(1).GetType() == TT_IDENTIFIER)
	{
		Advance();
		res.RegisterAdvancement();

		typeName += "::" + std::get<std::string>(currentToken.GetValue());

		Advance();
		res.RegisterAdvancement();
	}

	if (currentToken.GetType() != TT_LSQUARE)
		return res.Success(nullptr);

	Advance();
	res.RegisterAdvancement();

	bool dynamicSize = false;
	int fixedSize = 0;
	if (currentToken.Matches(TT_KEYWORD, "dyn"))
		dynamicSize = true;
	else if (currentToken.GetType() == TT_INT)
		fixedSize = std::get<int>(currentToken.GetValue());
	else
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Array size must be a <number> as integer or 'dyn'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_RSQUARE)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ']'"));

	typeName += "[" + (dynamicSize ? std::string("dyn") : std::to_string(fixedSize)) + "]";

	Advance();
	res.RegisterAdvancement();

	return res.Success(nullptr);
}

ParseResult Parser::IfExpr()
{
	ParseResult res;
	CasesResult result;
	res.Register(IfExprCases("if", result));
	if (res.HasError()) return res;

	return res.Success(std::make_shared<IfNode>(result.cases, result.elseCase));
}

ParseResult Parser::IfExprB()
{
	CasesResult dummyResult;
	return IfExprCases("elif", dummyResult);
}

ParseResult Parser::IfExprC(std::shared_ptr<IfCase>& outElseCase)
{
	ParseResult res;

	if (currentToken.Matches(TT_KEYWORD, "else"))
	{
		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() == TT_NEWLINE)
		{
			Advance();
			res.RegisterAdvancement();

			std::shared_ptr<Node> statements = res.Register(Statements());
			if (res.HasError())
				return res;

			outElseCase = std::make_shared<IfCase>(nullptr, statements, true);

			if (currentToken.GetType() == TT_RCURLYBRACKET)
			{
				Advance();
				res.RegisterAdvancement();
			}
			else
				return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '}'"));
		}
		else
		{
			std::shared_ptr<Node> expr = res.Register(Statement());
			if (res.HasError())
				return res;

			outElseCase = std::make_shared<IfCase>(nullptr, expr, false);
		}
	}
	else
	{
		outElseCase = nullptr;
	}

	return res.Success(nullptr);
}

ParseResult Parser::IfExprBorC(CasesResult& outResult)
{
	ParseResult res;

	if (currentToken.Matches(TT_KEYWORD, "elif"))
	{
		res.Register(IfExprCases("elif", outResult));
		if (res.HasError())
			return res;
	}
	else
	{
		std::shared_ptr<IfCase> elseCase;
		res.Register(IfExprC(elseCase));
		if (res.HasError())
			return res;

		if (elseCase)
			outResult.elseCase = std::make_shared<IfNode>(std::vector<IfCase>{ *elseCase }, nullptr);
		else
			outResult.elseCase = nullptr;
	}

	return res.Success(nullptr);
}

ParseResult Parser::IfExprCases(std::string caseKeyword, CasesResult& outResult)
{
	ParseResult res;
	std::vector<IfCase> cases;
	std::shared_ptr<Node> elseCase;

	if (!currentToken.Matches(TT_KEYWORD, caseKeyword))
		return res.Failure(std::make_unique<InvalidSyntaxError>(
			currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '" + caseKeyword + "'"));

	Position caseKeywordPosStart = currentToken.GetPosStart();
	Position caseKeywordPosEnd = currentToken.GetPosEnd();

	Advance();
	res.RegisterAdvancement();

	std::shared_ptr<Node> condition = res.Register(Expr());
	if (res.HasError()) return res;

	if (!currentToken.Matches(TT_KEYWORD, "then"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(
			currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'then'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() == TT_NEWLINE)
	{
		Advance();
		res.RegisterAdvancement();

		// Check for body
		bool hasBodyContent = true;
		std::shared_ptr<Node> body = nullptr;
		while (currentToken.GetType() == TT_NEWLINE)
		{
			Advance();
			res.RegisterAdvancement();
		}
		if (currentToken.GetType() == TT_RCURLYBRACKET)
		{
			hasBodyContent = false;
			m_warnings.push_back(Warning(caseKeywordPosStart, caseKeywordPosEnd, "If statement has empty body\n"));
		}

		if (hasBodyContent)
		{
			body = res.Register(Statements());
			if (res.HasError()) return res;
		}

		cases.push_back(IfCase(condition, body, true));

		if (currentToken.GetType() != TT_RCURLYBRACKET)  // End of block
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '}'"));

		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() == TT_NEWLINE && (Peek().Matches(TT_KEYWORD, "elif") || Peek().Matches(TT_KEYWORD, "else")))
		{
			Advance();
			res.RegisterAdvancement();
		}

		if (currentToken.Matches(TT_KEYWORD, "elif") || currentToken.Matches(TT_KEYWORD, "else"))
		{
			CasesResult subCases;
			res.Register(IfExprBorC(subCases));
			if (res.HasError()) return res;

			cases.insert(cases.end(), subCases.cases.begin(), subCases.cases.end());
			elseCase = subCases.elseCase;
		}
	}
	else
	{
		std::shared_ptr<Node> expr = res.Register(Statement());
		if (res.HasError()) return res;

		cases.push_back(IfCase(condition, expr, false));

		// Only continue chain if next token id elif or else	
		if (currentToken.Matches(TT_KEYWORD, "elif") || currentToken.Matches(TT_KEYWORD, "else"))
		{
			CasesResult subCases;
			res.Register(IfExprBorC(subCases));
			if (res.HasError()) return res;

			cases.insert(cases.end(), subCases.cases.begin(), subCases.cases.end());
			elseCase = subCases.elseCase;
		}
	}

	outResult.cases.insert(outResult.cases.end(), cases.begin(), cases.end());
	outResult.elseCase = elseCase;
	return res.Success(nullptr);
}

ParseResult Parser::ForExpr()
{
	ParseResult res;

	if (!currentToken.Matches(TT_KEYWORD, "for"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'for'"));

	Position loopPosStart = currentToken.GetPosStart();
	Position loopPosEnd = currentToken.GetPosEnd();

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_IDENTIFIER)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected identifier"));

	Token varName = currentToken;

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_EQ)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '='"));

	Advance();
	res.RegisterAdvancement();

	std::shared_ptr<Node> startValue = res.Register(Expr());
	if (res.HasError())
		return res;

	if (!currentToken.Matches(TT_KEYWORD, "to"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'to'"));

	Advance();
	res.RegisterAdvancement();

	std::shared_ptr<Node> endValue = res.Register(Expr());
	if (res.HasError())
		return res;

	std::shared_ptr<Node> stepValue;
	if (currentToken.Matches(TT_KEYWORD, "step"))
	{
		Advance();
		res.RegisterAdvancement();
		stepValue = res.Register(Expr());
		if (res.HasError())
			return res;
	}
	else
		stepValue = nullptr;

	if (!currentToken.Matches(TT_KEYWORD, "then"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'then'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() == TT_NEWLINE) 
	{
		Advance();
		res.RegisterAdvancement();

		while (currentToken.GetType() == TT_NEWLINE)
		{
			Advance();
			res.RegisterAdvancement();
		}

		if (currentToken.GetType() == TT_RCURLYBRACKET)
		{
			Advance();
			res.RegisterAdvancement();

			m_warnings.push_back(Warning(loopPosStart, loopPosEnd, "For loop has empty body\n"));
			return res.Success(std::make_unique<ForNode>(varName, startValue, endValue, stepValue, nullptr, true));
		}

		std::shared_ptr<Node> body = res.Register(Statements());
		if (res.HasError())
			return res;

		if (currentToken.GetType() != TT_RCURLYBRACKET)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '}'"));

		Advance();
		res.RegisterAdvancement();

		return res.Success(std::make_unique<ForNode>(varName, startValue, endValue, stepValue, body, true));
	}

	std::shared_ptr<Node> body = res.Register(Statement());
	if (res.HasError())
		return res;

	return res.Success(std::make_shared<ForNode>(varName, startValue, endValue, stepValue, body, false));
}

ParseResult Parser::WhileExpr()
{
	ParseResult res;

	if (!currentToken.Matches(TT_KEYWORD, "while"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'while'"));

	Position loopPosStart = currentToken.GetPosStart();
	Position loopPosEnd = currentToken.GetPosEnd();

	Advance();
	res.RegisterAdvancement();

	std::shared_ptr<Node> condition = res.Register(Expr());
	if (res.HasError())
		return res;

	if (!currentToken.Matches(TT_KEYWORD, "then"))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'then'"));

	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() == TT_NEWLINE)
	{
		Advance();
		res.RegisterAdvancement();

		while (currentToken.GetType() == TT_NEWLINE)
		{
			Advance();
			res.RegisterAdvancement();
		}

		if (currentToken.GetType() == TT_RCURLYBRACKET)
		{
			Advance();
			res.RegisterAdvancement();

			m_warnings.push_back(Warning(loopPosStart, loopPosEnd, "While loop has empty body\n"));
			return res.Success(std::make_shared<WhileNode>(condition, nullptr, true));
		}

		std::shared_ptr<Node> body = res.Register(Statements());
		if (res.HasError())
			return res;

		if (currentToken.GetType() != TT_RCURLYBRACKET)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '}'"));

		Advance();
		res.RegisterAdvancement();

		return res.Success(std::make_shared<WhileNode>(condition, body, true));
	}

	std::shared_ptr<Node> body = res.Register(Statement());
	if (res.HasError())
		return res;

	return res.Success(std::make_shared<WhileNode>(condition, body, false));
}

ParseResult Parser::FuncDef(bool anonymous)
{
	ParseResult res;
	const int headerLine = currentToken.GetPosStart().GetLineNumber();
	Position methodPosStart;
	Position methodPosEnd;

	std::optional<Token> varNameTok;
	bool isPublic = false;

	if (anonymous)
	{
		if (!currentToken.Matches(TT_KEYWORD, "func"))
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'func'"));

		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() == TT_IDENTIFIER)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "'func' is only for anonymous methods. Declare named methods as 'name(params) : type'"));
	}
	else
	{
		if (currentToken.GetType() != TT_IDENTIFIER)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected method name"));

		varNameTok = currentToken;

		methodPosStart = currentToken.GetPosStart();
		methodPosEnd = currentToken.GetPosEnd();

		Advance();
		res.RegisterAdvancement();
	}

	if (currentToken.GetType() != TT_LPAREN)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '('"));

	Advance();
	res.RegisterAdvancement();
	
	std::vector<ArgNameToken> argNameToks;

	if (currentToken.GetType() != TT_RPAREN)
	{
		ArgNameToken firstArg(Token(), false, "", nullptr);
		res.Register(FuncArg(firstArg));
		if (res.HasError())
			return res;
		argNameToks.push_back(firstArg);

		while (currentToken.GetType() == TT_COMMA)
		{
			Advance();
			res.RegisterAdvancement();

			ArgNameToken nextArg(Token(), false, "", nullptr);
			res.Register(FuncArg(nextArg));
			if (res.HasError())
				return res;
			argNameToks.push_back(nextArg);
		}

		if (currentToken.GetType() != TT_RPAREN)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ',' or ')'"));
	}

	Advance();
	res.RegisterAdvancement();

	const std::string methodName = varNameTok.has_value() ? std::get<std::string>(varNameTok->GetValue()) : "<anonymous>";

	// ': type' strict, ': var' compiler guesses, nothing = ': void' + warning
	std::string returnTypeName;
	if (currentToken.GetType() == TT_DBLCOLON)
		isPublic = true;
	if (currentToken.GetType() == TT_COLON || isPublic) // check return type
	{
		Advance();
		res.RegisterAdvancement();

		if (!std::holds_alternative<std::string>(currentToken.GetValue()) || std::get<std::string>(currentToken.GetValue()).empty())
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected a return type after ':' (a type, 'var' to let the compiler guess, or 'void')"));

		returnTypeName = std::get<std::string>(currentToken.GetValue());

		Advance();
		res.RegisterAdvancement();

		// allow an array suffix
		res.Register(ArraySuffix(returnTypeName));
    	if (res.HasError())
        	return res;
	}
	else
	{
		returnTypeName = "void";
		isPublic = false;
		m_warnings.push_back(Warning(methodPosStart, methodPosEnd, "Method '" + methodName + "' has no return type and is treated as a private ': void'\n"));
	}

	const bool isProcedure = (returnTypeName == "void");

	// 'return' statements inside the body are checked against this
	m_returnTypeStack.push_back(returnTypeName);
	struct PopGuard { std::vector<std::string>& stack; ~PopGuard() { stack.pop_back(); } } popGuard{ m_returnTypeStack };

	if (currentToken.GetType() == TT_ARROW) // one-liner method, return its expression, unless it's a procedure
	{
		Advance();
		res.RegisterAdvancement();

		// body is the node to return
		std::shared_ptr<Node> body = res.Register(Expr()); // body
		if (res.HasError())
			return res;

		return res.Success(std::make_shared<FuncDefNode>(varNameTok, argNameToks, returnTypeName, body, !isProcedure, isPublic));
	}
	
	if (currentToken.GetType() != TT_NEWLINE)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '->' or NEWLINE after the method header. Got: '" + currentToken.GetType() + "'"));

	Advance();
	res.RegisterAdvancement();

	while (currentToken.GetType() == TT_NEWLINE)
	{
		Advance();
		res.RegisterAdvancement();
	}

	// An empty body is allowed
	std::shared_ptr<Node> body = nullptr;

	if (currentToken.GetType() == TT_EOF)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '}' to close method '" + methodName + "'"));

	if (currentToken.GetType() != TT_RCURLYBRACKET)
	{
		body = res.Register(Statements());
		if (res.HasError())
			return res;
	}

	if (currentToken.GetType() != TT_RCURLYBRACKET)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected '}'"));

	Advance();
	res.RegisterAdvancement();

	return res.Success(std::make_shared<FuncDefNode>(varNameTok, argNameToks, returnTypeName, body, false, isPublic));
}

// "[ref] name : type [= default]" parameter
ParseResult Parser::FuncArg(ArgNameToken &outArg)
{
    ParseResult res;
	bool argByReference = false;

	if (currentToken.Matches(TT_KEYWORD, "ref"))
	{
		argByReference = true;
		Advance();
		res.RegisterAdvancement();
	}

	if (currentToken.GetType() != TT_IDENTIFIER)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected parameter name"));

	Token argNameTok = currentToken;
	Advance();
	res.RegisterAdvancement();

	if (currentToken.GetType() != TT_COLON)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ':' - parameters must be typed, e.g. '" + std::get<std::string>(argNameTok.GetValue()) + " : string'"));

	Advance();
	res.RegisterAdvancement();

	if (!std::holds_alternative<std::string>(currentToken.GetValue()))
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected a parameter type"));

	std::string typeName = std::get<std::string>(currentToken.GetValue());
	if (typeName.empty())
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Parameter type can not be nothing"));

	Advance();
	res.RegisterAdvancement();

	// check for list
	res.Register(ArraySuffix(typeName));
	if (res.HasError())
		return res;

	std::shared_ptr<Node> defaultValueNode = nullptr;
	if (currentToken.GetType() == TT_EQ)
	{
		Advance();
		res.RegisterAdvancement();

		defaultValueNode = res.Register(Expr());
		if (res.HasError())
			return res;
	}

	outArg = ArgNameToken(argNameTok, argByReference, typeName, defaultValueNode);
	return res.Success(nullptr);
}

// "funcName(", starts a method declaration, not a call, when the whole parameter list has the shape of one:
//   ( [ref] IDENTIFIER ':' type ['=' default] , ... )     or an empty list followed by ':' or '->'
bool Parser::IsMethodDeclStart()
{
	if (currentToken.GetType() != TT_IDENTIFIER || Peek(1).GetType() != TT_LPAREN)
		return false;

	int i = 2;

	if (Peek(i).GetType() == TT_RPAREN) // 'name()' is only a declaration when ':' or '->' follows
	{
		const std::string nextType = Peek(i + 1).GetType();
		return nextType == TT_COLON || nextType == TT_DBLCOLON || nextType == TT_ARROW;
	}

	while (tokIdx + i < (int)tokens.size())
	{
		if (Peek(i).Matches(TT_KEYWORD, "ref"))
			++i;

		// IDENTIFIER ':' type
		if (Peek(i).GetType() != TT_IDENTIFIER || Peek(i + 1).GetType() != TT_COLON)
			return false;
		i += 2;

		const std::string typeTokType = Peek(i).GetType();
		if (typeTokType != TT_IDENTIFIER && typeTokType != TT_KEYWORD)
			return false;
		++i;

		while (Peek(i).GetType() == TT_DBLCOLON && Peek(i + 1).GetType() == TT_IDENTIFIER) // 'alias::Struct'
			i += 2;

		if (Peek(i).GetType() == TT_LSQUARE) // 'int[5]' / 'int[dyn]'
			i += 3;

		if (Peek(i).GetType() == TT_EQ) // default value: skip to the ',' or ')' that ends this parameter
		{
			int depth = 0;
			for (++i; tokIdx + i < (int)tokens.size(); ++i)
			{
				const std::string t = Peek(i).GetType();
				if (t == TT_LPAREN || t == TT_LSQUARE)
					++depth;
				else if (t == TT_RPAREN || t == TT_RSQUARE)
				{
					if (depth == 0)
						break;
					--depth;
				}
				else if (t == TT_COMMA && depth == 0)
					break;
				else if (t == TT_NEWLINE || t == TT_EOF)
					return false;
			}
		}

		if (Peek(i).GetType() == TT_COMMA)
		{
			++i;
			continue;
		}

		return Peek(i).GetType() == TT_RPAREN;
	}

	return false;
}

ParseResult Parser::StructDef()
{
	ParseResult res;

	if (!IsStructDeclStart())
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected 'Name : struct'"));

	Token varNameTok = currentToken;
	const bool isPublic = Peek(1).GetType() == TT_DBLCOLON; // 'Name :: struct'
	KnownStructNames().insert(std::get<std::string>(varNameTok.GetValue()));

	// name, ':' and 'struct'
	for (size_t i = 0; i < 3; ++i)
	{
		Advance();
		res.RegisterAdvancement();
	}

	if (currentToken.GetType() != TT_NEWLINE)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected NEWLINE after 'struct'"));

	std::vector<StructAttributeToken> attributeToks;

	while (true)
	{
		while (currentToken.GetType() == TT_NEWLINE)
		{
			Advance();
			res.RegisterAdvancement();
		}
		
		if (currentToken.GetType() != TT_IDENTIFIER)
			break;

		const std::string fieldName = std::get<std::string>(currentToken.GetValue());
		for (const auto& existing : attributeToks)
			if (existing.attributeName == fieldName)
				return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Duplicate field '" + fieldName + "'"));

		Advance();
		res.RegisterAdvancement();

		if (currentToken.GetType() != TT_COLON)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ':' after the field name '" + fieldName + "'"));

		Advance();
		res.RegisterAdvancement();

		if (!currentToken.HasValue() || !std::holds_alternative<std::string>(currentToken.GetValue()))
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected the type of field '" + fieldName + "'"));

		std::string fieldType = std::get<std::string>(currentToken.GetValue());

		Advance();
		res.RegisterAdvancement();

		res.Register(ArraySuffix(fieldType)); // 'i8[3]'
		if (res.HasError())
			return res;

		std::shared_ptr<Node> defaultValue = nullptr;
		if (currentToken.GetType() == TT_EQ)
		{
			Advance();
			res.RegisterAdvancement();

			defaultValue = res.Register(Expr());
			if (res.HasError())
				return res;
		}

		if (currentToken.GetType() != TT_NEWLINE)
			return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected NEWLINE after field '" + fieldName + "'"));

		Advance();
		res.RegisterAdvancement();

		attributeToks.push_back(StructAttributeToken(fieldType, fieldName, defaultValue));
	}

	if (currentToken.GetType() != TT_RCURLYBRACKET)
		return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected a field ('name : type') or '}'"));

	Advance();
	res.RegisterAdvancement();

	return res.Success(std::make_shared<StructDefNode>(varNameTok, attributeToks, isPublic));
}

bool Parser::IsStructDeclStart()
{
    return currentToken.GetType() == TT_IDENTIFIER && (Peek(1).GetType() == TT_COLON || Peek(1).GetType() == TT_DBLCOLON) && Peek(2).Matches(TT_KEYWORD, "struct");
}

ParseResult Parser::AttributeList()
{
    ParseResult res;
    std::vector<FuncAttribute> attrs;

    Advance();
    res.RegisterAdvancement();

    auto parseOne = [&]() -> bool
    {
        if (currentToken.GetType() != TT_STRING && currentToken.GetType() != TT_IDENTIFIER)
            return false;

        std::string attrName = std::get<std::string>(currentToken.GetValue());
        Advance();
        res.RegisterAdvancement();

        std::optional<std::vector<std::string>> args = std::nullopt;
        if (currentToken.GetType() == TT_LPAREN)
        {
			std::vector<std::string> foundArgs;

            Advance();
            res.RegisterAdvancement();

			if (currentToken.GetType() != TT_RPAREN)
			{
				while (true)
				{
					if (currentToken.GetType() != TT_STRING)
                		return false;

					foundArgs.push_back(std::get<std::string>(currentToken.GetValue()));

            		Advance();
            		res.RegisterAdvancement();

					// contiue when comma found for next arg
					if (currentToken.GetType() == TT_COMMA)
            		{
            		    Advance();
            		    res.RegisterAdvancement();
            		    continue;
            		}

					// break when a comma isn't found anymore
					break;
				}
			}

            if (currentToken.GetType() != TT_RPAREN)
                return false;
			
            Advance();
            res.RegisterAdvancement();

			args = foundArgs;
        }

        attrs.push_back({ attrName, args });
        return true;
    };

    if (!parseOne())
        return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected attribute name"));

    while (currentToken.GetType() == TT_COMMA)
    {
        Advance();
        res.RegisterAdvancement();
        if (!parseOne())
            return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected attribute name"));
    }

    if (currentToken.GetType() != TT_RSQUARE)
        return res.Failure(std::make_unique<InvalidSyntaxError>(currentToken.GetPosStart(), currentToken.GetPosEnd(), "Expected ']'"));
    Advance();
    res.RegisterAdvancement();

    m_pendingAttributes = attrs;
    return res.Success(nullptr);
}

ParseResult Parser::BinOp(std::function<ParseResult()> func_a, std::vector<std::string> ops, std::function<ParseResult()> func_b)
{
	if (func_b == nullptr)
		func_b = func_a;

	ParseResult res;
	auto left = res.Register(func_a());

	if (res.HasError())
		return res;

	while (std::find(ops.begin(), ops.end(), currentToken.GetType()) != ops.end())
	{
		Token opToken = currentToken;
		Advance();
		res.RegisterAdvancement();
		auto right = res.Register(func_b());
		if (res.HasError())
			return res;
		left = std::make_shared<BinOpNode>(left, opToken, right);
	}

	return res.Success(left);
}

ParseResult Parser::BinOp(std::function<ParseResult()> func_a, std::vector<std::pair<std::string, std::string>> typeValueOps, std::function<ParseResult()> func_b)
{
	if (func_b == nullptr)
		func_b = func_a;

	ParseResult res;
	auto left = res.Register(func_a());

	if (res.HasError())
		return res;

	while (true)
	{
		bool matched = false;
		for (auto& [type, value] : typeValueOps)
		{
			if (currentToken.GetType() == type && currentToken.Matches(type, value))
			{
				Token opToken = currentToken;
				Advance();
				res.RegisterAdvancement();

				auto right = res.Register(func_b());
				if (res.HasError())
					return res;

				left = std::make_shared<BinOpNode>(left, opToken, right);
				matched = true;
				break;
			}
		}

		if (!matched)
			break;
	}

	return res.Success(left);
}

void Parser::PrintWarnings()
{
	for (Warning warning : m_warnings)
	{
		std::string warningNote = "File \"" + warning.posStart.GetFileName() + "\", line " + std::to_string(warning.posStart.GetLineNumber());
		warningNote += "\nWarning: " + warning.details + "\n";

    	fmt::print(stderr, fmt::fg(fmt::color::yellow) | fmt::emphasis::bold, warningNote);
	}
}

std::shared_ptr<Node> ParseResult::Register(const ParseResult& res)
{
	advancementCount += res.advancementCount;
	if (res.error)
		this->error = std::make_unique<Error>(*res.error);

	return res.node;
}

std::optional<std::shared_ptr<Node>> ParseResult::TryRegister(const ParseResult& res)
{
	if (res.HasError())
	{
		toReverseCount = res.GetAdvancementCount();
		return std::nullopt;
	}
	return Register(res);
}

void ParseResult::RegisterAdvancement()
{
	advancementCount++;
}

ParseResult& ParseResult::Success(std::shared_ptr<Node> node)
{
	this->node = node;
	return *this;
}

ParseResult& ParseResult::Failure(std::unique_ptr<Error> error)
{
	if (!this->error || advancementCount == 0)
		this->error = std::move(error);
	return *this;
}
