// SPDX-License-Identifier: GPL-3.0-only
/* sc_indent.cpp — port de ScCodeEditor::indent / indentationLevel (sc_editor.cpp L597/L709).
 *
 * See sc_indent.h for the two non-obvious rules and the
 * provenance/license.
 *
 * CAREFUL — the IDE has TWO different accountings and they do not agree with each
 * other: - `indent()` (L597) uses an ACCUMULATIVE `global_level` and a stack of
 * marks (`global_level += level; stack.push(global_level)`), and pops when
 * `global_level < stack.top()`. That is the one that runs when Return is pressed
 * and it is the one that reproduces the indentation seen in the IDE: a block with
 * TWO openers (`Ndef(\x, {`) needs TWO closers to pop the level. -
 * `indentationLevel()` (L709) pushes the block `level` as is, so that case ends up
 * "one level too high" there. This port uses the ACCUMULATIVE one (the `indent()`
 * one), which is the one that gives visual parity (see the snippet table in
 * `tests/indent_test.cpp`, with the `}` case).
 *
 * Other deliberate differences: - `indent_level_at(line, col)` stops at a POINT
 * instead of the block start, because what we need is "which indentation belongs
 * to the line I am about to create with Return": that depends on the tokens of
 * the current line that remain to the LEFT of the caret (the ones on the right
 * move to the new line). - The IDE relies on QTextBlockUserData already cached by
 * the highlighter; here we lex the document with `lex_document()` (S0), which
 * gives the SAME tokens: WhiteSpace, comments and string contents are not stored,
 * so the parentheses inside them do not count (same as in the IDE). - The two
 * special cases of `indent()` (L657-668) for strings and multi-line comments ARE
 * ported: the IDE does not reindent a block if some part of it
 * was lexed inside a comment (`isInMultilineComment`) or if the block is exactly
 * the start of one; and if the block STARTS inside a string it indents it at
 * level 0. For the NEW Return line the same idea holds looking at the state AT
 * THE CARET: inside a comment or a string ⇒ level 0.
 */

#include "sc_indent.h"

namespace sc_code {

namespace {

/* `QStack<int> stack` + `int global_level` + `int level` de ScCodeEditor::indent. */
struct LevelState {
	std::vector<int> stack;
	int globalLevel;
	int level;

	LevelState(): globalLevel(0), level(0) {}

	void feed(const Token &t) {
		if (t.type == OpeningBracket) {
			/* Rule 1 (the non-obvious one): `(` in column 0 with an EMPTY stack
			 * does not add. */
			if (t.character != '(' || !stack.empty() || t.col != 0)
				++level;
		} else if (t.type == ClosingBracket) {
			if (level)
				--level;
			else if (globalLevel) {
				--globalLevel;
				if (!stack.empty() && globalLevel < stack.back())
					stack.pop_back();
			}
		}
	}

	void feed_line(const LineTokens &lt, const std::vector<Token> &tokens) {
		for (int i = lt.tokenBegin; i < lt.tokenEnd; ++i)
			feed(tokens[(size_t)i]);
	}

