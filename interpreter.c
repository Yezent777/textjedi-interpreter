/*
 * TextJedi Interpreter
 * 
 * Usage: TextJedi <filename>
 * Loads and executes the code in <filename>.tj
 *
 * Position convention for string functions (subs, locate, insert, override):
 *   All positions are 1-indexed (first character = position 1).
 *   locate() returns 0 when the substring is not found.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

/* ─────────────────────────── Symbol table ─────────────────────────── */

#define MAX_VARS 1000

typedef struct {
    char  name[31];
    int   is_int;   /* 1 = int variable, 0 = text variable */
    long long ival;
    char *sval;     /* heap-allocated; always non-NULL for text vars */
} Variable;

typedef struct {
    char type[20];
    char *value;
    int line;
} Token;

Token* tokenize(const char *filename, int *out_count); // Signature only; defined in la.c

static Variable vars[MAX_VARS];
static int      var_count = 0;

/* ─────────────────────────── Run-time value ────────────────────────── */

typedef struct {
    int   is_int;
    long long ival;
    char *sval;     /* heap-allocated copy; NULL for int values */
} Value;

/* ──────────────────────────── Token cursor ─────────────────────────── */

static Token *g_tokens;
static int    g_count;
static int    g_pos;

/* ═══════════════════════════ Helper utilities ══════════════════════════ */

static Token *current_tok(void); // Signature only; defined later

static void runtime_error(const char *msg)
{
    Token *t = current_tok();
    if (t) {
        printf("Runtime Error (Line %d): %s\n", t->line, msg);
    } else {
        if (g_pos > 0) {
            printf("Runtime Error (After Line %d): %s\n", g_tokens[g_pos - 1].line, msg);
        } else {
            printf("Runtime Error: %s\n", msg);
        }
    }
    exit(1);
}

/* ── Value constructors / destructor ── */

static Value make_int_val(long long v)
{
    Value r;
    r.is_int = 1;
    r.ival   = v;
    r.sval   = NULL;
    return r;
}

static Value make_str_val(const char *s)
{
    Value r;
    r.is_int = 0;
    r.ival   = 0;
    r.sval   = strdup(s);
    if (!r.sval) { printf("Error: strdup failed\n"); exit(1); }
    return r;
}

static void free_value(Value *v)
{
    if (!v->is_int && v->sval) { free(v->sval); v->sval = NULL; }
}

/* Strip the surrounding double-quotes from a StringConst token value.
   Returns a newly allocated string that must be freed by the caller. */
static char *strip_quotes(const char *tok_val)
{
    int len = (int)strlen(tok_val);
    /* tok_val is stored as "...content..." by la.c */
    if (len >= 2 && tok_val[0] == '"' && tok_val[len-1] == '"') {
        char *s = malloc(len - 1);
        if (!s) { printf("Error: malloc failed\n"); exit(1); }
        strncpy(s, tok_val + 1, len - 2);
        s[len - 2] = '\0';
        return s;
    }
    return strdup(tok_val); /* malformed – return as-is */
}

/* ── Symbol table ── */

static Variable *find_var(const char *name)
{
    int i;
    for (i = 0; i < var_count; i++)
        if (strcmp(vars[i].name, name) == 0) return &vars[i];
    return NULL;
}

static Variable *declare_var(const char *name, int is_int)
{
    char msg[128];
    if (find_var(name)) {
        snprintf(msg, sizeof(msg), "Variable '%s' is already declared", name);
        runtime_error(msg);
    }
    if (var_count >= MAX_VARS) runtime_error("Too many variables");

    Variable *v = &vars[var_count++];
    strncpy(v->name, name, 30); v->name[30] = '\0';
    v->is_int = is_int;
    v->ival   = 0;
    v->sval   = is_int ? NULL : strdup("");
    if (!is_int && !v->sval) { printf("Error: strdup failed\n"); exit(1); }
    return v;
}

/* ── Token cursor helpers ── */

static Token *current_tok(void)
{
    return (g_pos < g_count) ? &g_tokens[g_pos] : NULL;
}

static Token *peek_tok(int offset)
{
    int idx = g_pos + offset;
    return (idx < g_count) ? &g_tokens[idx] : NULL;
}

