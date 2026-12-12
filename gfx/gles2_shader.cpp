/* gles2_shader.cpp — GLSL ES 1.00 subset: lexer, parser, interpreter.
 *
 * Accepted subset (anything else is a compile error, reported in the info
 * log — never silently ignored):
 *   declarations: precision (ignored), attribute/uniform/varying/const,
 *                 types float,int,bool,vec2,vec3,vec4,mat4,sampler2D,void
 *   statements:   blocks, local declarations, expression, if/else, for
 *                 (iteration-capped), return, discard, break, continue
 *   expressions:  literals, identifiers, swizzles (.xyzw/.rgba/.stpq),
 *                 + - * / %, unary -/!, comparisons, &&, ||, ?:, assignment,
 *                 constructors vec2/3/4/mat4, user functions (depth-capped),
 *                 builtins: mix dot cross normalize length clamp min max
 *                 step smoothstep abs floor ceil fract sqrt mod radians,
 *                 texture2D
 */
#include "gles2_int.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace gles2 {

/* ------------------------------------------------------------------ */
/* Value model                                                         */
/* ------------------------------------------------------------------ */

/* VType is declared in gles2_int.h so LinkData and the GL entry points
 * share one encoding. */

static int vec_size(VType t) {
    switch (t) {
    case V_FLOAT: case V_INT: case V_BOOL: return 1;
    case V_VEC2: return 2;
    case V_VEC3: return 3;
    case V_VEC4: return 4;
    case V_MAT4: return 16;
    default: return 0;
    }
}
static const char *vt_name(VType t) {
    switch (t) {
    case V_VOID: return "void";
    case V_FLOAT: return "float";
    case V_INT: return "int";
    case V_BOOL: return "bool";
    case V_VEC2: return "vec2";
    case V_VEC3: return "vec3";
    case V_VEC4: return "vec4";
    case V_MAT4: return "mat4";
    case V_SAMPLER: return "sampler2D";
    }
    return "?";
}

struct Val {
    VType t = V_VOID;
    float x[4] = {0, 0, 0, 0};
    float m[16];
    bool b = false;
    Val() { memset(m, 0, sizeof(m)); }
    static Val f(float v) { Val r; r.t = V_FLOAT; r.x[0] = v; return r; }
    static Val vec(VType t, float a, float b2, float c, float d) {
        Val r; r.t = t; r.x[0] = a; r.x[1] = b2; r.x[2] = c; r.x[3] = d;
        return r;
    }
    float comp(int i) const { return i < 4 ? x[i] : 0.f; }
};

/* ------------------------------------------------------------------ */
/* AST                                                                 */
/* ------------------------------------------------------------------ */

enum NodeType { N_NUM, N_VAR, N_SWIZZLE, N_BINOP, N_UNOP, N_CALL, N_ASSIGN, N_COND };
enum StmtType { S_EXPR, S_DECL, S_IF, S_FOR, S_RET, S_BLOCK, S_DISCARD, S_BREAK, S_CONT, S_EMPTY };
enum SymKind { SK_CONST, SK_ATTRIBUTE, SK_UNIFORM, SK_VARYING, SK_LOCAL };

struct Symbol {
    std::string name;
    VType type = V_FLOAT;
    SymKind kind = SK_LOCAL;
    float const_val[4] = {0, 0, 0, 0};
};

struct Node {
    NodeType t = N_NUM;
    float num = 0;
    bool is_int = false;
    std::string name;
    std::string swiz;
    char op = 0;
    int line = 0;
    std::vector<Node *> kids;
    ~Node() { for (Node *k : kids) delete k; }
};

struct Stmt {
    StmtType t = S_EMPTY;
    Node *expr = NULL;
    VType decl_type = V_VOID;
    struct Decl { std::string name; Node *init; };
    std::vector<Decl> decls;
    Stmt *child = NULL, *child2 = NULL, *child3 = NULL;
    Node *update = NULL; /* for-loop update expression */
    int line = 0;
    ~Stmt() {
        delete expr;
        delete update;
        for (auto &d : decls) delete d.init;
        delete child;
        delete child2;
        delete child3;
    }
};

struct FuncDecl {
    std::string name;
    VType ret = V_VOID;
    std::vector<std::pair<VType, std::string>> params;
    Stmt *body = NULL;
    ~FuncDecl() { delete body; }
};

struct Ast {
    bool ok = false;
    std::string err;
    std::vector<Symbol> globals;
    std::vector<FuncDecl *> funcs;
    FuncDecl *main = NULL;
    bool writes_gl_position = false;
    bool writes_gl_fragcolor = false;
    ~Ast() { for (FuncDecl *f : funcs) delete f; }
};

/* ------------------------------------------------------------------ */
/* Lexer                                                               */
/* ------------------------------------------------------------------ */

enum Tok { T_ID, T_NUM, T_PUNCT, T_END };
struct Lexer {
    const std::string &src;
    size_t pos = 0;
    int line = 1;
    Tok t = T_END;
    std::string text;
    explicit Lexer(const std::string &s) : src(s) { next(); }
    void next() {
        for (;;) {
            while (pos < src.size() && isspace((unsigned char)src[pos])) {
                if (src[pos] == '\n') line++;
                pos++;
            }
            if (pos + 1 < src.size() && src[pos] == '/' && src[pos + 1] == '/') {
                while (pos < src.size() && src[pos] != '\n') pos++;
                continue;
            }
            if (pos + 1 < src.size() && src[pos] == '/' && src[pos + 1] == '*') {
                pos += 2;
                while (pos + 1 < src.size() && !(src[pos] == '*' && src[pos + 1] == '/')) {
                    if (src[pos] == '\n') line++;
                    pos++;
                }
                if (pos + 1 < src.size()) pos += 2;
                continue;
            }
            break;
        }
        if (pos >= src.size()) { t = T_END; return; }
        char ch = src[pos];
        if (isalpha((unsigned char)ch) || ch == '_') {
            size_t s = pos;
            while (pos < src.size() &&
                   (isalnum((unsigned char)src[pos]) || src[pos] == '_'))
                pos++;
            t = T_ID;
            text = src.substr(s, pos - s);
            return;
        }
        if (isdigit((unsigned char)ch) ||
            (ch == '.' && pos + 1 < src.size() &&
             isdigit((unsigned char)src[pos + 1]))) {
            size_t s = pos;
            while (pos < src.size() &&
                   (isdigit((unsigned char)src[pos]) || src[pos] == '.' ||
                    src[pos] == 'e' || src[pos] == 'E' ||
                    ((src[pos] == '+' || src[pos] == '-') && pos > s &&
                     (src[pos - 1] == 'e' || src[pos - 1] == 'E'))))
                pos++;
            if (pos < src.size() && (src[pos] == 'f' || src[pos] == 'F')) pos++;
            t = T_NUM;
            text = src.substr(s, pos - s);
            return;
        }
        static const char *p2[] = {"<=", ">=", "==", "!=", "&&", "||", NULL};
        for (int i = 0; p2[i]; i++) {
            if (src.compare(pos, 2, p2[i]) == 0) {
                t = T_PUNCT;
                text = p2[i];
                pos += 2;
                return;
            }
        }
        t = T_PUNCT;
        text = std::string(1, ch);
        pos++;
    }
    bool eat(const char *p) {
        if (t == T_PUNCT && text == p) { next(); return true; }
        return false;
    }
    bool peek(const char *p) const { return t == T_PUNCT && text == p; }
    bool kw(const char *k) const { return t == T_ID && text == k; }
};

/* ------------------------------------------------------------------ */
/* Parser                                                              */
/* ------------------------------------------------------------------ */