	/* End of block: the pending level is pushed as ONE accumulated mark. */
	void end_of_block() {
		if (level) {
			globalLevel += level;
			stack.push_back(globalLevel);
			level = 0;
		}
	}
};

} // namespace

int indent_level_for_line(const DocumentTokens &doc, int line) {
	LevelState st;
	for (int b = 0; b < (int)doc.lines.size(); ++b) {
		const LineTokens &lt = doc.lines[(size_t)b];

		if (b == line) {
			/* IDE `block_start_in_string`: if the block starts inside a string,
			 * it is indented at level 0 (that is, the indentation is removed). */
			if (lt.stateIn == InString)
				return 0;
			/* IDE `indent()`: a block that STARTS with a closer is indented to the
			 * stack level AFTER processing it (so the `}` goes back to the column of
			 * its opener); the rest are indented at the level they start with. */
			const bool startsWithCloser =
				lt.tokenBegin < lt.tokenEnd && doc.tokens[(size_t)lt.tokenBegin].type == ClosingBracket;
			const int before = (int)st.stack.size();
			st.feed_line(lt, doc.tokens);
			st.end_of_block();
			return startsWithCloser ? (int)st.stack.size() : before;
		}

		st.feed_line(lt, doc.tokens);
		st.end_of_block();
	}
	return 0;
}

int indent_level_at(const DocumentTokens &doc, int line, int col) {
	LevelState st;
	for (int b = 0; b <= line && b < (int)doc.lines.size(); ++b) {
		const LineTokens &lt = doc.lines[(size_t)b];
		for (int i = lt.tokenBegin; i < lt.tokenEnd; ++i) {
			const Token &t = doc.tokens[(size_t)i];
			if (b == line && t.col >= col)
				break; /* the tokens to the right of the caret move to the new line */
			st.feed(t);
		}
		st.end_of_block(); /* the cut IS the end of block for the new line */
	}
	return (int)st.stack.size();
}

int indent_level_for_line_at_offset(const std::string &text, int offset) {
	if (offset < 0)
		offset = 0;
	if (offset > (int)text.size())
		offset = (int)text.size();

	const DocumentTokens doc = lex_document(text);
	return indent_level_for_line(doc, doc.line_of_offset(offset));
}

namespace {

/* Lexical state AT THE END of `prefix` (the part of the line left of the
 * caret), starting at `stateIn`. It is the "in_comment"/"in_string" the IDE
 * carries into the block that is about to be created by Return. */
int lex_state_at(const std::string &prefix, int stateIn) {
	if (prefix.empty())
		return stateIn;
	ScLexer lexer(prefix, 0, stateIn);
	const int size = (int)prefix.size();
	while (lexer.offset() < size) {
		const int pos = lexer.offset();
		int len = 0;
		if (lexer.state() == InCode) {
			lexer.nextToken(len);
			if (lexer.offset() <= pos)
				break;
		} else {
			lexer.nextToken(len); /* InString/InSymbol/comment: consumes block by block */
		}
	}
	return lexer.state();
}

} // namespace

int indent_level_at_offset(const std::string &text, int offset) {
	if (offset < 0)
		offset = 0;
	if (offset > (int)text.size())
		offset = (int)text.size();

	const DocumentTokens doc = lex_document(text);
	const int line = doc.line_of_offset(offset);
	const LineTokens &lt = doc.lines[(size_t)line];
	const int col = offset - lt.start;

	/* IDE rule (L657-668): if the caret ended up inside a comment or a string, the
	 * new line is not indented. */
	const int state = lex_state_at(text.substr((size_t)lt.start, (size_t)col), lt.stateIn);
	if (state >= InComment || state == InString)
		return 0;

	return indent_level_at(doc, line, col);
}

LineIndent indent_for_line_at_offset(const std::string &text, int offset) {
	if (offset < 0)
		offset = 0;
	if (offset > (int)text.size())
		offset = (int)text.size();

	const DocumentTokens doc = lex_document(text);
	const int line = doc.line_of_offset(offset);
	const LineTokens &lt = doc.lines[(size_t)line];

	LineIndent r;
	r.level = indent_level_for_line(doc, line);
	r.apply = !lt.isInMultilineComment;
	if (r.apply && text.compare((size_t)lt.start, (size_t)lt.length, "/*") == 0)
		r.apply = false; /* the lexer does not see the start of a comment as such when deciding */
	return r;
}

std::vector<LineIndent> indent_levels_for_range(const std::string &text, int firstLine, int lastLine) {
	std::vector<LineIndent> out;
	if (firstLine < 0)
		firstLine = 0;
	if (lastLine < firstLine)
		return out;
	const DocumentTokens doc = lex_document(text);
	if (firstLine >= (int)doc.lines.size())
		return out;
	if (lastLine >= (int)doc.lines.size())
		lastLine = (int)doc.lines.size() - 1;
	LevelState st;
	for (int b = 0; b <= lastLine; ++b) {
		const LineTokens &lt = doc.lines[(size_t)b];
		/* Same level rule as indent_level_for_line, but on the accumulated state:
		 * one pass over the document, not one per line. */
		const bool startsWithCloser =
			lt.tokenBegin < lt.tokenEnd && doc.tokens[(size_t)lt.tokenBegin].type == ClosingBracket;
		const int before = (int)st.stack.size();
		if (startsWithCloser) {
			st.feed_line(lt, doc.tokens);
			st.end_of_block();
		}
		if (b >= firstLine) {
			LineIndent r;
			r.level = lt.stateIn == InString ? 0 : (startsWithCloser ? (int)st.stack.size() : before);
			r.apply = !lt.isInMultilineComment;
			if (r.apply && text.compare((size_t)lt.start, (size_t)lt.length, "/*") == 0)
				r.apply = false;
			out.push_back(r);
		}
		if (!startsWithCloser) {
			st.feed_line(lt, doc.tokens);
			st.end_of_block();
		}
	}
	return out;
}

namespace {

/* The `Highlight` cache stores EVERY token (whitespace and comments included),
 * while `lex_line` stores only the ones the regions consume. For the indent
 * rules only the brackets matter, and a line "starts with a closer" when its
 * first STORABLE token is one — so skip the ones `lex_line` filters out. */
bool first_storable_is_closer(const std::vector<Token> &toks) {
	for (size_t i = 0; i < toks.size(); ++i) {
		const TokenType t = toks[i].type;
		if (t == WhiteSpace || t == SingleLineComment || t == MultiLineCommentStart)
			continue;
		return t == ClosingBracket;
	}
	return false;
}

void feed_tokens(LevelState &st, const std::vector<Token> &toks, int colCutoff) {
	for (size_t i = 0; i < toks.size(); ++i) {
		if (colCutoff >= 0 && toks[i].col >= colCutoff)
			break;
		st.feed(toks[i]);
	}
}

} // namespace

int indent_level_at_hl(Highlight &hl, const Buffer &buf, int line, int col) {
	const int count = buf.line_count();
	if (count <= 0)
		return 0;
	if (line < 0)
		line = 0;
	if (line >= count)
		line = count - 1;
	if (col < 0)
		col = 0;
	if (col > buf.line_length(line))
		col = buf.line_length(line);

	LevelState st;
	for (int b = 0; b <= line; ++b) {
		const std::vector<Token> &toks = hl.ensure(buf, b);
		feed_tokens(st, toks, b == line ? col : -1);
		st.end_of_block(); /* the cut IS the end of block for the new line */
	}

	/* Same IDE exception as `indent_level_at_offset`: inside a comment or a
	 * string at the caret, the new line is not indented. */
	const int state = lex_state_at(buf.line_text(line).substr(0, (size_t)col), hl.state_in(line));
	if (state >= InComment || state == InString)
		return 0;
	return (int)st.stack.size();
}

LineIndent indent_for_line_hl(Highlight &hl, const Buffer &buf, int line) {
	const int count = buf.line_count();
	if (count <= 0)
		return LineIndent{0, false};
	if (line < 0)
		line = 0;
	if (line >= count)
		line = count - 1;

	LevelState st;
	for (int b = 0; b < line; ++b) {
		feed_tokens(st, hl.ensure(buf, b), -1);
		st.end_of_block();
	}
	const std::vector<Token> &toks = hl.ensure(buf, line);
	LineIndent r;
	if (hl.state_in(line) == InString) {
		r.level = 0;
	} else {
		const bool startsWithCloser = first_storable_is_closer(toks);
		const int before = (int)st.stack.size();
		feed_tokens(st, toks, -1);
		st.end_of_block();
		r.level = startsWithCloser ? (int)st.stack.size() : before;
	}
	r.apply = !hl.in_multiline_comment(line);
	if (r.apply && buf.line_text(line).compare(0, 2, "/*") == 0)
		r.apply = false; /* same as `indent_for_line_at_offset` */
	return r;
}

std::vector<LineIndent> indent_levels_for_range_hl(Highlight &hl, const Buffer &buf, int firstLine,
											 int lastLine) {
	std::vector<LineIndent> out;
	if (firstLine < 0)
		firstLine = 0;
	if (lastLine < firstLine)
		return out;
	const int count = buf.line_count();
	if (firstLine >= count)
		return out;
	if (lastLine >= count)
		lastLine = count - 1;
	LevelState st;
	for (int b = 0; b <= lastLine; ++b) {
		const std::vector<Token> &toks = hl.ensure(buf, b);
		const bool startsWithCloser = first_storable_is_closer(toks);
		const int before = (int)st.stack.size();
		if (startsWithCloser) {
			feed_tokens(st, toks, -1);
			st.end_of_block();
		}
		if (b >= firstLine) {
			LineIndent r;
			r.level = hl.state_in(b) == InString ? 0 : (startsWithCloser ? (int)st.stack.size() : before);
			r.apply = !hl.in_multiline_comment(b);
			if (r.apply && buf.line_text(b).compare(0, 2, "/*") == 0)
				r.apply = false;
			out.push_back(r);
		}
		if (!startsWithCloser) {
			feed_tokens(st, toks, -1);
			st.end_of_block();
		}
	}
	return out;
}

std::string indent_string(int level, int indentWidth) {
	if (level <= 0 || indentWidth <= 0)
		return std::string();
	return std::string((size_t)(level * indentWidth), ' ');
}

} // namespace sc_code