static Token *advance(void)
{
    return (g_pos < g_count) ? &g_tokens[g_pos++] : NULL;
}

/* Consume and return the current token, asserting its type. */
static Token *expect_type(const char *type)
{
    Token *t = current_tok();
    char   msg[256];
    if (!t) {
        snprintf(msg, sizeof(msg), "Unexpected end of input (expected type '%s')", type);
        runtime_error(msg);
    }
    if (strcmp(t->type, type) != 0) {
        snprintf(msg, sizeof(msg),
                 "Expected token type '%s', got '%s' (value='%s')",
                 type, t->type, t->value);
        runtime_error(msg);
    }
    return advance();
}

/* Consume and return the current token, asserting both type and value. */
static Token *expect(const char *type, const char *value)
{
    Token *t = current_tok();
    char   msg[256];
    if (!t) {
        snprintf(msg, sizeof(msg),
                 "Unexpected end of input (expected '%s')", value);
        runtime_error(msg);
    }
    if (strcmp(t->type, type) != 0 || strcmp(t->value, value) != 0) {
        snprintf(msg, sizeof(msg),
                 "Expected '%s', got '%s' (type='%s')",
                 value, t->value, t->type);
        runtime_error(msg);
    }
    return advance();
}

/* ══════════════════════════ Expression parser ═══════════════════════════
 *
 * RHS of an assignment can be:
 *   1. A single value  (identifier, IntConst, StringConst)
 *   2. value op value  (+ or -)
 *   3. A function call
 */

static int is_func_keyword(const char *name)
{
    return strcmp(name,"size")     == 0 ||
           strcmp(name,"subs")     == 0 ||
           strcmp(name,"locate")   == 0 ||
           strcmp(name,"insert")   == 0 ||
           strcmp(name,"override") == 0 ||
           strcmp(name,"asString") == 0 ||
           strcmp(name,"asText")   == 0;
}

/* Evaluate a single token (identifier or literal) to a Value. */
static Value eval_atom(Token *t)
{
    char msg[128];
    if (strcmp(t->type, "IntConst") == 0) {
        return make_int_val((long long)strtoull(t->value, NULL, 10));
    }
    if (strcmp(t->type, "StringConst") == 0) {
        char *s = strip_quotes(t->value);
        Value v = make_str_val(s);
        free(s);
        return v;
    }
    if (strcmp(t->type, "Identifier") == 0) {
        Variable *var = find_var(t->value);
        if (!var) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", t->value);
            runtime_error(msg);
        }
        return var->is_int ? make_int_val(var->ival)
                           : make_str_val(var->sval);
    }
    snprintf(msg, sizeof(msg),
             "Expected a value, got '%s' ('%s')", t->type, t->value);
    runtime_error(msg);
    return make_int_val(0); /* unreachable */
}

/* Returns true if the token can start a value atom. */
static int is_atom_tok(Token *t)
{
    if (!t) return 0;
    return strcmp(t->type, "IntConst")    == 0 ||
           strcmp(t->type, "StringConst") == 0 ||
           strcmp(t->type, "Identifier")  == 0;
}

/* ─── Built-in function calls ─────────────────────────────────────────
 *
 * Caller has already confirmed the keyword is a function name.
 * Current token IS the function keyword (not yet consumed).
 *
 * All string positions are 1-indexed.
 * locate() returns 0 when not found.
 */