static VType type_of(const std::string &id) {
    if (id == "float") return V_FLOAT;
    if (id == "int") return V_INT;
    if (id == "bool") return V_BOOL;
    if (id == "vec2") return V_VEC2;
    if (id == "vec3") return V_VEC3;
    if (id == "vec4") return V_VEC4;
    if (id == "mat4") return V_MAT4;
    if (id == "sampler2D") return V_SAMPLER;
    return V_VOID;
}

struct Parser {
    Lexer lx;
    Ast &ast;
    explicit Parser(const std::string &src, Ast &a) : lx(src), ast(a) {}

    bool is_type(const std::string &id) const { return type_of(id) != V_VOID; }

    void fail(int line, const std::string &msg) {
        if (ast.err.empty()) {
            char buf[64];
            snprintf(buf, sizeof(buf), "line %d: ", line);
            ast.err = std::string(buf) + msg;
        }
    }

    Node *primary() {
        if (lx.t == T_NUM) {
            bool is_int = lx.text.find('.') == std::string::npos &&
                          lx.text.find('e') == std::string::npos &&
                          lx.text.find('E') == std::string::npos;
            float v = (float)strtod(lx.text.c_str(), NULL);
            Node *n = new Node();
            n->t = N_NUM;
            n->num = v;
            n->is_int = is_int;
            n->line = lx.line;
            lx.next();
            return n;
        }
        if (lx.eat("(")) {
            Node *e = expr();
            if (!lx.eat(")")) fail(lx.line, "expected ')'");
            return e;
        }
        if (lx.t == T_ID) {
            int line = lx.line;
            std::string id = lx.text;
            lx.next();
            if (lx.peek("(")) {
                lx.next();
                Node *call = new Node();
                call->t = N_CALL;
                call->name = id;
                call->line = line;
                if (!lx.peek(")")) {
                    for (;;) {
                        Node *a = expr();
                        if (a) call->kids.push_back(a);
                        if (lx.eat(",")) continue;
                        break;
                    }
                }
                if (!lx.eat(")")) fail(lx.line, "expected ')' after arguments");
                return call;
            }
            Node *n = new Node();
            n->t = N_VAR;
            n->name = id;
            n->line = line;
            return n;
        }
        fail(lx.line, "unexpected token in expression");
        return NULL;
    }

    Node *postfix() {
        Node *e = primary();
        while (e && lx.peek(".")) {
            int line = lx.line;
            lx.next();
            if (lx.t != T_ID) { fail(line, "expected swizzle after '.'"); break; }
            std::string s = lx.text;
            lx.next();
            Node *n = new Node();
            n->t = N_SWIZZLE;
            n->swiz = s;
            n->line = line;
            if (e->t == N_VAR) {
                n->name = e->name; /* var.swizzle folds into one node */
                delete e;
            } else {
                n->kids.push_back(e);
            }
            e = n;
        }
        return e;
    }
    Node *unary() {
        if (lx.t == T_PUNCT && (lx.text == "-" || lx.text == "!" || lx.text == "+")) {
            char op = lx.text[0];
            int line = lx.line;
            lx.next();
            Node *k = unary();
            if (!k) return NULL;
            if (op == '+') return k;
            Node *n = new Node();
            n->t = N_UNOP;
            n->op = op;
            n->line = line;
            n->kids.push_back(k);
            return n;
        }
        return postfix();
    }
    Node *bin_chain(Node *(*sub)(Parser *), const char *const ops[], size_t n) {
        Node *l = sub(this);
        while (l) {
            bool hit = false;
            for (size_t i = 0; i < n; i++)
                if (lx.peek(ops[i])) { hit = true; break; }
            if (!hit) break;
            int line = lx.line;
            std::string op = lx.text;
            lx.next();
            Node *r = sub(this);
            if (!r) return l;
            Node *nn = new Node();
            nn->t = N_BINOP;
            nn->line = line;
            if (op == "==") nn->op = 'E';
            else if (op == "!=") nn->op = 'N';
            else if (op == "<=") nn->op = 'L';
            else if (op == ">=") nn->op = 'G';
            else nn->op = op[0];
            nn->kids.push_back(l);
            nn->kids.push_back(r);
            l = nn;
        }
        return l;
    }
    static Node *unary_f(Parser *p) { return p->unary(); }
    static Node *mul_f(Parser *p) {
        static const char *ops[] = {"*", "/", "%"};
        return p->bin_chain(&Parser::unary_f, ops, 3);
    }
    static Node *add_f(Parser *p) {
        static const char *ops[] = {"+", "-"};
        return p->bin_chain(&Parser::mul_f, ops, 2);
    }
    static Node *rel_f(Parser *p) {
        static const char *ops[] = {"<", ">", "<=", ">="};
        return p->bin_chain(&Parser::add_f, ops, 4);
    }
    static Node *eq_f(Parser *p) {
        static const char *ops[] = {"==", "!="};
        return p->bin_chain(&Parser::rel_f, ops, 2);
    }
    static Node *land_f(Parser *p) {
        static const char *ops[] = {"&&"};
        return p->bin_chain(&Parser::eq_f, ops, 1);
    }
    static Node *lor_f(Parser *p) {
        static const char *ops[] = {"||"};
        return p->bin_chain(&Parser::land_f, ops, 1);
    }
    Node *ternary() {
        Node *c = lor_f(this);
        if (!c) return NULL;
        if (lx.peek("?")) {
            int line = lx.line;
            lx.next();
            Node *a = expr();
            if (!lx.eat(":")) fail(line, "expected ':' in ?:");
            Node *b = ternary();
            if (!a || !b) return c;
            Node *n = new Node();
            n->t = N_COND;
            n->line = line;
            n->kids.push_back(c);
            n->kids.push_back(a);
            n->kids.push_back(b);
            return n;
        }
        return c;
    }
    Node *expr() {
        Node *l = ternary();
        if (!l) return NULL;
        if ((l->t == N_VAR || (l->t == N_SWIZZLE && !l->name.empty())) &&
            lx.peek("=")) {
            int line = lx.line;
            lx.next();
            Node *rhs = expr();
            if (!rhs) return l;
            Node *n = new Node();
            n->t = N_ASSIGN;
            n->line = line;
            n->kids.push_back(l);
            n->kids.push_back(rhs);
            return n;
        }
        return l;
    }

    bool parse_type(std::string &qual, VType &ty, std::string &name) {
        qual.clear();
        for (;;) {
            if (lx.kw("lowp") || lx.kw("mediump") || lx.kw("highp") ||
                lx.kw("const") || lx.kw("attribute") || lx.kw("uniform") ||
                lx.kw("varying")) {
                qual += lx.text;
                qual += " ";
                lx.next();
            } else {
                break;
            }
        }
        if (lx.t != T_ID || !is_type(lx.text)) return false;
        ty = type_of(lx.text);
        lx.next();
        if (lx.t != T_ID) return false;
        name = lx.text;
        lx.next();
        return true;
    }

