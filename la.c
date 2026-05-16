#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define MAX_IDENT 30
#define UINT_MAX_TJ 4294967295UL

const char *KEYWORDS[] = {
    "new", "int", "text", "size", "subs", "locate", "insert",
    "override", "read", "write", "from", "to", "input", "output",
    "asText", "asString", "prompt",
    NULL
};

int isKeyword(const char *word) {
    int i;
    for (i = 0; KEYWORDS[i] != NULL; i++)
        if (strcmp(word, KEYWORDS[i]) == 0) return 1;
    return 0;
}

typedef struct {
    char type[20];
    char *value;
    int line;
} Token;

void add_token(Token **list, int *count, int *capacity, const char *type, const char *value, int line) {
    if (*count >= *capacity) {
        *capacity *= 2;
        *list = (Token *)realloc(*list, (*capacity) * sizeof(Token));
        if (*list == NULL) {
            printf("Error: Memory reallocation failed for tokens.\n");
            exit(1);
        }
    }
    strcpy((*list)[*count].type, type);
    
    (*list)[*count].value = strdup(value); 
    (*list)[*count].line = line;
    (*count)++;
}

void free_tokens_on_error(Token *list, int count) {
    for (int i = 0; i < count; i++) {
        if (list[i].value) free(list[i].value);
    }
    free(list);
}

Token* tokenize(const char *filename, int *out_count) {
    FILE *fin = fopen(filename, "r");
    if (!fin) {
        printf("Error: Cannot open %s\n", filename);
        return NULL;
    }

    int capacity = 100;
    int count = 0;
    int current_line = 1;
    
    Token *token_list = (Token *)malloc(capacity * sizeof(Token));
    if (!token_list) {
        printf("Error: Memory allocation failed for tokens.\n");
        fclose(fin);
        return NULL;
    }

    int c;

    while ((c = fgetc(fin)) != EOF) {

        if (c == '\n') current_line++;

        /* 1) WHITESPACE */
        if (isspace(c)) continue;

        /* 2) COMMENT */
        if (c == '/') {
            int next = fgetc(fin);
            if (next == '*') {
                int prev = 0;
                while ((c = fgetc(fin)) != EOF) {
                    if (c == '\n') current_line++;
                    if (prev == '*' && c == '/') break;
                    prev = c;
                }
                if (c == EOF) {
                    printf("Lexical Error at line %d: Unterminated comment\n", current_line);
                    free_tokens_on_error(token_list, count);
                    fclose(fin);
                    return NULL;
                }
            } else {
                ungetc(next, fin);
                printf("Lexical Error at line %d: Unexpected character '/'\n", current_line);
                free_tokens_on_error(token_list, count);
                fclose(fin);
                return NULL;
            }
            continue;
        }

        /* 3) STRING CONSTANT */
        if (c == '"') {
            int len = 0, cap = 64, terminated = 0;
            char *buf = malloc(cap);
            if (!buf) { printf("Error: Memory allocation failed\n"); exit(1); }
            buf[len++] = '"'; 

            while ((c = fgetc(fin)) != EOF) {
                if (c == '\n') current_line++;
                if (c == '"') { terminated = 1; break; } 
                if (len + 2 >= cap) {
                    cap *= 2;
                    char *tmp = realloc(buf, cap);
                    if (!tmp) { printf("Error: Memory allocation failed\n"); free(buf); exit(1); }
                    buf = tmp;
                }
                buf[len++] = (char)c;
            }
            buf[len++] = '"'; 
            buf[len]   = '\0';

            if (!terminated) {
                printf("Lexical Error at line %d: Unterminated string constant\n", current_line);
                free(buf);
                free_tokens_on_error(token_list, count);
                fclose(fin);
                return NULL;
            } else {
                add_token(&token_list, &count, &capacity, "StringConst", buf, current_line);
            }
            free(buf);
            continue;
        }

        /* 4) INTEGER CONSTANT */
        if (isdigit(c)) {
            char buf[32];
            int len = 0;
            buf[len++] = (char)c;

            while ((c = fgetc(fin)) != EOF && isdigit(c)) {
                if (len < 31) buf[len++] = (char)c;
            }
            buf[len] = '\0';
            if (c != EOF) ungetc(c, fin); 

            unsigned long long val = strtoull(buf, NULL, 10);
            if (val > UINT_MAX_TJ) {
                printf("Lexical Error at line %d: Integer out of range (%s)\n", current_line, buf);
                free_tokens_on_error(token_list, count);
                fclose(fin);
                return NULL;
            } else {
                add_token(&token_list, &count, &capacity, "IntConst", buf, current_line);
            }
            continue;
        }

        /* 5) IDENTIFIER or KEYWORD */
        if (isalpha(c)) {
            char buf[256]; 
            int len = 0, overflow = 0;
            buf[len++] = (char)c;

            while ((c = fgetc(fin)) != EOF && (isalnum(c) || c == '_')) {
                if (len < 255) buf[len++] = (char)c;
                if (len > MAX_IDENT) overflow = 1; 
            }
            buf[len] = '\0';
            if (c != EOF) ungetc(c, fin); 

            if (overflow) {
                printf("Lexical Error at line %d: Identifier too long (%s)\n", current_line, buf);
                free_tokens_on_error(token_list, count);
                fclose(fin);
                return NULL;
            } else if (isKeyword(buf)) {
                add_token(&token_list, &count, &capacity, "Keyword", buf, current_line);
            } else {
                add_token(&token_list, &count, &capacity, "Identifier", buf, current_line);
            }
            continue;
        }

        /* 6) OPERATORS AND SPECIAL CHARACTERS */
        if (c == ':') {
            int next = fgetc(fin);
            if (next == '=') {
                add_token(&token_list, &count, &capacity, "Operator", ":=", current_line);
            } else {
                ungetc(next, fin);
                printf("Lexical Error at line %d: Unexpected character ':'\n", current_line);
                free_tokens_on_error(token_list, count);
                fclose(fin);
                return NULL;
            }
            continue;
        }

        if (c == '+') { add_token(&token_list, &count, &capacity, "Operator", "+", current_line); continue; }
        if (c == '-') { add_token(&token_list, &count, &capacity, "Operator", "-", current_line); continue; }
        if (c == ';') { add_token(&token_list, &count, &capacity, "EndOfLine", ";", current_line); continue; }
        if (c == ',') { add_token(&token_list, &count, &capacity, "Comma", ",", current_line); continue; }
        if (c == '(') { add_token(&token_list, &count, &capacity, "OpenParenthesis", "(", current_line); continue; }
        if (c == ')') { add_token(&token_list, &count, &capacity, "CloseParenthesis", ")", current_line); continue; }

        /* 7) UNKNOWN CHARACTER */
        printf("Lexical Error at line %d: Unexpected character '%c'\n", current_line, c);
        free_tokens_on_error(token_list, count);
        fclose(fin);
        return NULL;
    }

    fclose(fin);
    
    *out_count = count;
    return token_list;  
}