static Value parse_func_call(void)
{
    Token *fname = advance(); /* consume function keyword */
    char   msg[256];

    expect("OpenParenthesis", "(");

    /* ── size(myText) → int ── */
    if (strcmp(fname->value, "size") == 0) {
        Token *a = expect_type("Identifier");
        Variable *v = find_var(a->value);
        if (!v) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a->value);
            runtime_error(msg);
        }
        if (v->is_int) runtime_error("size(): argument must be a text variable");
        long long sz = (long long)strlen(v->sval);
        expect("CloseParenthesis", ")");
        return make_int_val(sz);
    }

    /* ── subs(myText, begin, end) → text  [1-indexed, inclusive] ── */
    if (strcmp(fname->value, "subs") == 0) {
        Token *a1 = expect_type("Identifier");
        Variable *var = find_var(a1->value);
        if (!var) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a1->value);
            runtime_error(msg);
        }
        if (var->is_int) runtime_error("subs(): first argument must be a text variable");
        expect("Comma", ",");

        Token *t2 = current_tok();
        if (!is_atom_tok(t2)) runtime_error("subs(): begin must be an integer value");
        Value bv = eval_atom(advance());
        if (!bv.is_int) { free_value(&bv); runtime_error("subs(): begin must be an integer"); }

        expect("Comma", ",");

        Token *t3 = current_tok();
        if (!is_atom_tok(t3)) runtime_error("subs(): end must be an integer value");
        Value ev = eval_atom(advance());
        if (!ev.is_int) { free_value(&ev); runtime_error("subs(): end must be an integer"); }

        expect("CloseParenthesis", ")");

        int slen  = (int)strlen(var->sval);
        int begin = (int)bv.ival; /* 1-indexed */
        int end   = (int)ev.ival; /* 1-indexed, inclusive */

        if (begin < 1 || end < 1 || begin > slen || end > slen) {
            snprintf(msg, sizeof(msg),
                     "subs(): index out of range (begin=%d, end=%d, length=%d)",
                     begin, end, slen);
            runtime_error(msg);
        }
        if (begin > end) runtime_error("subs(): begin cannot be greater than end");

        int sub_len = end - begin + 1;
        char *result = malloc(sub_len + 1);
        if (!result) { printf("Error: malloc failed\n"); exit(1); }
        strncpy(result, var->sval + begin - 1, sub_len);
        result[sub_len] = '\0';
        Value ret = make_str_val(result);
        free(result);
        return ret;
    }

    /* ── locate(bigText, smallText, start) → int  [1-indexed] ── */
    if (strcmp(fname->value, "locate") == 0) {
        Token *a1 = expect_type("Identifier");
        Variable *big = find_var(a1->value);
        if (!big) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a1->value);
            runtime_error(msg);
        }
        if (big->is_int) runtime_error("locate(): first argument must be a text variable");
        expect("Comma", ",");

        /* smallText: identifier or string constant */
        Token *t2 = current_tok();
        if (!is_atom_tok(t2)) runtime_error("locate(): second argument must be a text value");
        Value sv = eval_atom(advance());
        if (sv.is_int) { free_value(&sv); runtime_error("locate(): second argument must be text"); }
        expect("Comma", ",");

        Token *t3 = current_tok();
        if (!is_atom_tok(t3)) runtime_error("locate(): start must be an integer value");
        Value startv = eval_atom(advance());
        if (!startv.is_int) {
            free_value(&sv);
            free_value(&startv);
            runtime_error("locate(): start must be an integer");
        }
        expect("CloseParenthesis", ")");

        int slen  = (int)strlen(big->sval);
        int start = (int)startv.ival; /* 1-indexed */

        if (start < 1 || start > slen + 1) {
            free_value(&sv);
            snprintf(msg, sizeof(msg),
                     "locate(): start index out of range (%d, length=%d)", start, slen);
            runtime_error(msg);
        }

        char *found = strstr(big->sval + start - 1, sv.sval);
        long long pos = (found) ? (long long)(found - big->sval) + 1 : 0LL;
        free_value(&sv);
        return make_int_val(pos);
    }

    /* ── insert(myText, location, insertText) → text  [1-indexed] ── */
    if (strcmp(fname->value, "insert") == 0) {
        Token *a1 = expect_type("Identifier");
        Variable *var = find_var(a1->value);
        if (!var) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a1->value);
            runtime_error(msg);
        }
        if (var->is_int) runtime_error("insert(): first argument must be a text variable");
        expect("Comma", ",");

        Token *t2 = current_tok();
        if (!is_atom_tok(t2)) runtime_error("insert(): location must be an integer value");
        Value locv = eval_atom(advance());
        if (!locv.is_int) { free_value(&locv); runtime_error("insert(): location must be an integer"); }
        expect("Comma", ",");

        Token *t3 = current_tok();
        if (!is_atom_tok(t3)) runtime_error("insert(): insertText must be a text value");
        Value insv = eval_atom(advance());
        if (insv.is_int) {
            free_value(&insv);
            runtime_error("insert(): insertText must be text");
        }
        expect("CloseParenthesis", ")");

        int orig_len = (int)strlen(var->sval);
        int loc      = (int)locv.ival;  /* 1-indexed: 1=prepend, orig_len+1=append */
        int ins_len  = (int)strlen(insv.sval);

        if (loc < 1 || loc > orig_len + 1) {
            free_value(&insv);
            snprintf(msg, sizeof(msg),
                     "insert(): location out of range (%d, length=%d)", loc, orig_len);
            runtime_error(msg);
        }

        int before = loc - 1; /* 0-indexed split point */
        char *result = malloc(orig_len + ins_len + 1);
        if (!result) { printf("Error: malloc failed\n"); exit(1); }
        strncpy(result,               var->sval,           before);
        strcpy (result + before,      insv.sval);
        strcpy (result + before + ins_len, var->sval + before);

        Value ret = make_str_val(result);
        free(result);
        free_value(&insv);
        return ret;
    }

    /* ── override(myText, location, ovrText) → text  [1-indexed] ── */
    if (strcmp(fname->value, "override") == 0) {
        Token *a1 = expect_type("Identifier");
        Variable *var = find_var(a1->value);
        if (!var) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a1->value);
            runtime_error(msg);
        }
        if (var->is_int) runtime_error("override(): first argument must be a text variable");
        expect("Comma", ",");

        Token *t2 = current_tok();
        if (!is_atom_tok(t2)) runtime_error("override(): location must be an integer value");
        Value locv = eval_atom(advance());
        if (!locv.is_int) { free_value(&locv); runtime_error("override(): location must be an integer"); }
        expect("Comma", ",");

        Token *t3 = current_tok();
        if (!is_atom_tok(t3)) runtime_error("override(): ovrText must be a text value");
        Value ovrv = eval_atom(advance());
        if (ovrv.is_int) {
            free_value(&ovrv);
            runtime_error("override(): ovrText must be text");
        }
        expect("CloseParenthesis", ")");

        int orig_len = (int)strlen(var->sval);
        int loc      = (int)locv.ival;   /* 1-indexed */
        int ovr_len  = (int)strlen(ovrv.sval);

        if (loc < 1 || loc > orig_len) {
            free_value(&ovrv);
            snprintf(msg, sizeof(msg),
                     "override(): location out of range (%d, length=%d)", loc, orig_len);
            runtime_error(msg);
        }

        char *result = strdup(var->sval);
        if (!result) { printf("Error: strdup failed\n"); exit(1); }

        /* Write ovrText onto result starting at 0-indexed position (loc-1),
           stop at end of original string (no extension). */
        int i;
        for (i = 0; i < ovr_len && (loc - 1 + i) < orig_len; i++)
            result[loc - 1 + i] = ovrv.sval[i];

        Value ret = make_str_val(result);
        free(result);
        free_value(&ovrv);
        return ret;
    }

    /* ── asString(myInt) → text ── */
    if (strcmp(fname->value, "asString") == 0) {
        Token *a = expect_type("Identifier");
        Variable *var = find_var(a->value);
        if (!var) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a->value);
            runtime_error(msg);
        }
        if (!var->is_int) runtime_error("asString(): argument must be an int variable");
        char buf[32];
        snprintf(buf, sizeof(buf), "%lld", var->ival);
        expect("CloseParenthesis", ")");
        return make_str_val(buf);
    }

    /* ── asText(myString) → int ── */
    if (strcmp(fname->value, "asText") == 0) {
        Token *a = expect_type("Identifier");
        Variable *var = find_var(a->value);
        if (!var) {
            snprintf(msg, sizeof(msg), "Undefined variable '%s'", a->value);
            runtime_error(msg);
        }
        if (var->is_int) runtime_error("asText(): argument must be a text variable");

        char *endptr;
        long long val = strtoll(var->sval, &endptr, 10);
        if (*endptr != '\0') {
            snprintf(msg, sizeof(msg),
                     "asText(): cannot convert \"%s\" to integer", var->sval);
            runtime_error(msg);
        }
        if (val < 0) runtime_error("asText(): TextJedi integers cannot be negative");
        expect("CloseParenthesis", ")");
        return make_int_val(val);
    }

    snprintf(msg, sizeof(msg), "Unknown function '%s'", fname->value);
    runtime_error(msg);
    return make_int_val(0); /* unreachable */
}