    Stmt *statement() {
        Stmt *s = new Stmt();
        s->line = lx.line;
        if (lx.eat(";")) { s->t = S_EMPTY; return s; }
        if (lx.peek("{")) { s->t = S_BLOCK; s->child = stmt_list_braced(); return s; }
        if (lx.kw("if")) {
            lx.next();
            if (!lx.eat("(")) { fail(lx.line, "expected '(' after if"); return s; }
            s->t = S_IF;
            s->expr = expr();
            if (!lx.eat(")")) fail(lx.line, "expected ')' after if condition");
            s->child = statement();
            if (lx.kw("else")) {
                lx.next();
                s->child2 = statement();
            }
            return s;
        }
        if (lx.kw("for")) {
            lx.next();
            if (!lx.eat("(")) { fail(lx.line, "expected '(' after for"); return s; }
            s->t = S_FOR;
            s->child = for_init();
            if (!lx.eat(";")) fail(lx.line, "expected ';' after for init");
            if (!lx.peek(";")) s->expr = expr();
            if (!lx.eat(";")) fail(lx.line, "expected ';' after for condition");
            if (!lx.peek(")")) s->update = expr_stmt_node();
            if (!lx.eat(")")) fail(lx.line, "expected ')' after for clauses");
            s->child3 = statement();
            return s;
        }
        if (lx.kw("return")) {
            lx.next();
            s->t = S_RET;
            if (!lx.peek(";")) s->expr = expr();
            if (!lx.eat(";")) fail(lx.line, "expected ';' after return");
            return s;
        }
        if (lx.kw("discard")) {
            lx.next();
            s->t = S_DISCARD;
            if (!lx.eat(";")) fail(lx.line, "expected ';' after discard");
            return s;
        }
        if (lx.kw("break")) {
            lx.next(); s->t = S_BREAK;
            if (!lx.eat(";")) fail(lx.line, "expected ';'");
            return s;
        }
        if (lx.kw("continue")) {
            lx.next(); s->t = S_CONT;
            if (!lx.eat(";")) fail(lx.line, "expected ';'");
            return s;
        }
        if (lx.t == T_ID && is_type(lx.text)) {
            s->t = S_DECL;
            std::string qual, name;
            VType ty;
            if (!parse_type(qual, ty, name)) { fail(lx.line, "bad declaration"); return s; }
            s->decl_type = ty;
            for (;;) {
                Stmt::Decl d;
                d.name = name;
                d.init = NULL;
                if (lx.peek("=")) {
                    lx.next();
                    d.init = expr();
                }
                s->decls.push_back(d);
                if (lx.eat(",")) {
                    if (lx.t != T_ID) { fail(lx.line, "expected identifier"); break; }
                    name = lx.text;
                    lx.next();
                    continue;
                }
                break;
            }
            if (!lx.eat(";")) fail(lx.line, "expected ';' after declaration");
            return s;
        }
        s->t = S_EXPR;
        s->expr = expr();
        if (!lx.eat(";")) fail(lx.line, "expected ';' after expression");
        return s;
    }
    Stmt *for_init() {
        if (lx.peek(";")) return NULL;
        Stmt *s = new Stmt();
        s->line = lx.line;
        if (lx.t == T_ID && is_type(lx.text)) {
            s->t = S_DECL;
            std::string qual, name;
            VType ty;
            if (!parse_type(qual, ty, name)) { fail(lx.line, "bad for-init declaration"); return s; }
            s->decl_type = ty;
            for (;;) {
                Stmt::Decl d;
                d.name = name;
                d.init = NULL;
                if (lx.peek("=")) { lx.next(); d.init = expr(); }
                s->decls.push_back(d);
                if (lx.eat(",")) {
                    if (lx.t != T_ID) { fail(lx.line, "expected identifier"); break; }
                    name = lx.text;
                    lx.next();
                    continue;
                }
                break;
            }
            return s; /* caller consumes ';' */
        }
        s->t = S_EXPR;
        s->expr = expr();
        return s;
    }
    Node *expr_stmt_node() {
        Node *e = expr();
        if (!lx.eat(";")) fail(lx.line, "expected ';' in for update");
        return e;
    }
    /* '{' stmts '}' — the statements chain as nested wrapper blocks */
    Stmt *stmt_list_braced() {
        if (!lx.eat("{")) { fail(lx.line, "expected '{'"); return NULL; }
        Stmt *chain = stmt_chain();
        if (!lx.eat("}")) fail(lx.line, "expected '}'");
        Stmt *blk = new Stmt();
        blk->t = S_BLOCK;
        blk->line = lx.line;
        blk->child = chain;
        return blk;
    }
    Stmt *stmt_chain() {
        if (lx.peek("}") || lx.t == T_END) return NULL;
        Stmt *first = statement();
        Stmt *rest = stmt_chain();
        if (rest) {
            Stmt *w = new Stmt();
            w->t = S_BLOCK;
            w->child = first;
            w->child2 = rest; /* chain link, same scope by design */
            return w;
        }
        return first;
    }

    void global_or_function() {
        if (lx.kw("precision")) {
            lx.next();
            if (lx.t == T_ID) lx.next(); /* lowp/mediump/highp */
            if (lx.t == T_ID) lx.next(); /* float */
            if (!lx.eat(";")) fail(lx.line, "expected ';' after precision");
            return;
        }
        std::string qual, name;
        VType ty;
        int start_line = lx.line;
        if (lx.kw("void")) {
            /* void may appear only as a function return type */
            lx.next();
            ty = V_VOID;
            if (lx.t != T_ID) {
                fail(lx.line, "expected function name after void");
                return;
            }
            name = lx.text;
            lx.next();
        } else if (!parse_type(qual, ty, name)) {
            fail(lx.line, "expected a declaration or function");
            lx.next();
            return;
        }
        bool is_attr = qual.find("attribute") != std::string::npos;
        bool is_uni = qual.find("uniform") != std::string::npos;
        bool is_var = qual.find("varying") != std::string::npos;
        bool is_const = qual.find("const") != std::string::npos;
        if (lx.peek("(") && !is_attr && !is_uni && !is_var && !is_const) {
            lx.next();
            FuncDecl *f = new FuncDecl();
            f->name = name;
            f->ret = ty;
            if (!lx.peek(")")) {
                for (;;) {
                    if (lx.kw("void") ) {
                        /* void main(void): the lone void parameter */
                        lx.next();
                        break;
                    }
                    std::string q2, pn;
                    VType pt;
                    if (!parse_type(q2, pt, pn)) {
                        fail(lx.line, "bad parameter type");
                        break;
                    }
                    if (pt == V_SAMPLER) fail(lx.line, "sampler parameters are not supported");
                    if (pt == V_VOID) fail(lx.line, "void parameters are not allowed");
                    f->params.push_back({pt, pn});
                    if (lx.eat(",")) continue;
                    break;
                }
            }
            if (!lx.eat(")")) fail(lx.line, "expected ')' after parameters");
            f->body = stmt_list_braced();
            ast.funcs.push_back(f);
            if (f->name == "main") {
                if (f->ret != V_VOID || !f->params.empty())
                    fail(start_line, "main must be void main(void)");
                if (ast.main) fail(start_line, "duplicate main()");
                ast.main = f;
            }
            return;
        }
        for (;;) {
            if (ty == V_VOID) fail(start_line, "void variable");
            if (ty == V_SAMPLER && !is_uni)
                fail(start_line, "sampler2D is only allowed as a uniform");
            Symbol sym;
            sym.name = name;
            sym.type = ty;
            sym.kind = is_attr ? SK_ATTRIBUTE : is_uni ? SK_UNIFORM
                       : is_var ? SK_VARYING : SK_CONST;
            if (lx.peek("=")) {
                lx.next();
                Node *init = expr();
                if (is_const && init && init->t == N_NUM) {
                    sym.const_val[0] = init->num;
                } else if (is_const) {
                    fail(start_line, "const global initializer must be a literal");
                } else {
                    fail(start_line, "global initializers are only allowed on const");
                }
                delete init;
            }
            ast.globals.push_back(sym);
            if (lx.eat(",")) {
                if (lx.t != T_ID) { fail(lx.line, "expected identifier"); break; }
                name = lx.text;
                lx.next();
                continue;
            }
            break;
        }
        if (!lx.eat(";")) fail(lx.line, "expected ';' after global declaration");
    }