/* ─── Top-level expression evaluator ─────────────────────────────────── */
static Value parse_expr(void)
{
    Token *t = current_tok();

    /* Function call? */
    if (t && strcmp(t->type, "Keyword") == 0 && is_func_keyword(t->value))
        return parse_func_call();

    /* Must be an atom (value or start of binary expr) */
    if (!is_atom_tok(t)) {
        char msg[128];
        snprintf(msg, sizeof(msg),
                 "Expected an expression, got '%s' ('%s')",
                 t ? t->type : "EOF", t ? t->value : "");
        runtime_error(msg);
    }
    Value left = eval_atom(advance());

    /* Peek at potential binary operator */
    Token *op = current_tok();
    if (op && strcmp(op->type, "Operator") == 0 &&
        (strcmp(op->value, "+") == 0 || strcmp(op->value, "-") == 0))
    {
        advance(); /* consume operator */

        Token *rt = current_tok();
        if (!is_atom_tok(rt)) {
            char msg[128];
            snprintf(msg, sizeof(msg),
                     "Expected right operand after '%s'", op->value);
            runtime_error(msg);
        }
        Value right = eval_atom(advance());

        /* Type compatibility */
        if (left.is_int != right.is_int) {
            free_value(&left); free_value(&right);
            runtime_error("Type mismatch in arithmetic expression (mixing int and text)");
        }

        if (left.is_int) {
            /* ── Integer arithmetic ── */
            long long result;
            if (strcmp(op->value, "+") == 0) {
                result = left.ival + right.ival;
                if (result > 4294967295UL) { // Maksimum unsigned int sınırı
                    runtime_error("Integer addition overflow");
                }
            } else {
                if (right.ival > left.ival) {
                    free_value(&left); free_value(&right);
                    runtime_error("Integer subtraction would produce a negative result "
                                  "(cannot subtract a larger value from a smaller one)");
                }
                result = left.ival - right.ival;
            }
            free_value(&left); free_value(&right);
            return make_int_val(result);

        } else {
            /* ── String arithmetic ── */
            if (strcmp(op->value, "+") == 0) {
                /* Concatenation */
                size_t total = strlen(left.sval) + strlen(right.sval) + 1;
                char *buf = malloc(total);
                if (!buf) { printf("Error: malloc failed\n"); exit(1); }
                strcpy(buf, left.sval);
                strcat(buf, right.sval);
                Value v = make_str_val(buf);
                free(buf); free_value(&left); free_value(&right);
                return v;
            } else {
                /* Subtraction: remove first occurrence of right from left */
                int llen = (int)strlen(left.sval);
                int rlen = (int)strlen(right.sval);

                if (rlen > llen) {
                    free_value(&left); free_value(&right);
                    runtime_error("String subtraction error: subtrahend is longer than minuend");
                }

                char *found = strstr(left.sval, right.sval);
                if (!found) {
                    /* Substring not found – return original unchanged */
                    free_value(&right);
                    return left;
                }

                int before = (int)(found - left.sval);
                char *buf = malloc(llen - rlen + 1);
                if (!buf) { printf("Error: malloc failed\n"); exit(1); }
                strncpy(buf, left.sval, before);
                strcpy (buf + before, left.sval + before + rlen);

                Value v = make_str_val(buf);
                free(buf); free_value(&left); free_value(&right);
                return v;
            }
        }
    }

    return left; /* single-value expression */
}