    /* compile-time detection of the required outputs */
    static bool walk_writes(const Stmt *s, const char *target) {
        if (!s) return false;
        switch (s->t) {
        case S_EXPR:
            return node_writes(s->expr, target);
        case S_DECL:
            for (const auto &d : s->decls)
                if (node_writes(d.init, target)) return true;
            return false;
        case S_IF:
            return walk_writes(s->child, target) || walk_writes(s->child2, target);
        case S_FOR:
            return walk_writes(s->child3, target) || node_writes(s->update, target);
        case S_RET:
            return false;
        case S_BLOCK:
            return walk_writes(s->child, target) || walk_writes(s->child2, target);
        default:
            return false;
        }
    }
    static bool node_writes(const Node *n, const char *target) {
        if (!n) return false;
        if (n->t == N_ASSIGN && n->kids.size() == 2 &&
            n->kids[0]->name == target)
            return true;
        for (const Node *k : n->kids)
            if (node_writes(k, target)) return true;
        return false;
    }
    /* every call must resolve to a constructor, user function or builtin */
    static bool is_known_call(const std::string &name) {
        if (type_of(name) != V_VOID) return true; /* constructor */
        static const char *const builtins[] = {
            "mix", "dot", "cross", "normalize", "length", "clamp", "min",
            "max", "step", "smoothstep", "abs", "floor", "ceil", "fract",
            "sqrt", "mod", "radians", "texture2D", NULL,
        };
        for (const char *const *b = builtins; *b; b++)
            if (name == *b) return true;
        return false;
    }
    static bool node_calls_ok(const Node *n, const Ast &ast, int &line,
                              std::string &bad) {
        if (!n) return true;
        if (n->t == N_CALL && !is_known_call(n->name)) {
            bool user = false;
            for (const FuncDecl *f : ast.funcs)
                if (f->name == n->name) { user = true; break; }
            if (!user) { line = n->line; bad = n->name; return false; }
        }
        for (const Node *k : n->kids)
            if (!node_calls_ok(k, ast, line, bad)) return false;
        return true;
    }
    static bool stmt_calls_ok(const Stmt *s, const Ast &ast, int &line,
                              std::string &bad) {
        if (!s) return true;
        switch (s->t) {
        case S_EXPR:
        case S_RET:
            return node_calls_ok(s->expr, ast, line, bad);
        case S_DECL:
            for (const auto &d : s->decls)
                if (!node_calls_ok(d.init, ast, line, bad)) return false;
            return true;
        case S_IF:
        case S_FOR:
            return node_calls_ok(s->expr, ast, line, bad) &&
                   stmt_calls_ok(s->child, ast, line, bad) &&
                   stmt_calls_ok(s->child2, ast, line, bad) &&
                   stmt_calls_ok(s->child3, ast, line, bad) &&
                   node_calls_ok(s->update, ast, line, bad);
        case S_BLOCK:
            return stmt_calls_ok(s->child, ast, line, bad) &&
                   stmt_calls_ok(s->child2, ast, line, bad);
        default:
            return true;
        }
    }

    bool run() {
        while (lx.t != T_END) {
            global_or_function();
            if (!ast.err.empty()) return false;
        }
        if (!ast.main) {
            fail(0, "no main() defined");
            return false;
        }
        if (ast.err.empty()) {
            if (walk_writes(ast.main->body, "gl_Position"))
                ast.writes_gl_position = true;
            if (walk_writes(ast.main->body, "gl_FragColor"))
                ast.writes_gl_fragcolor = true;
            /* unknown function calls fail compilation, not silently */
            for (const FuncDecl *f : ast.funcs) {
                int line = 0;
                std::string bad;
                if (!stmt_calls_ok(f->body, ast, line, bad)) {
                    char buf[96];
                    snprintf(buf, sizeof(buf),
                             "line %d: unknown function '%s'", line, bad.c_str());
                    ast.err = buf;
                    ast.ok = false;
                    return false;
                }
            }
        }
        ast.ok = ast.err.empty();
        return ast.ok;
    }
};