/* ═══════════════════════════ Statement parser ═══════════════════════════ */

static void parse_statement(void)
{
    Token *t = current_tok();
    char   msg[512];

    if (!t) return;

    /* ── Declaration: new int/text identifier; ── */
    if (strcmp(t->type, "Keyword") == 0 && strcmp(t->value, "new") == 0) {
        advance();
        Token *type_tok = current_tok();
        if (!type_tok || strcmp(type_tok->type, "Keyword") != 0 ||
            (strcmp(type_tok->value, "int") != 0 &&
             strcmp(type_tok->value, "text") != 0)) {
            runtime_error("Expected 'int' or 'text' after 'new'");
        }
        int is_int = (strcmp(type_tok->value, "int") == 0);
        advance();
        Token *name_tok = expect_type("Identifier");
        declare_var(name_tok->value, is_int);
        expect("EndOfLine", ";");
        return;
    }

    /* ── Assignment: identifier := expr; ── */
    if (strcmp(t->type, "Identifier") == 0) {
        Token *next = peek_tok(1);
        if (next && strcmp(next->type, "Operator") == 0 &&
            strcmp(next->value, ":=") == 0)
        {
            Token *name_tok = advance(); /* identifier */
            advance();                   /* := */

            Variable *var = find_var(name_tok->value);
            if (!var) {
                snprintf(msg, sizeof(msg),
                         "Undefined variable '%s'", name_tok->value);
                runtime_error(msg);
            }

            Value val = parse_expr();

            /* Type check */
            if (var->is_int && !val.is_int) {
                free_value(&val);
                snprintf(msg, sizeof(msg),
                         "Type mismatch: cannot assign text to int variable '%s'",
                         var->name);
                runtime_error(msg);
            }
            if (!var->is_int && val.is_int) {
                free_value(&val);
                snprintf(msg, sizeof(msg),
                         "Type mismatch: cannot assign int to text variable '%s'",
                         var->name);
                runtime_error(msg);
            }

            if (var->is_int) {
                var->ival = val.ival;
            } else {
                free(var->sval);
                var->sval = strdup(val.sval);
                if (!var->sval) { printf("Error: strdup failed\n"); exit(1); }
            }
            free_value(&val);
            expect("EndOfLine", ";");
            return;
        }
    }

    /* ── read identifier from identifier; ── */
    if (strcmp(t->type, "Keyword") == 0 && strcmp(t->value, "read") == 0) {
        advance();
        Token *var_tok  = expect_type("Identifier");
        expect("Keyword", "from");
        Token *file_tok = expect_type("Identifier");
        expect("EndOfLine", ";");

        Variable *var = find_var(var_tok->value);
        if (!var) {
            snprintf(msg, sizeof(msg),
                     "Undefined variable '%s'", var_tok->value);
            runtime_error(msg);
        }
        if (var->is_int) runtime_error("read: target variable must be of type text");

        char filename[320];
        snprintf(filename, sizeof(filename), "%s.txt", file_tok->value);

        FILE *f = fopen(filename, "r");
        if (!f) {
            snprintf(msg, sizeof(msg), "read: cannot open file '%s'", filename);
            runtime_error(msg);
        }

        /* Read entire file into a dynamically sized buffer */
        fseek(f, 0, SEEK_END);
        long fsize = ftell(f);
        fseek(f, 0, SEEK_SET);
        char *content = malloc(fsize + 1);
        if (!content) { printf("Error: malloc failed\n"); exit(1); }
        fread(content, 1, (size_t)fsize, f);
        content[fsize] = '\0';
        fclose(f);

        free(var->sval);
        var->sval = content;
        return;
    }

    /* ── write identifier to identifier; ── */
    if (strcmp(t->type, "Keyword") == 0 && strcmp(t->value, "write") == 0) {
        advance();
        Token *var_tok  = expect_type("Identifier");
        expect("Keyword", "to");
        Token *file_tok = expect_type("Identifier");
        expect("EndOfLine", ";");

        Variable *var = find_var(var_tok->value);
        if (!var) {
            snprintf(msg, sizeof(msg),
                     "Undefined variable '%s'", var_tok->value);
            runtime_error(msg);
        }
        if (var->is_int) runtime_error("write: source variable must be of type text");

        char filename[320];
        snprintf(filename, sizeof(filename), "%s.txt", file_tok->value);

        FILE *f = fopen(filename, "w");
        if (!f) {
            snprintf(msg, sizeof(msg),
                     "write: cannot open file '%s' for writing", filename);
            runtime_error(msg);
        }
        fputs(var->sval, f);
        fclose(f);
        return;
    }

    /* ── input identifier prompt promptText; ── */
    if (strcmp(t->type, "Keyword") == 0 && strcmp(t->value, "input") == 0) {
        advance();
        Token *var_tok = expect_type("Identifier");
        expect("Keyword", "prompt");

        /* prompt text: identifier or string constant */
        Token *pt = current_tok();
        char  *prompt_str = NULL;

        if (pt && strcmp(pt->type, "Identifier") == 0) {
            Variable *pvar = find_var(pt->value);
            if (!pvar) {
                snprintf(msg, sizeof(msg),
                         "Undefined variable '%s'", pt->value);
                runtime_error(msg);
            }
            if (pvar->is_int) runtime_error("input: prompt must be a text value");
            prompt_str = strdup(pvar->sval);
            advance();
        } else if (pt && strcmp(pt->type, "StringConst") == 0) {
            prompt_str = strip_quotes(pt->value);
            advance();
        } else {
            runtime_error("input: expected a text value after 'prompt'");
        }

        expect("EndOfLine", ";");

        Variable *var = find_var(var_tok->value);
        if (!var) {
            free(prompt_str);
            snprintf(msg, sizeof(msg),
                     "Undefined variable '%s'", var_tok->value);
            runtime_error(msg);
        }
        if (var->is_int) {
            free(prompt_str);
            runtime_error("input: target variable must be of type text");
        }

        printf("%s", prompt_str);
        fflush(stdout);
        free(prompt_str);

        char buf[101];
        if (fgets(buf, sizeof(buf), stdin)) {
            int len = (int)strlen(buf);
            if (len > 0 && buf[len-1] == '\n') buf[len-1] = '\0';
            free(var->sval);
            var->sval = strdup(buf);
            if (!var->sval) { printf("Error: strdup failed\n"); exit(1); }
        }
        return;
    }

    /* ── output value; ── */
    if (strcmp(t->type, "Keyword") == 0 && strcmp(t->value, "output") == 0) {
        advance();
        Token *val_tok = current_tok();

        if (!val_tok) runtime_error("output: expected a value");

        if (strcmp(val_tok->type, "Identifier") == 0) {
            advance();
            Variable *var = find_var(val_tok->value);
            if (!var) {
                snprintf(msg, sizeof(msg),
                         "Undefined variable '%s'", val_tok->value);
                runtime_error(msg);
            }
            if (var->is_int) printf("%lld\n", var->ival);
            else             printf("%s\n",   var->sval);
        } else if (strcmp(val_tok->type, "StringConst") == 0) {
            advance();
            char *s = strip_quotes(val_tok->value);
            printf("%s\n", s);
            free(s);
        } else if (strcmp(val_tok->type, "IntConst") == 0) {
            advance();
            printf("%s\n", val_tok->value);
        } else {
            snprintf(msg, sizeof(msg),
                     "output: expected a value, got '%s' ('%s')",
                     val_tok->type, val_tok->value);
            runtime_error(msg);
        }

        expect("EndOfLine", ";");
        return;
    }

    /* ── Unknown token ── */
    snprintf(msg, sizeof(msg),
             "Unexpected token '%s' (type='%s') at statement start",
             t->value, t->type);
    runtime_error(msg);
}

/* ════════════════════════════ Main interpreter ══════════════════════════ */

static void interpret(Token *tok_arr, int count)
{
    g_tokens = tok_arr;
    g_count  = count;
    g_pos    = 0;

    while (g_pos < g_count)
        parse_statement();
}

/* ═══════════════════════════════ main() ════════════════════════════════ */

int main(int argc, char *argv[])
{
    if (argc != 2) {
        printf("Usage: TextJedi <filename>\n");
        printf("       (runs <filename>.tj from the current directory)\n");
        return 1;
    }

    /* Build filename: append .tj if not already present */
    char filename[320];
    size_t arglen = strlen(argv[1]);
    if (arglen > 3 && strcmp(argv[1] + arglen - 3, ".tj") == 0)
        strncpy(filename, argv[1], sizeof(filename) - 1);
    else
        snprintf(filename, sizeof(filename), "%s.tj", argv[1]);
    filename[sizeof(filename) - 1] = '\0';

    int    count  = 0;
    Token *tokens = tokenize(filename, &count);
    if (!tokens) return 1; /* tokenizer already printed the error */

    interpret(tokens, count);

    /* Clean up symbol table */
    {
        int i;
        for (i = 0; i < var_count; i++)
            if (!vars[i].is_int && vars[i].sval) free(vars[i].sval);
    }
    for (int i = 0; i < count; i++) {
    if (tokens[i].value) free(tokens[i].value);
}
    free(tokens);
    return 0;
}