bool shader_compile(gles2_context &, GLShader &s, std::string &err) {
    shader_free_ast(s);
    Ast *ast = new Ast();
    s.ast = ast;
    Parser p(s.src, *ast);
    bool ok = p.run();
    if (ok) {
        if (s.type == GL_VERTEX_SHADER && !ast->writes_gl_position) {
            ast->err = "vertex shader must assign gl_Position";
            ok = false;
        }
        if (ok && s.type == GL_FRAGMENT_SHADER && !ast->writes_gl_fragcolor) {
            ast->err = "fragment shader must assign gl_FragColor";
            ok = false;
        }
    }
    err = ast->err;
    return ok;
}
void shader_free_ast(GLShader &s) {
    if (s.ast) {
        delete (Ast *)s.ast;
        s.ast = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Link                                                                */
/* ------------------------------------------------------------------ */

bool program_link(gles2_context &, GLProgram &p, GLShader &vs, GLShader &fs,
                  std::string &err) {
    Ast *va = (Ast *)vs.ast;
    Ast *fa = (Ast *)fs.ast;
    LinkData *ld = new LinkData();
    p.link_data = ld;
    int attr_loc = 0;
    for (const auto &g : va->globals)
        if (g.kind == SK_ATTRIBUTE)
            ld->attribs.push_back({g.name, attr_loc++, (int)vec_size(g.type)});
    /* varyings packed in vertex-shader declaration order */
    int var_off = 0;
    for (const auto &g : va->globals) {
        if (g.kind != SK_VARYING) continue;
        ld->varying_offsets[g.name] = var_off;
        var_off += vec_size(g.type);
    }
    p.varying_count = var_off;
    for (const auto &g : fa->globals) {
        if (g.kind != SK_VARYING) continue;
        if (!ld->varying_offsets.count(g.name)) {
            err = "link failed: varying '" + g.name +
                  "' is not written by the vertex shader";
            delete ld;
            p.link_data = NULL;
            return false;
        }
        int vs_size = vec_size(g.type);
        (void)vs_size;
    }
    std::set<std::string> unames;
    int loc = 0;
    for (const Ast *astp : {va, fa}) {
        for (const auto &g : astp->globals) {
            if (g.kind != SK_UNIFORM || unames.count(g.name)) continue;
            unames.insert(g.name);
            ld->uniforms.push_back({g.name, (int)g.type, loc});
            ld->sampler_units.push_back(0);
            loc++;
        }
    }
    ld->uniform_storage.assign((size_t)loc * 16, 0.0f);
    p.linked = true;
    return true;
}
void program_free_link(GLProgram &p) {
    if (p.link_data) {
        delete (LinkData *)p.link_data;
        p.link_data = NULL;
    }
}

/* ------------------------------------------------------------------ */
/* Interpreter                                                         */
/* ------------------------------------------------------------------ */

struct Env {
    std::map<std::string, Val> vars;
};

struct Interp {
    gles2_context &c;
    GLProgram &p;
    LinkData &ld;
    Ast &ast;
    std::vector<Env> envs;
    int depth = 0;
    bool discarded = false;
    bool returned = false;
    bool break_flag = false, cont_flag = false;
    Val retval;
    int err_line = 0;
    std::string err;
    bool is_vertex = false;
    Val gl_position, gl_fragcolor, gl_fragcoord;

    Interp(gles2_context &cx, GLProgram &pr, Ast &a)
        : c(cx), p(pr), ld(*(LinkData *)pr.link_data), ast(a) {}

    void fail(int line, const std::string &m) {
        err_line = line;
        if (err.empty()) {
            char buf[64];
            snprintf(buf, sizeof(buf), "line %d: ", line);
            err = std::string(buf) + m;
        }
    }

    const Symbol *find_global(const std::string &n) const {
        for (const auto &g : ast.globals)
            if (g.name == n) return &g;
        return NULL;
    }

    /* ---- textures ---- */
    GLTexture *bound_texture(const std::string &sampler_name) {
        int idx = -1;
        for (int i = 0; i < (int)ld.uniforms.size(); i++)
            if (ld.uniforms[i].name == sampler_name) { idx = i; break; }
        GLuint unit = idx >= 0 ? ld.sampler_units[idx] : 0;
        GLuint name = (unit < 32) ? c.tex_units[unit] : 0;
        if (!name) return NULL;
        auto it = c.textures.find(name);
        return it == c.textures.end() ? NULL : &it->second;
    }

    /* ---- evaluation ---- */
    bool eval(Node *n, Val &out) {
        if (!n || !err.empty()) return false;
        switch (n->t) {
        case N_NUM:
            out.t = n->is_int ? V_INT : V_FLOAT;
            out.x[0] = n->num;
            return true;
        case N_VAR:
        case N_SWIZZLE:
            return eval_var(n, out);
        case N_UNOP: {
            Val v;
            if (!eval(n->kids[0], v)) return false;
            if (n->op == '-') {
                out = v;
                if (vec_size(v.t) == 0) { fail(n->line, "cannot negate this type"); return false; }
                for (int i = 0; i < std::min(vec_size(v.t), 4); i++) out.x[i] = -v.x[i];
                return true;
            }
            if (n->op == '!') {
                bool b = v.t == V_BOOL ? v.b : (v.x[0] != 0);
                out.t = V_BOOL;
                out.b = !b;
                return true;
            }
            fail(n->line, "bad unary op");
            return false;
        }
        case N_BINOP:
            return eval_binop(n, out);
        case N_COND: {
            Val cv;
            if (!eval(n->kids[0], cv)) return false;
            bool b = cv.t == V_BOOL ? cv.b : (cv.x[0] != 0);
            return eval(n->kids[b ? 1 : 2], out);
        }
        case N_CALL:
            return eval_call(n, out);
        case N_ASSIGN:
            return eval_assign(n, out);
        }
        fail(n->line, "unsupported expression node");
        return false;
    }

    static bool swiz_index(char ch, int &i) {
        static const char *sets[] = {"xyzw", "rgba", "stpq"};
        for (int s = 0; s < 3; s++) {
            const char *f = strchr(sets[s], ch);
            if (f) { i = (int)(f - sets[s]); return true; }
        }
        return false;
    }

    bool apply_swiz(Node *n, const Val &in, Val &out) {
        const std::string &s = n->swiz;
        if (s.size() < 1 || s.size() > 4) { fail(n->line, "bad swizzle"); return false; }
        int idx[4];
        int set = -1;
        for (size_t i = 0; i < s.size(); i++) {
            int myset = strchr("xyzw", s[i]) ? 0 : strchr("rgba", s[i]) ? 1
                        : strchr("stpq", s[i]) ? 2 : -1;
            if (myset < 0) { fail(n->line, "bad swizzle char"); return false; }
            if (set >= 0 && myset != set) { fail(n->line, "swizzle mixes name sets"); return false; }
            set = myset;
            if (!swiz_index(s[i], idx[i])) return false;
            if (in.t == V_MAT4 ? idx[i] >= 16 : idx[i] >= vec_size(in.t)) {
                fail(n->line, "swizzle out of range for the value's type");
                return false;
            }
        }
        if (in.t == V_MAT4) {
            out.t = s.size() == 1 ? V_FLOAT : V_VEC4;
            for (size_t i = 0; i < s.size(); i++) out.x[i] = in.m[idx[i]];
            return true;
        }
        out.t = s.size() == 1 ? V_FLOAT : (VType)(V_VEC2 + (int)s.size() - 2);
        for (size_t i = 0; i < s.size(); i++) out.x[i] = in.x[idx[i]];
        return true;
    }

    bool eval_var(Node *n, Val &out) {
        for (auto it = envs.rbegin(); it != envs.rend(); ++it) {
            auto f = it->vars.find(n->name);
            if (f != it->vars.end()) {
                out = f->second;
                if (n->t == N_SWIZZLE) {
                    Val tmp = out;
                    return apply_swiz(n, tmp, out);
                }
                return true;
            }
        }
        if (n->name == "gl_FragCoord") {
            out = gl_fragcoord;
            if (n->t == N_SWIZZLE) { Val tmp = out; return apply_swiz(n, tmp, out); }
            return true;
        }
        const Symbol *g = find_global(n->name);
        if (g) {
            switch (g->kind) {
            case SK_CONST: {
                out.t = g->type;
                for (int i = 0; i < vec_size(g->type) && i < 4; i++)
                    out.x[i] = g->const_val[i];
                break;
            }
            case SK_UNIFORM: {
                int idx = -1;
                for (int i = 0; i < (int)ld.uniforms.size(); i++)
                    if (ld.uniforms[i].name == g->name) { idx = i; break; }
                if (idx < 0) { fail(n->line, "uniform not registered"); return false; }
                const float *base = &ld.uniform_storage[(size_t)idx * 16];
                if (g->type == V_MAT4) {
                    out.t = V_MAT4;
                    memcpy(out.m, base, 16 * sizeof(float));
                } else {
                    out.t = g->type;
                    for (int i = 0; i < vec_size(g->type); i++) out.x[i] = base[i];
                }
                break;
            }
            case SK_ATTRIBUTE: {
                auto f = envs[0].vars.find(n->name);
                if (f == envs[0].vars.end()) {
                    fail(n->line, "attribute not available");
                    return false;
                }
                out = f->second;
                break;
            }
            case SK_VARYING: {
                auto f = envs[0].vars.find(n->name);
                if (f == envs[0].vars.end()) {
                    fail(n->line, "varying not available in this stage");
                    return false;
                }
                out = f->second;
                break;
            }
            default:
                fail(n->line, "bad symbol kind");
                return false;
            }
            if (n->t == N_SWIZZLE) { Val tmp = out; return apply_swiz(n, tmp, out); }
            return true;
        }
        fail(n->line, "unknown identifier '" + n->name + "'");
        return false;
    }

    bool arith(char op, const Val &A, const Val &B, Val &out, int line) {
        int sa = vec_size(A.t), sb = vec_size(B.t);
        bool matA = A.t == V_MAT4, matB = B.t == V_MAT4;
        if (matA || matB) {
            if (op != '*') { fail(line, "mat4 only supports multiply"); return false; }
            if (matA && matB) {
                out.t = V_MAT4;
                for (int r = 0; r < 4; r++)
                    for (int cc = 0; cc < 4; cc++) {
                        float s = 0;
                        for (int k = 0; k < 4; k++) s += A.m[r * 4 + k] * B.m[k * 4 + cc];
                        out.m[r * 4 + cc] = s;
                    }
                return true;
            }
            if (matA && sb == 4) {
                out.t = V_VEC4;
                for (int r = 0; r < 4; r++) {
                    float s = 0;
                    for (int k = 0; k < 4; k++) s += A.m[r * 4 + k] * B.x[k];
                    out.x[r] = s;
                }
                return true;
            }
            if (sa == 4 && matB) {
                out.t = V_VEC4;
                for (int cc = 0; cc < 4; cc++) {
                    float s = 0;
                    for (int k = 0; k < 4; k++) s += A.x[k] * B.m[k * 4 + cc];
                    out.x[cc] = s;
                }
                return true;
            }
            if ((matA && sb == 16) || (sa == 16 && matB)) {
                out.t = V_MAT4;
                const float *am = matA ? A.m : B.m;
                const float *bm = matA ? B.m : A.m;
                for (int i = 0; i < 16; i++) out.m[i] = am[i] * bm[i];
                return true;
            }
            fail(line, "unsupported mat4 operand sizes");
            return false;
        }
        if (sa == 0 || sb == 0) { fail(line, "arithmetic on a non-numeric type"); return false; }
        int n = std::max(sa, sb);
        if (sa != 1 && sb != 1 && sa != sb) { fail(line, "operand size mismatch"); return false; }
        out.t = n == 1 ? V_FLOAT : (VType)(V_VEC2 + n - 2);
        for (int i = 0; i < n; i++) {
            float a = A.comp(std::min(i, sa - 1));
            float b = B.comp(std::min(i, sb - 1));
            float r = 0;
            switch (op) {
            case '+': r = a + b; break;
            case '-': r = a - b; break;
            case '*': r = a * b; break;
            case '/': r = b == 0 ? 0.f : a / b; break;
            case '%': r = b == 0 ? 0.f : fmodf(a, b); break;
            default: fail(line, "bad arithmetic op"); return false;
            }
            out.x[i] = r;
        }
        return true;
    }

    bool eval_binop(Node *n, Val &out) {
        Val a, b;
        if (!eval(n->kids[0], a)) return false;
        if (!eval(n->kids[1], b)) return false;
        char op = n->op;
        if (op == 'E' || op == 'N' || op == '<' || op == '>' || op == 'L' || op == 'G') {
            float fa = a.comp(0), fb = b.comp(0);
            bool r = op == 'E' ? fa == fb : op == 'N' ? fa != fb
                     : op == '<' ? fa < fb : op == '>' ? fa > fb
                     : op == 'L' ? fa <= fb : fa >= fb;
            out.t = V_BOOL;
            out.b = r;
            return true;
        }
        if (op == '&' || op == '|') {
            bool ba = a.t == V_BOOL ? a.b : a.x[0] != 0;
            bool bb = b.t == V_BOOL ? b.b : b.x[0] != 0;
            out.t = V_BOOL;
            out.b = op == '&' ? (ba && bb) : (ba || bb);
            return true;
        }
        return arith(op, a, b, out, n->line);
    }

    bool construct(VType t, const std::vector<Val> &args, Val &out, int line) {
        if (t == V_MAT4) {
            out.t = V_MAT4;
            memset(out.m, 0, sizeof(out.m));
            if (args.size() == 1 && vec_size(args[0].t) == 1) {
                for (int i = 0; i < 4; i++) out.m[i * 4 + i] = args[0].x[0];
                return true;
            }
            std::vector<float> flat;
            for (const auto &a : args) {
                if (a.t == V_MAT4) {
                    for (int i = 0; i < 16; i++) flat.push_back(a.m[i]);
                } else {
                    for (int i = 0; i < vec_size(a.t); i++) flat.push_back(a.x[i]);
                }
            }
            if (flat.size() != 16) { fail(line, "mat4 constructor needs 16 components"); return false; }
            for (int i = 0; i < 16; i++) out.m[i] = flat[i];
            return true;
        }
        if (t == V_SAMPLER || t == V_VOID) { fail(line, "cannot construct this type"); return false; }
        int want = vec_size(t);
        std::vector<float> flat;
        for (const auto &a : args) {
            if (a.t == V_MAT4) { fail(line, "bad constructor argument"); return false; }
            for (int i = 0; i < vec_size(a.t); i++) flat.push_back(a.x[i]);
        }
        if (flat.size() < (size_t)want) { fail(line, "constructor has too few components"); return false; }
        if (flat.size() > (size_t)want && flat.size() != 1) {
            fail(line, "constructor has too many components");
            return false;
        }
        out.t = t;
        for (int i = 0; i < want; i++) out.x[i] = flat.size() == 1 ? flat[0] : flat[i];
        return true;
    }

    bool eval_call(Node *n, Val &out) {
        const std::string &f = n->name;
        VType ctor = type_of(f);
        if (ctor != V_VOID) {
            std::vector<Val> args;
            for (Node *k : n->kids) {
                Val v;
                if (!eval(k, v)) return false;
                args.push_back(v);
            }
            return construct(ctor, args, out, n->line);
        }
        FuncDecl *fd = NULL;
        for (FuncDecl *g : ast.funcs)
            if (g->name == f) { fd = g; break; }
        if (fd) {
            if (++depth > 32) {
                fail(n->line, "function call depth exceeded (recursion?)");
                depth--;
                return false;
            }
            std::vector<Val> args;
            for (Node *k : n->kids) {
                Val v;
                if (!eval(k, v)) { depth--; return false; }
                args.push_back(v);
            }
            if (args.size() != fd->params.size()) {
                fail(n->line, "argument count mismatch calling " + f);
                depth--;
                return false;
            }
            Env local;
            for (size_t i = 0; i < fd->params.size(); i++)
                local.vars[fd->params[i].second] = args[i];
            envs.push_back(local);
            bool ok = exec_stmt(fd->body);
            Val rv = retval;
            bool was_returned = returned;
            returned = false;
            envs.pop_back();
            depth--;
            if (!ok) return false;
            if (fd->ret == V_VOID) { out.t = V_VOID; return true; }
            if (!was_returned) {
                fail(n->line, "function '" + f + "' did not return a value");
                return false;
            }
            if (rv.t != fd->ret) {
                fail(n->line, "return type mismatch in " + f);
                return false;
            }
            out = rv;
            return true;
        }
        std::vector<Val> a;
        for (Node *k : n->kids) {
            Val v;
            if (!eval(k, v)) return false;
            a.push_back(v);
        }
        if (f == "texture2D") {
            if (a.size() != 2 || a[0].t != V_SAMPLER || vec_size(a[1].t) < 2) {
                fail(n->line, "texture2D(sampler2D, vec2)");
                return false;
            }
            if (n->kids[0]->t != N_VAR) {
                fail(n->line, "texture2D first argument must be a sampler uniform");
                return false;
            }
            GLTexture *tex = bound_texture(n->kids[0]->name);
            out.t = V_VEC4;
            out.x[0] = out.x[1] = out.x[2] = 0.f;
            out.x[3] = 1.f;
            if (!tex || !tex->complete()) return true; /* GL: (0,0,0,1) */
            float uu = a[1].x[0], vv = a[1].x[1];
            auto wrap1 = [&](float t, GLint mode) -> float {
                if (mode == GL_REPEAT) return t - floorf(t);
                if (mode == GL_CLAMP_TO_EDGE) return std::min(std::max(t, 0.f), 1.f);
                return std::min(std::max(t, 0.f), 1.f); /* unsupported mode: clamp */
            };
            uu = wrap1(uu, tex->wrap_s);
            vv = wrap1(vv, tex->wrap_t);
            float fx = uu * tex->w - 0.5f;
            float fy = vv * tex->h - 0.5f;
            int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
            auto fetch = [&](int x, int y) {
                x = std::min(std::max(x, 0), tex->w - 1);
                y = std::min(std::max(y, 0), tex->h - 1);
                const uint8_t *px = tex->rgba.data() + ((size_t)y * tex->w + x) * 4;
                Val r;
                r.t = V_VEC4;
                r.x[0] = px[0] / 255.f; r.x[1] = px[1] / 255.f;
                r.x[2] = px[2] / 255.f; r.x[3] = px[3] / 255.f;
                return r;
            };
            if (tex->mag_filter == GL_NEAREST) {
                out = fetch(x0, y0);
            } else {
                Val c00 = fetch(x0, y0), c10 = fetch(x0 + 1, y0);
                Val c01 = fetch(x0, y0 + 1), c11 = fetch(x0 + 1, y0 + 1);
                float tx = fx - x0, ty = fy - y0;
                for (int i = 0; i < 4; i++)
                    out.x[i] = (1 - tx) * ((1 - ty) * c00.x[i] + ty * c01.x[i]) +
                               tx * ((1 - ty) * c10.x[i] + ty * c11.x[i]);
            }
            return true;
        }
        if (f == "dot") {
            if (a.size() != 2 || vec_size(a[0].t) < 2 || vec_size(a[1].t) < 2) {
                fail(n->line, "dot needs two vectors");
                return false;
            }
            int sz = vec_size(a[0].t);
            float s = 0;
            for (int i = 0; i < sz; i++) s += a[0].x[i] * a[1].x[i];
            out = Val::f(s);
            return true;
        }
        if (f == "cross") {
            if (a.size() != 2 || vec_size(a[0].t) != 3) { fail(n->line, "cross needs vec3"); return false; }
            out.t = V_VEC3;
            out.x[0] = a[0].x[1] * a[1].x[2] - a[0].x[2] * a[1].x[1];
            out.x[1] = a[0].x[2] * a[1].x[0] - a[0].x[0] * a[1].x[2];
            out.x[2] = a[0].x[0] * a[1].x[1] - a[0].x[1] * a[1].x[0];
            return true;
        }
        if (f == "normalize") {
            if (a.size() != 1 || vec_size(a[0].t) < 2) { fail(n->line, "normalize needs a vector"); return false; }
            int sz = vec_size(a[0].t);
            float s = 0;
            for (int i = 0; i < sz; i++) s += a[0].x[i] * a[0].x[i];
            s = sqrtf(s);
            out = a[0];
            for (int i = 0; i < sz; i++) out.x[i] = s > 0 ? a[0].x[i] / s : 0.f;
            return true;
        }
        if (f == "length") {
            if (a.size() != 1) { fail(n->line, "length(v)"); return false; }
            int sz = vec_size(a[0].t);
            float s = 0;
            for (int i = 0; i < sz; i++) s += a[0].x[i] * a[0].x[i];
            out = Val::f(sqrtf(s));
            return true;
        }
        if (f == "mix") {
            if (a.size() != 3) { fail(n->line, "mix(a,b,t)"); return false; }
            int sz = vec_size(a[0].t);
            out.t = a[0].t;
            for (int i = 0; i < sz; i++) {
                float t = vec_size(a[2].t) >= sz ? a[2].x[i] : a[2].x[0];
                out.x[i] = a[0].x[i] * (1 - t) + a[1].x[i] * t;
            }
            return true;
        }
        if (f == "clamp") {
            if (a.size() != 3) { fail(n->line, "clamp(x,lo,hi)"); return false; }
            int sz = vec_size(a[0].t);
            out.t = a[0].t;
            for (int i = 0; i < sz; i++) {
                float lo = vec_size(a[1].t) >= sz ? a[1].x[i] : a[1].x[0];
                float hi = vec_size(a[2].t) >= sz ? a[2].x[i] : a[2].x[0];
                out.x[i] = std::min(std::max(a[0].x[i], lo), hi);
            }
            return true;
        }
        if (f == "min" || f == "max") {
            if (a.size() != 2) { fail(n->line, f + "(a,b)"); return false; }
            int sz = vec_size(a[0].t);
            out.t = a[0].t;
            for (int i = 0; i < sz; i++) {
                float b = vec_size(a[1].t) >= sz ? a[1].x[i] : a[1].x[0];
                out.x[i] = f == "min" ? std::min(a[0].x[i], b) : std::max(a[0].x[i], b);
            }
            return true;
        }
        if (f == "step") {
            if (a.size() != 2) { fail(n->line, "step(edge,x)"); return false; }
            int sz = vec_size(a[1].t);
            out.t = a[1].t;
            for (int i = 0; i < sz; i++) {
                float e = vec_size(a[0].t) >= sz ? a[0].x[i] : a[0].x[0];
                out.x[i] = a[1].x[i] < e ? 0.f : 1.f;
            }
            return true;
        }
        if (f == "smoothstep") {
            if (a.size() != 3) { fail(n->line, "smoothstep(e0,e1,x)"); return false; }
            int sz = vec_size(a[2].t);
            out.t = a[2].t;
            for (int i = 0; i < sz; i++) {
                float e0 = vec_size(a[0].t) >= sz ? a[0].x[i] : a[0].x[0];
                float e1 = vec_size(a[1].t) >= sz ? a[1].x[i] : a[1].x[0];
                float t = std::min(std::max((a[2].x[i] - e0) / (e1 - e0), 0.f), 1.f);
                out.x[i] = t * t * (3 - 2 * t);
            }
            return true;
        }
        if (f == "abs" || f == "floor" || f == "ceil" || f == "fract" || f == "sqrt") {
            if (a.size() != 1) { fail(n->line, f + "(x)"); return false; }
            out.t = a[0].t;
            for (int i = 0; i < vec_size(a[0].t); i++) {
                float v = a[0].x[i];
                out.x[i] = f == "abs" ? fabsf(v)
                           : f == "floor" ? floorf(v)
                           : f == "ceil" ? ceilf(v)
                           : f == "fract" ? v - floorf(v)
                           : (v < 0 ? 0.f : sqrtf(v));
            }
            return true;
        }
        if (f == "mod") {
            if (a.size() != 2) { fail(n->line, "mod(x,y)"); return false; }
            int sz = vec_size(a[0].t);
            out.t = a[0].t;
            for (int i = 0; i < sz; i++) {
                float y = vec_size(a[1].t) >= sz ? a[1].x[i] : a[1].x[0];
                out.x[i] = y == 0 ? 0.f : a[0].x[i] - y * floorf(a[0].x[i] / y);
            }
            return true;
        }
        if (f == "radians") {
            if (a.size() != 1) { fail(n->line, "radians(x)"); return false; }
            out.t = a[0].t;
            for (int i = 0; i < vec_size(a[0].t); i++)
                out.x[i] = a[0].x[i] * 3.14159265f / 180.f;
            return true;
        }
        fail(n->line, "unsupported function '" + f + "'");
        return false;
    }

    bool apply_swiz_write(Node *lhs, Val &dst, const Val &src) {
        int idx[4];
        for (size_t i = 0; i < lhs->swiz.size() && i < 4; i++) {
            if (!swiz_index(lhs->swiz[i], idx[i])) {
                fail(lhs->line, "bad swizzle in assignment");
                return false;
            }
            if (dst.t == V_MAT4 ? idx[i] >= 16 : idx[i] >= vec_size(dst.t)) {
                fail(lhs->line, "swizzle write out of range");
                return false;
            }
            if (dst.t == V_MAT4) dst.m[idx[i]] = src.x[0];
            else dst.x[idx[i]] = src.x[i];
        }
        return true;
    }

    bool write_var(Node *lhs, const Val &v) {
        if (lhs->t == N_SWIZZLE && lhs->name.empty()) {
            fail(lhs->line, "assignment target is too complex");
            return false;
        }
        for (auto it = envs.rbegin(); it != envs.rend(); ++it) {
            auto f = it->vars.find(lhs->name);
            if (f != it->vars.end()) {
                Val tmp = f->second;
                if (lhs->t == N_SWIZZLE) {
                    if (!apply_swiz_write(lhs, tmp, v)) return false;
                } else {
                    if (tmp.t != v.t) { fail(lhs->line, "assignment type mismatch"); return false; }
                    tmp = v;
                }
                f->second = tmp;
                return true;
            }
        }
        if (lhs->name == "gl_Position" && is_vertex) {
            if (vec_size(v.t) != 4) { fail(lhs->line, "gl_Position must be vec4"); return false; }
            if (lhs->t == N_SWIZZLE) {
                Val tmp = gl_position;
                if (!apply_swiz_write(lhs, tmp, v)) return false;
                gl_position = tmp;
            } else {
                gl_position = v;
            }
            return true;
        }
        if (lhs->name == "gl_FragColor" && !is_vertex) {
            if (vec_size(v.t) != 4) { fail(lhs->line, "gl_FragColor must be vec4"); return false; }
            gl_fragcolor = v;
            return true;
        }
        const Symbol *g = find_global(lhs->name);
        if (g && g->kind == SK_VARYING && is_vertex) {
            Val tmp;
            auto f = envs[0].vars.find(lhs->name);
            if (f != envs[0].vars.end()) tmp = f->second;
            tmp.t = g->type;
            if (lhs->t == N_SWIZZLE) {
                if (!apply_swiz_write(lhs, tmp, v)) return false;
            } else {
                tmp = v;
            }
            envs[0].vars[lhs->name] = tmp;
            return true;
        }
        fail(lhs->line,
             "cannot assign to '" + lhs->name +
                 "' (uniforms, attributes and const are read-only)");
        return false;
    }

    bool eval_assign(Node *n, Val &out) {
        Val v;
        if (!eval(n->kids[1], v)) return false;
        if (!write_var(n->kids[0], v)) return false;
        out = v;
        return true;
    }

    /* ---- statements ---- */
    bool exec_stmt(Stmt *s) {
        if (!s || !err.empty()) return err.empty();
        switch (s->t) {
        case S_EMPTY:
            return true;
        case S_BLOCK: {
            envs.push_back(Env());
            bool ok = exec_stmt(s->child);
            if (ok && !returned && !break_flag && !cont_flag)
                ok = exec_stmt(s->child2); /* stmt_chain continuation */
            envs.pop_back();
            return ok;
        }
        case S_DECL: {
            for (auto &d : s->decls) {
                Val v;
                v.t = s->decl_type;
                if (s->decl_type == V_MAT4) memset(v.m, 0, sizeof(v.m));
                if (d.init) {
                    Val iv;
                    if (!eval(d.init, iv)) return false;
                    if (s->decl_type == V_MAT4 && iv.t == V_MAT4) {
                        v = iv;
                    } else if (vec_size(s->decl_type) >= 1 && vec_size(iv.t) >= 1) {
                        int want = vec_size(s->decl_type);
                        for (int i = 0; i < want; i++)
                            v.x[i] = iv.comp(std::min(i, vec_size(iv.t) - 1));
                    } else {
                        fail(s->line, "declaration initializer type mismatch");
                        return false;
                    }
                }
                envs.back().vars[d.name] = v;
            }
            return true;
        }
        case S_EXPR: {
            Val v;
            return eval(s->expr, v);
        }
        case S_IF: {
            Val cv;
            if (!eval(s->expr, cv)) return false;
            bool b = cv.t == V_BOOL ? cv.b : (cv.x[0] != 0);
            if (b) return exec_stmt(s->child);
            if (s->child2) return exec_stmt(s->child2);
            return true;
        }
        case S_FOR: {
            envs.push_back(Env());
            bool ok = true;
            if (s->child) ok = exec_stmt(s->child);
            bool saved_break = break_flag, saved_cont = cont_flag;
            long guard = 100000;
            while (ok && err.empty() && !returned) {
                if (s->expr) {
                    Val cv;
                    if (!eval(s->expr, cv)) { ok = false; break; }
                    bool b = cv.t == V_BOOL ? cv.b : (cv.x[0] != 0);
                    if (!b) break;
                }
                if (guard-- <= 0) {
                    fail(s->line, "for-loop iteration cap exceeded (100000)");
                    ok = false;
                    break;
                }
                break_flag = cont_flag = false;
                ok = exec_stmt(s->child3);
                bool brk = break_flag, cnt = cont_flag;
                break_flag = saved_break;
                cont_flag = saved_cont;
                if (!ok) break;
                if (brk) break;
                if (returned || discarded) break;
                if (s->update) {
                    Val uv;
                    if (!eval(s->update, uv)) { ok = false; break; }
                }
                if (cnt) continue;
            }
            envs.pop_back();
            return ok;
        }
        case S_RET:
            if (s->expr) {
                Val v;
                if (!eval(s->expr, v)) return false;
                retval = v;
            }
            returned = true;
            return true;
        case S_DISCARD:
            discarded = true;
            return true;
        case S_BREAK:
            break_flag = true;
            return true;
        case S_CONT:
            cont_flag = true;
            return true;
        }
        return true;
    }
};

/* ------------------------------------------------------------------ */
/* Stage runners                                                       */
/* ------------------------------------------------------------------ */

static bool run_vertex(gles2_context &c, GLProgram &p, Ast &va,
                       const std::map<std::string, Val> &staged, VSOut &out,
                       std::string &err) {
    Interp ip(c, p, va);
    ip.is_vertex = true;
    ip.envs.push_back(Env());
    ip.envs[0].vars = staged;
    if (!ip.exec_stmt(va.main->body)) {
        err = ip.err.empty() ? "vertex stage failed" : ip.err;
        return false;
    }
    out.pos[0] = ip.gl_position.x[0];
    out.pos[1] = ip.gl_position.x[1];
    out.pos[2] = ip.gl_position.x[2];
    out.pos[3] = ip.gl_position.x[3];
    out.varyings.assign((size_t)p.varying_count, 0.f);
    for (const auto &g : va.globals) {
        if (g.kind != SK_VARYING) continue;
        auto it = ip.envs[0].vars.find(g.name);
        Val v = it != ip.envs[0].vars.end() ? it->second : Val();
        int off = p.link_data ? ((LinkData *)p.link_data)->varying_offsets[g.name] : 0;
        for (int i = 0; i < vec_size(g.type); i++)
            out.varyings[(size_t)off + i] = v.comp(i);
    }
    return true;
}

static bool run_fragment(gles2_context &c, GLProgram &p, Ast &fa,
                         const std::map<std::string, Val> &staged, float fx,
                         float fy, float fz, float *rgba, bool &disc,
                         std::string &err) {
    Interp ip(c, p, fa);
    ip.is_vertex = false;
    ip.envs.push_back(Env());
    ip.envs[0].vars = staged;
    ip.gl_fragcoord = Val::vec(V_VEC4, fx, fy, fz, 1.f);
    if (!ip.exec_stmt(fa.main->body)) {
        err = ip.err.empty() ? "fragment stage failed" : ip.err;
        return false;
    }
    disc = ip.discarded;
    rgba[0] = ip.gl_fragcolor.x[0];
    rgba[1] = ip.gl_fragcolor.x[1];
    rgba[2] = ip.gl_fragcolor.x[2];
    rgba[3] = ip.gl_fragcolor.x[3];
    return true;
}

bool vs_run(gles2_context &c, GLProgram &p, int vertex_index, VSOut &out,
            std::string &err) {
    auto sit = c.shaders.find(p.vs);
    if (sit == c.shaders.end()) { err = "vertex shader is gone"; return false; }
    Ast *va = (Ast *)sit->second.ast;
    if (!va || !va->main) { err = "vertex shader not compiled"; return false; }
    std::map<std::string, Val> staged;
    int loc = 0;
    for (const auto &g : va->globals) {
        if (g.kind != SK_ATTRIBUTE) continue;
        Val v;
        v.t = g.type;
        float f[4] = {0, 0, 0, 1};
        if (c.attribs[loc].enabled) {
            if (!attrib_fetch(c, loc, vertex_index, f, err)) return false;
        } /* else: GL default generic attribute (0,0,0,1) */
        for (int i = 0; i < vec_size(g.type); i++) v.x[i] = f[i];
        staged[g.name] = v;
        loc++;
    }
    return run_vertex(c, p, *va, staged, out, err);
}

bool fs_run(gles2_context &c, GLProgram &p, const float *varyings, float fx,
            float fy, float fz, float *rgba_out, bool *discarded,
            std::string &err) {
    auto sit = c.shaders.find(p.fs);
    if (sit == c.shaders.end()) { err = "fragment shader is gone"; return false; }
    Ast *fa = (Ast *)sit->second.ast;
    if (!fa || !fa->main) { err = "fragment shader not compiled"; return false; }
    std::map<std::string, Val> staged;
    for (const auto &g : fa->globals) {
        if (g.kind != SK_VARYING) continue;
        auto it = ((LinkData *)p.link_data)->varying_offsets.find(g.name);
        if (it == ((LinkData *)p.link_data)->varying_offsets.end()) continue;
        Val v;
        v.t = g.type;
        for (int i = 0; i < vec_size(g.type); i++)
            v.x[i] = varyings[(size_t)it->second + i];
        staged[g.name] = v;
    }
    return run_fragment(c, p, *fa, staged, fx, fy, fz, rgba_out, *discarded,
                        err);
}

} /* namespace gles2 */
