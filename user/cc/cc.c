/*
 * cc: a C compiler for Piux. It reads one C file and writes an i386 ELF32
 * executable that runs at 0x80000000 (ET_EXEC, one code and two data
 * segments). The source language is the subset described in docs/CC.md:
 * int, char, void, pointers, fixed arrays, functions, if/else, while, for,
 * break, continue, return, #include "file" and numeric #define.
 *
 * Usage: cc input.c [-o output]   (default output: a.out)
 *
 * The code is one pass: the parser emits machine code directly into code[],
 * with jumps and calls resolved by label fixups when the file is complete.
 * Expressions leave their value in EAX. An lvalue stays an address in EAX
 * until an operator needs the value (rvalue()).
 *
 * This file is written in the same subset it compiles, so cc can build itself.
 */

#include "piux.h"

#define TK_EOF 0
#define TK_NUM 1
#define TK_STR 2
#define TK_ID 3
#define OP_EQ 10
#define OP_NE 11
#define OP_LE 12
#define OP_GE 13
#define OP_AND 14
#define OP_OR 15
#define OP_SHL 16
#define OP_SHR 17
#define OP_INC 18
#define OP_DEC 19
#define OP_ADD_EQ 20
#define OP_SUB_EQ 21
#define OP_MUL_EQ 22
#define OP_DIV_EQ 23
#define OP_MOD_EQ 24
#define OP_AND_EQ 25
#define OP_OR_EQ 26
#define OP_XOR_EQ 27
#define OP_SHL_EQ 28
#define OP_SHR_EQ 29

#define TY_ARR 16
#define CODE_VADDR 0x80000000
#define STR_VADDR 0x81000000
#define GDATA_VADDR 0x82000000
#define BSS_VADDR 0x83000000
#define LOAD_OFFSET 256
#define PAGE 4096

/* Command line, longer than any line the Piux shell accepts. */
#define ARGS_SIZE 512

#define SRC_SIZE 262144
#define NAMES_SIZE 262144
#define STRS_SIZE 131072
#define CODE_SIZE 262144
#define OUT_SIZE 262144
#define MAX_LABEL 16384
#define MAX_FIX 32768
#define MAX_FN 1024
#define MAX_GV 2048
#define MAX_MC 512
#define MAX_LC 256
#define MAX_PARAM 16
#define MAX_INC 8
#define MAX_INCLUDED 64
#define MAX_LOOP 64
#define MAX_CASE 4096
#define GDATA_SIZE 262144
#define INIT_SIZE 262144

/* ---- source text and include stack ---- */
char src[SRC_SIZE];
int src_len;
int cur;
int src_end;
int line;
int cur_file;
int loaded_start;
int loaded_end;
int inc_cur[MAX_INC];
int inc_end[MAX_INC];
int inc_line[MAX_INC];
int inc_file[MAX_INC];
int inc_depth;
int included[MAX_INCLUDED];
int included_count;
char incname[256];
char mname[256];
char tmp[256];

/* ---- names (identifiers, file names, macro names) ---- */
char names[NAMES_SIZE];
int names_len;

/* ---- string literals ---- */
char strs[STRS_SIZE];
int strs_len;

/* ---- output code and labels ---- */
char code[CODE_SIZE];
int code_len;
int lbl_addr[MAX_LABEL];
int lbl_count;
int fx_pos[MAX_FIX];
int fx_lbl[MAX_FIX];
int fx_count;

/* ---- functions, globals, macros ---- */
int fn_name[MAX_FN];
int fn_label[MAX_FN];
int fn_nparams[MAX_FN];
int fn_ret[MAX_FN];
int fn_state[MAX_FN];
int fn_variadic[MAX_FN];
int cur_nparams;
int fn_count;
int gv_name[MAX_GV];
int gv_type[MAX_GV];
int gv_addr[MAX_GV];
int gv_count;
int gdata_len;
int gbss_len;
char gdata[GDATA_SIZE];
char ibuf[INIT_SIZE];
int gv_bytes[MAX_GV];
int lc_bytes[MAX_LC];
int case_val[MAX_CASE];
int case_lbl[MAX_CASE];
int case_count;
int cur_default;
int switch_depth;
int mc_name[MAX_MC];
int mc_val[MAX_MC];
int mc_count;

/* ---- locals of the function being compiled ---- */
int lc_name[MAX_LC];
int lc_type[MAX_LC];
int lc_off[MAX_LC];
int lc_count;
int frame_used;
int pr_name[MAX_PARAM];
int pr_type[MAX_PARAM];
int loop_brk[MAX_LOOP];
int loop_cont[MAX_LOOP];
int loop_depth;

/* ---- parser state ---- */
int tk;
int tk_val;
int ex_t;
int ex_lv;
char in_path[256];
char out_path[256];

/* Forward declarations: the parser functions call each other. */
void parse_statement();
void parse_assign();
void parse_bin_entry_assign();
void parse_expr();
int const_value();
void put_value(char *buf, int pos, int v, int size);
void gen_prefix_incdec(int op);
void gen_postfix_incdec(int op);
void parse_switch();
void parse_case();

/* ================= diagnostics ================= */

void err(char *msg) {
    put_str(2, &names[cur_file]);
    put_str(2, ":");
    put_int(2, line);
    put_str(2, ": error: ");
    put_str(2, msg);
    put_str(2, "\n");
    sys_exit(1);
}

/* ================= names and macros ================= */

int add_name(char *w) {
    int start = names_len;
    int i = 0;
    while (w[i]) {
        if (names_len >= NAMES_SIZE - 2) {
            err("too many names");
        }
        names[names_len] = w[i];
        names_len = names_len + 1;
        i = i + 1;
    }
    names[names_len] = 0;
    names_len = names_len + 1;
    return start;
}

int find_macro(char *w) {
    int i;
    for (i = 0; i < mc_count; i = i + 1) {
        if (str_eq(&names[mc_name[i]], w)) {
            return i;
        }
    }
    return -1;
}

/* ================= lexer ================= */

int is_digit(int c) {
    return c >= '0' && c <= '9';
}

int is_alpha(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

int is_alnum(int c) {
    return is_alpha(c) || is_digit(c);
}

int hex_value(int c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int escape_value(int c) {
    if (c == 'n') {
        return 10;
    }
    if (c == 't') {
        return 9;
    }
    if (c == 'r') {
        return 13;
    }
    if (c == '0') {
        return 0;
    }
    if (c == '\\' || c == '\'' || c == '"') {
        return c;
    }
    err("unknown escape sequence");
    return 0;
}

void skip_blanks() {
    while (cur < src_end && (src[cur] == ' ' || src[cur] == '\t')) {
        cur = cur + 1;
    }
}

void skip_line() {
    while (cur < src_end && src[cur] != '\n') {
        cur = cur + 1;
    }
}

/* Reads a decimal or 0x hexadecimal number at cur. */
int read_number() {
    int v = 0;
    int h;
    if (src[cur] == '0' && (src[cur + 1] == 'x' || src[cur + 1] == 'X')) {
        cur = cur + 2;
        h = hex_value(src[cur]);
        if (h < 0) {
            err("bad hexadecimal number");
        }
        while (hex_value(src[cur]) >= 0) {
            v = v * 16 + hex_value(src[cur]);
            cur = cur + 1;
        }
        return v;
    }
    while (is_digit(src[cur])) {
        v = v * 10 + (src[cur] - '0');
        cur = cur + 1;
    }
    return v;
}

/* Loads path into src[] (appended). Returns the start offset or -1. */
int load_source(char *path) {
    int fd;
    int n;
    int start;
    fd = sys_open(path, PX_READ);
    if (fd < 0) {
        return -1;
    }
    start = src_len;
    for (;;) {
        if (src_len + 4096 > SRC_SIZE) {
            err("source file too large");
        }
        n = sys_read(fd, &src[src_len], 4096);
        if (n <= 0) {
            break;
        }
        src_len = src_len + n;
    }
    sys_close(fd);
    loaded_start = start;
    loaded_end = src_len;
    return start;
}

/* Loads an include file. A "file" include is looked up as given first;
   a <file> include, and any file not found there, comes from /usr/include. */
int load_include(char *name, int system) {
    char full[300];
    int start;
    if (!system) {
        start = load_source(name);
        if (start >= 0) {
            return start;
        }
    }
    str_copy(full, "/usr/include/");
    str_copy(full + str_len(full), name);
    return load_source(full);
}

int already_included(char *name) {
    int i;
    for (i = 0; i < included_count; i = i + 1) {
        if (str_eq(&names[included[i]], name)) {
            return 1;
        }
    }
    return 0;
}

void push_include(char *name, int system) {
    int start;
    if (already_included(name)) {
        return;
    }
    if (inc_depth >= MAX_INC) {
        err("#include nested too deeply");
    }
    start = load_include(name, system);
    if (start < 0) {
        err("cannot open include file");
    }
    if (included_count >= MAX_INCLUDED) {
        err("too many include files");
    }
    included[included_count] = add_name(name);
    included_count = included_count + 1;
    inc_cur[inc_depth] = cur;
    inc_end[inc_depth] = src_end;
    inc_line[inc_depth] = line;
    inc_file[inc_depth] = cur_file;
    inc_depth = inc_depth + 1;
    cur = start;
    src_end = loaded_end;
    line = 1;
    cur_file = add_name(name);
}

/* Handles a '#' line; cur is on the '#'. */
void directive() {
    int n;
    int v;
    int neg;
    int start;
    int system = 0;
    int close = 0;
    cur = cur + 1;
    skip_blanks();
    start = cur;
    while (is_alpha(src[cur])) {
        cur = cur + 1;
    }
    n = cur - start;
    if (n >= 255) {
        err("unknown directive");
    }
    mem_copy(tmp, &src[start], n);
    tmp[n] = 0;
    if (str_eq(tmp, "include")) {
        skip_blanks();
        if (src[cur] == '"') {
            system = 0;
            close = '"';
        } else if (src[cur] == '<') {
            system = 1;
            close = '>';
        } else {
            err("expected \"file\" or <file> after #include");
        }
        cur = cur + 1;
        n = 0;
        while (cur < src_end && src[cur] != close && src[cur] != '\n') {
            if (n >= 255) {
                err("include name too long");
            }
            incname[n] = src[cur];
            n = n + 1;
            cur = cur + 1;
        }
        if (src[cur] != close) {
            err("unterminated include name");
        }
        incname[n] = 0;
        cur = cur + 1;
        skip_line();
        push_include(incname, system);
        return;
    }
    if (str_eq(tmp, "define")) {
        skip_blanks();
        start = cur;
        while (is_alnum(src[cur])) {
            cur = cur + 1;
        }
        n = cur - start;
        if (n == 0 || n >= 255) {
            err("bad macro name");
        }
        mem_copy(mname, &src[start], n);
        mname[n] = 0;
        skip_blanks();
        neg = 0;
        if (src[cur] == '-') {
            neg = 1;
            cur = cur + 1;
        }
        if (!is_digit(src[cur])) {
            err("#define value must be a number");
        }
        v = read_number();
        if (neg) {
            v = 0 - v;
        }
        if (mc_count >= MAX_MC) {
            err("too many macros");
        }
        mc_name[mc_count] = add_name(mname);
        mc_val[mc_count] = v;
        mc_count = mc_count + 1;
        skip_line();
        return;
    }
    err("unknown directive");
}

int escape_at_cur() {
    int v;
    cur = cur + 1;
    v = escape_value(src[cur]);
    cur = cur + 1;
    return v;
}

/* Reads the next token into tk / tk_val. */
void next() {
    int c;
    int d;
    int v;
    int start;
    int n;
    int i;
    for (;;) {
        if (cur >= src_end) {
            if (inc_depth == 0) {
                tk = TK_EOF;
                return;
            }
            inc_depth = inc_depth - 1;
            cur = inc_cur[inc_depth];
            src_end = inc_end[inc_depth];
            line = inc_line[inc_depth];
            cur_file = inc_file[inc_depth];
        } else {
            c = src[cur];
            d = src[cur + 1];
            if (c == '\n') {
                line = line + 1;
                cur = cur + 1;
            } else if (c == ' ' || c == '\t' || c == '\r') {
                cur = cur + 1;
            } else if (c == '/' && d == '/') {
                skip_line();
            } else if (c == '/' && d == '*') {
                cur = cur + 2;
                while (cur < src_end && !(src[cur] == '*' && src[cur + 1] == '/')) {
                    if (src[cur] == '\n') {
                        line = line + 1;
                    }
                    cur = cur + 1;
                }
                cur = cur + 2;
            } else if (c == '#') {
                directive();
            } else {
                break;
            }
        }
    }
    c = src[cur];
    d = src[cur + 1];
    if (is_digit(c)) {
        tk = TK_NUM;
        tk_val = read_number();
        return;
    }
    if (is_alpha(c)) {
        start = cur;
        while (is_alnum(src[cur])) {
            cur = cur + 1;
        }
        n = cur - start;
        if (n >= 255) {
            err("identifier too long");
        }
        mem_copy(tmp, &src[start], n);
        tmp[n] = 0;
        i = find_macro(tmp);
        if (i >= 0) {
            tk = TK_NUM;
            tk_val = mc_val[i];
            return;
        }
        tk = TK_ID;
        tk_val = add_name(tmp);
        return;
    }
    if (c == '\'') {
        cur = cur + 1;
        if (src[cur] == '\\') {
            v = escape_at_cur();
        } else {
            v = src[cur];
            cur = cur + 1;
        }
        if (src[cur] != '\'') {
            err("bad character literal");
        }
        cur = cur + 1;
        tk = TK_NUM;
        tk_val = v;
        return;
    }
    if (c == '"') {
        cur = cur + 1;
        start = strs_len;
        while (src[cur] != '"') {
            if (cur >= src_end || src[cur] == '\n') {
                err("unterminated string literal");
            }
            if (strs_len >= STRS_SIZE - 2) {
                err("string literals too large");
            }
            if (src[cur] == '\\') {
                strs[strs_len] = escape_at_cur();
            } else {
                strs[strs_len] = src[cur];
                cur = cur + 1;
            }
            strs_len = strs_len + 1;
        }
        cur = cur + 1;
        strs[strs_len] = 0;
        strs_len = strs_len + 1;
        tk = TK_STR;
        tk_val = start;
        return;
    }
    if (c == '=' && d == '=') { cur = cur + 2; tk = OP_EQ; return; }
    if (c == '!' && d == '=') { cur = cur + 2; tk = OP_NE; return; }
    if (c == '<' && d == '=') { cur = cur + 2; tk = OP_LE; return; }
    if (c == '>' && d == '=') { cur = cur + 2; tk = OP_GE; return; }
    if (c == '<' && d == '<' && src[cur + 2] == '=') { cur = cur + 3; tk = OP_SHL_EQ; return; }
    if (c == '>' && d == '>' && src[cur + 2] == '=') { cur = cur + 3; tk = OP_SHR_EQ; return; }
    if (c == '<' && d == '<') { cur = cur + 2; tk = OP_SHL; return; }
    if (c == '>' && d == '>') { cur = cur + 2; tk = OP_SHR; return; }
    if (c == '+' && d == '+') { cur = cur + 2; tk = OP_INC; return; }
    if (c == '-' && d == '-') { cur = cur + 2; tk = OP_DEC; return; }
    if (c == '+' && d == '=') { cur = cur + 2; tk = OP_ADD_EQ; return; }
    if (c == '-' && d == '=') { cur = cur + 2; tk = OP_SUB_EQ; return; }
    if (c == '*' && d == '=') { cur = cur + 2; tk = OP_MUL_EQ; return; }
    if (c == '/' && d == '=') { cur = cur + 2; tk = OP_DIV_EQ; return; }
    if (c == '%' && d == '=') { cur = cur + 2; tk = OP_MOD_EQ; return; }
    if (c == '&' && d == '=') { cur = cur + 2; tk = OP_AND_EQ; return; }
    if (c == '|' && d == '=') { cur = cur + 2; tk = OP_OR_EQ; return; }
    if (c == '^' && d == '=') { cur = cur + 2; tk = OP_XOR_EQ; return; }
    if (c == '&' && d == '&') { cur = cur + 2; tk = OP_AND; return; }
    if (c == '|' && d == '|') { cur = cur + 2; tk = OP_OR; return; }
    if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' || c == '&' || c == '|' ||
        c == '^' || c == '~' || c == '!' || c == '<' || c == '>' || c == '=' || c == '(' ||
        c == ')' || c == '[' || c == ']' || c == '{' || c == '}' || c == ';' || c == ',' ||
        c == '.' || c == '?' || c == ':') {
        cur = cur + 1;
        tk = c;
        return;
    }
    err("unexpected character");
}

int kw(char *word) {
    return tk == TK_ID && str_eq(&names[tk_val], word);
}

int is_type_kw() {
    return kw("int") || kw("char") || kw("void");
}

void expect(int c) {
    if (tk != c) {
        err("syntax error");
    }
    next();
}

/* ================= labels and code ================= */

int new_label() {
    int id;
    if (lbl_count >= MAX_LABEL) {
        err("too many labels");
    }
    id = lbl_count;
    lbl_count = lbl_count + 1;
    lbl_addr[id] = -1;
    return id;
}

void set_label(int id) {
    lbl_addr[id] = code_len;
}

void emit1(int b) {
    if (code_len >= CODE_SIZE - 16) {
        err("program too large");
    }
    code[code_len] = b;
    code_len = code_len + 1;
}

void emit2(int a, int b) {
    emit1(a);
    emit1(b);
}

void emit4(int v) {
    emit1(v);
    emit1(v >> 8);
    emit1(v >> 16);
    emit1(v >> 24);
}

void patch4(int pos, int v) {
    code[pos] = v;
    code[pos + 1] = v >> 8;
    code[pos + 2] = v >> 16;
    code[pos + 3] = v >> 24;
}

/* Writes a 32-bit placeholder for a relative reference to lbl. */
void fix_rel(int lbl) {
    if (fx_count >= MAX_FIX) {
        err("too many jumps");
    }
    fx_pos[fx_count] = code_len;
    fx_lbl[fx_count] = lbl;
    fx_count = fx_count + 1;
    emit4(0);
}

void emit_push_eax() { emit1(0x50); }
void emit_pop_eax() { emit1(0x58); }
void emit_pop_ecx() { emit1(0x59); }
void emit_mov_ecx_eax() { emit2(0x89, 0xC1); }
void emit_test_eax() { emit2(0x85, 0xC0); }
void emit_xor_eax() { emit2(0x31, 0xC0); }
void emit_shl_eax2() { emit1(0xC1); emit1(0xE0); emit1(2); }
void emit_shl_ecx2() { emit1(0xC1); emit1(0xE1); emit1(2); }

void emit_mov_eax_imm(int v) {
    emit1(0xB8);
    emit4(v);
}

void emit_lea_local(int off) {
    emit2(0x8D, 0x85);
    emit4(off);
}

void emit_jz(int lbl) {
    emit2(0x0F, 0x84);
    fix_rel(lbl);
}

void emit_jnz(int lbl) {
    emit2(0x0F, 0x85);
    fix_rel(lbl);
}

void emit_jmp(int lbl) {
    emit1(0xE9);
    fix_rel(lbl);
}

void emit_call(int lbl) {
    emit1(0xE8);
    fix_rel(lbl);
}

/* ================= types ================= */

/* A type code: base (0 int, 1 char) + 2 * pointer depth + TY_ARR for arrays. */
int ty_base(int t) { return t & 1; }
int ty_depth(int t) { return (t >> 1) & 7; }
int ty_is_arr(int t) { return (t & TY_ARR) != 0; }
int ty_is_ptr(int t) { return ty_depth(t) > 0; }

int size_scalar(int base, int depth) {
    if (depth == 0 && base == 1) {
        return 1;
    }
    return 4;
}

/* Size of what a decayed pointer type points to. */
int ptr_elem_size(int t) {
    return size_scalar(ty_base(t), ty_depth(t) - 1);
}

int ty_is_char(int t) {
    return ty_base(t) == 1 && ty_depth(t) == 0 && !ty_is_arr(t);
}

/* Loads the object of type t at [eax] into eax. */
void load_at_eax(int t) {
    if (ty_is_char(t)) {
        emit2(0x0F, 0xBE);
        emit1(0x00);
    } else {
        emit2(0x8B, 0x00);
    }
}

/* Array decays to a pointer to its element. */
void rvalue() {
    if (ex_lv) {
        if (ty_is_arr(ex_t)) {
            ex_t = ex_t - TY_ARR + 2;
        } else {
            load_at_eax(ex_t);
        }
        ex_lv = 0;
    }
}

/* Bytes of an object of type t: an array of count elements, or a scalar. */
int type_bytes(int t, int count) {
    int one = size_scalar(ty_base(t), ty_depth(t));
    if (ty_is_arr(t)) {
        return count * one;
    }
    return one;
}

/* Stores eax into the object at [ecx] of type t. */
void store_value(int t) {
    if (ty_is_char(t)) {
        emit2(0x88, 0x01);
    } else {
        emit2(0x89, 0x01);
    }
}

/* ================= functions, globals and locals ================= */

int find_fn(int name_off) {
    int i;
    for (i = 0; i < fn_count; i = i + 1) {
        if (str_eq(&names[fn_name[i]], &names[name_off])) {
            return i;
        }
    }
    return -1;
}

int get_fn(int name_off) {
    int i = find_fn(name_off);
    if (i >= 0) {
        return i;
    }
    if (fn_count >= MAX_FN) {
        err("too many functions");
    }
    i = fn_count;
    fn_count = fn_count + 1;
    fn_name[i] = name_off;
    fn_label[i] = new_label();
    fn_nparams[i] = 0;
    fn_ret[i] = 0;
    fn_state[i] = 0;
    fn_variadic[i] = 0;
    return i;
}

int find_global(int name_off) {
    int i;
    for (i = 0; i < gv_count; i = i + 1) {
        if (str_eq(&names[gv_name[i]], &names[name_off])) {
            return i;
        }
    }
    return -1;
}

int find_local(int name_off) {
    int i;
    for (i = lc_count - 1; i >= 0; i = i - 1) {
        if (str_eq(&names[lc_name[i]], &names[name_off])) {
            return i;
        }
    }
    return -1;
}

void add_local(int name_off, int t, int off, int bytes) {
    if (lc_count >= MAX_LC) {
        err("too many local variables");
    }
    lc_name[lc_count] = name_off;
    lc_type[lc_count] = t;
    lc_off[lc_count] = off;
    lc_bytes[lc_count] = bytes;
    lc_count = lc_count + 1;
}

/* Parses the base type keyword (int, char or void: void is an int). */
int parse_base() {
    if (kw("int") || kw("void")) {
        next();
        return 0;
    }
    if (kw("char")) {
        next();
        return 1;
    }
    err("type name expected");
    return 0;
}

int parse_stars() {
    int d = 0;
    while (tk == '*') {
        d = d + 1;
        next();
    }
    return d;
}

/* Declares a global variable whose name has been read. */
/* Declares a global. With an initializer the bytes go to gdata (a file
   segment); without one the variable goes to bss, which starts at zero. */
void declare_global(int base, int stars, int name_off) {
    int t = base + 2 * stars;
    int esize = size_scalar(base, stars);
    int is_arr = 0;
    int count = 1;
    int written = 0;
    int total;
    int v;
    int n;
    int i;
    int addr;
    int has_init = 0;
    if (tk == '[') {
        next();
        is_arr = 1;
        if (tk == TK_NUM) {
            count = tk_val;
            next();
        } else {
            count = -1;
        }
        expect(']');
        t = t + TY_ARR;
    }
    if (tk == '=') {
        next();
        has_init = 1;
        if (is_arr && base == 1 && stars == 0 && tk == TK_STR) {
            /* char array from a string literal: the bytes, with the terminator */
            n = 0;
            while (strs[tk_val + n]) {
                ibuf[n] = strs[tk_val + n];
                n = n + 1;
            }
            ibuf[n] = 0;
            written = n + 1;
            next();
        } else if (is_arr) {
            expect('{');
            n = 0;
            while (tk != '}') {
                v = const_value();
                if ((n + 1) * esize > INIT_SIZE) {
                    err("initializer too large");
                }
                put_value(ibuf, n * esize, v, esize);
                n = n + 1;
                if (tk == ',') {
                    next();
                } else if (tk != '}') {
                    err("expected ',' or '}' in initializer");
                }
            }
            next();
            written = n * esize;
            if (count < 0) {
                count = n;
            } else if (n > count) {
                err("too many initializers");
            }
        } else {
            v = const_value();
            put_value(ibuf, 0, v, esize);
            written = esize;
        }
        if (is_arr && count < 0) {
            count = written / esize;
        }
        total = count * esize;
        if (written > total) {
            err("initializer too long");
        }
        for (i = written; i < total; i = i + 1) {
            ibuf[i] = 0;
        }
    } else if (count < 0) {
        err("array size is missing");
    }
    if (is_arr) {
        total = count * esize;
    } else {
        total = esize;
    }
    if (gv_count >= MAX_GV) {
        err("too many global variables");
    }
    if (has_init) {
        addr = GDATA_VADDR + gdata_len;
        for (i = 0; i < total; i = i + 1) {
            gdata[gdata_len + i] = ibuf[i];
        }
        gdata_len = gdata_len + (total + 3) / 4 * 4;
        if (gdata_len > GDATA_SIZE) {
            err("initialized data too large");
        }
    } else {
        addr = BSS_VADDR + gbss_len;
        gbss_len = gbss_len + (total + 3) / 4 * 4;
    }
    gv_name[gv_count] = name_off;
    gv_type[gv_count] = t;
    gv_addr[gv_count] = addr;
    gv_bytes[gv_count] = total;
    gv_count = gv_count + 1;
}

void parse_global_list(int base, int stars, int name_off) {
    declare_global(base, stars, name_off);
    while (tk == ',') {
        next();
        stars = parse_stars();
        if (tk != TK_ID) {
            err("variable name expected");
        }
        name_off = tk_val;
        next();
        declare_global(base, stars, name_off);
    }
    expect(';');
}

/* Parses a function: prototype (';') or definition (with a body). */
void parse_function(int base, int stars, int name_off) {
    int n = 0;
    int i;
    int was_void;
    int b;
    int d;
    int pname;
    int fn;
    int frame_patch;
    int variadic = 0;
    int ret_t = base + 2 * stars;
    expect('(');
    if (tk != ')') {
        for (;;) {
            if (tk == '.') {
                next();
                expect('.');
                expect('.');
                variadic = 1;
                break;
            }
            was_void = kw("void");
            b = parse_base();
            d = parse_stars();
            if (was_void && d == 0 && tk == ')' && n == 0) {
                break;
            }
            if (tk != TK_ID) {
                err("parameter name expected");
            }
            pname = tk_val;
            next();
            if (tk == '[') {
                next();
                expect(']');
                d = d + 1;
            }
            if (n >= MAX_PARAM) {
                err("too many parameters");
            }
            pr_name[n] = pname;
            pr_type[n] = b + 2 * d;
            n = n + 1;
            if (tk == ',') {
                next();
            } else {
                break;
            }
        }
    }
    expect(')');
    fn = get_fn(name_off);
    if (fn_state[fn] & 2) {
        err("function defined twice");
    }
    fn_nparams[fn] = n;
    fn_variadic[fn] = variadic;
    fn_ret[fn] = ret_t;
    cur_nparams = n;
    fn_state[fn] = fn_state[fn] | 1;
    if (tk == ';') {
        next();
        return;
    }
    fn_state[fn] = fn_state[fn] | 2;
    set_label(fn_label[fn]);
    emit1(0x55);
    emit2(0x89, 0xE5);
    emit2(0x81, 0xEC);
    frame_patch = code_len;
    emit4(0);
    lc_count = 0;
    frame_used = 0;
    for (i = 0; i < n; i = i + 1) {
        add_local(pr_name[i], pr_type[i], 8 + 4 * i, type_bytes(pr_type[i], 1));
    }
    parse_statement();
    emit_xor_eax();
    emit1(0xC9);
    emit1(0xC3);
    patch4(frame_patch, frame_used);
    lc_count = 0;
}

/* enum [tag] { NAME [= value], ... }; : each name becomes a numeric macro. */
void parse_enum() {
    int v = 0;
    int neg;
    int name_off;
    next();
    if (tk == TK_ID) {
        next();
    }
    expect('{');
    while (tk != '}') {
        if (tk != TK_ID) {
            err("enumerator name expected");
        }
        name_off = tk_val;
        next();
        if (tk == '=') {
            next();
            neg = 0;
            if (tk == '-') {
                neg = 1;
                next();
            }
            if (tk != TK_NUM) {
                err("enumerator value must be a number");
            }
            v = tk_val;
            if (neg) {
                v = 0 - v;
            }
            next();
        }
        if (mc_count >= MAX_MC) {
            err("too many macros");
        }
        mc_name[mc_count] = name_off;
        mc_val[mc_count] = v;
        mc_count = mc_count + 1;
        v = v + 1;
        if (tk == ',') {
            next();
        } else if (tk != '}') {
            err("expected ',' or '}' in enum");
        }
    }
    next();
    expect(';');
}

/* A constant of an initializer: [-]number, or a string (its address). */
int const_value() {
    int neg = 0;
    int v;
    if (tk == TK_STR) {
        v = STR_VADDR + tk_val;
        next();
        return v;
    }
    if (tk == '-') {
        neg = 1;
        next();
    }
    if (tk != TK_NUM) {
        err("constant expected in initializer");
    }
    v = tk_val;
    next();
    if (neg) {
        v = 0 - v;
    }
    return v;
}

/* Stores the size low-order bytes of v at buf[pos]. */
void put_value(char *buf, int pos, int v, int size) {
    buf[pos] = v;
    if (size == 4) {
        buf[pos + 1] = v >> 8;
        buf[pos + 2] = v >> 16;
        buf[pos + 3] = v >> 24;
    }
}

void parse_program() {
    int base;
    int stars;
    int name_off;
    while (tk != TK_EOF) {
        if (kw("enum")) {
            parse_enum();
            continue;
        }
        base = parse_base();
        stars = parse_stars();
        if (tk != TK_ID) {
            err("name expected");
        }
        name_off = tk_val;
        next();
        if (tk == '(') {
            parse_function(base, stars, name_off);
        } else {
            parse_global_list(base, stars, name_off);
        }
    }
}

/* ================= expressions ================= */

int binprec(int op) {
    if (op == OP_OR) return 1;
    if (op == OP_AND) return 2;
    if (op == '|') return 3;
    if (op == '^') return 4;
    if (op == '&') return 5;
    if (op == OP_EQ || op == OP_NE) return 6;
    if (op == '<' || op == '>' || op == OP_LE || op == OP_GE) return 7;
    if (op == OP_SHL || op == OP_SHR) return 8;
    if (op == '+' || op == '-') return 9;
    if (op == '*' || op == '/' || op == '%') return 10;
    return 0;
}

/* Emits "op eax, ecx" for the operands in eax (left) and ecx (right). */
void gen_binop(int op, int lt, int rt) {
    int lp = ty_is_ptr(lt);
    int rp = ty_is_ptr(rt);
    int setcc = 0;
    ex_t = 0;
    if (op == '+' || op == '-') {
        if (lp && rp) {
            err("pointer arithmetic on two pointers is not supported");
        }
        if (lp) {
            if (ptr_elem_size(lt) == 4) {
                emit_shl_ecx2();
            }
            ex_t = lt;
        } else if (rp) {
            if (op == '-') {
                err("cannot subtract a pointer from an integer");
            }
            if (ptr_elem_size(rt) == 4) {
                emit_shl_eax2();
            }
            ex_t = rt;
        }
        if (op == '+') {
            emit2(0x01, 0xC8);
        } else {
            emit2(0x29, 0xC8);
        }
        return;
    }
    if (op == '*') {
        emit2(0x0F, 0xAF);
        emit1(0xC1);
    } else if (op == '/' || op == '%') {
        emit1(0x99);
        emit2(0xF7, 0xF9);
        if (op == '%') {
            emit2(0x89, 0xD0);
        }
    } else if (op == '&') {
        emit2(0x21, 0xC8);
    } else if (op == '|') {
        emit2(0x09, 0xC8);
    } else if (op == '^') {
        emit2(0x31, 0xC8);
    } else if (op == OP_SHL) {
        emit2(0xD3, 0xE0);
    } else if (op == OP_SHR) {
        emit2(0xD3, 0xF8);
    } else {
        emit2(0x39, 0xC8);
        if (op == '<') setcc = 0x9C;
        else if (op == '>') setcc = 0x9F;
        else if (op == OP_LE) setcc = 0x9E;
        else if (op == OP_GE) setcc = 0x9D;
        else if (op == OP_EQ) setcc = 0x94;
        else setcc = 0x95;
        emit2(0x0F, setcc);
        emit1(0xC0);
        emit2(0x0F, 0xB6);
        emit1(0xC0);
    }
    ex_t = 0;
}

void parse_syscall() {
    expect('(');
    parse_bin_entry_assign();
    rvalue();
    emit_push_eax();
    expect(',');
    parse_bin_entry_assign();
    rvalue();
    emit_push_eax();
    expect(',');
    parse_bin_entry_assign();
    rvalue();
    emit_push_eax();
    expect(',');
    parse_bin_entry_assign();
    rvalue();
    emit_push_eax();
    expect(')');
    emit1(0x5A);
    emit1(0x59);
    emit1(0x5B);
    emit1(0x58);
    emit2(0xCD, 0x80);
    ex_t = 0;
    ex_lv = 0;
}

void parse_call(int name_off) {
    int n = 0;
    int fn;
    int reserve_pos;
    int lea_disp;
    if (str_eq(&names[name_off], "__syscall")) {
        parse_syscall();
        return;
    }
    if (str_eq(&names[name_off], "__va_start")) {
        expect('(');
        expect(')');
        lea_disp = 8 + 4 * cur_nparams;
        emit2(0x8D, 0x85);
        emit4(lea_disp);
        ex_t = 2;
        ex_lv = 0;
        return;
    }
    next();
    /* cdecl: sub esp, 4*n reserves the argument area; each argument is stored
       into its slot, so argument i is at [esp + 4*i] at the call. */
    emit2(0x81, 0xEC);
    reserve_pos = code_len;
    emit4(0);
    while (tk != ')') {
        parse_bin_entry_assign();
        rvalue();
        emit2(0x89, 0x84);
        emit1(0x24);
        emit4(4 * n);
        n = n + 1;
        if (tk == ',') {
            next();
        } else if (tk != ')') {
            err("expected ',' or ')'");
        }
    }
    next();
    patch4(reserve_pos, 4 * n);
    fn = get_fn(name_off);
    fn_state[fn] = fn_state[fn] | 4;
    if (fn_state[fn] & 1) {
        if (fn_variadic[fn] && n < fn_nparams[fn]) {
            err("too few arguments");
        }
        if (!fn_variadic[fn] && n != fn_nparams[fn]) {
            err("wrong number of arguments");
        }
    }
    emit_call(fn_label[fn]);
    if (n > 0) {
        emit2(0x81, 0xC4);
        emit4(4 * n);
    }
    ex_t = fn_ret[fn];
    ex_lv = 0;
}

void parse_primary() {
    int idx;
    int name_off;
    if (tk == TK_NUM) {
        emit_mov_eax_imm(tk_val);
        ex_t = 0;
        ex_lv = 0;
        next();
        return;
    }
    if (tk == TK_STR) {
        emit_mov_eax_imm(STR_VADDR + tk_val);
        ex_t = 3;
        ex_lv = 0;
        next();
        return;
    }
    if (tk == '(') {
        next();
        parse_expr();
        expect(')');
        return;
    }
    if (tk == TK_ID) {
        name_off = tk_val;
        next();
        if (tk == '(') {
            parse_call(name_off);
            return;
        }
        idx = find_local(name_off);
        if (idx >= 0) {
            emit_lea_local(lc_off[idx]);
            ex_t = lc_type[idx];
            ex_lv = 1;
            return;
        }
        idx = find_global(name_off);
        if (idx >= 0) {
            emit_mov_eax_imm(gv_addr[idx]);
            ex_t = gv_type[idx];
            ex_lv = 1;
            return;
        }
        put_str(2, &names[cur_file]);
        put_str(2, ":");
        put_int(2, line);
        put_str(2, ": error: unknown identifier ");
        put_str(2, &names[name_off]);
        put_str(2, "\n");
        sys_exit(1);
    }
    err("expression expected");
}

void parse_postfix() {
    int bt;
    parse_primary();
    while (tk == '[' || tk == OP_INC || tk == OP_DEC) {
        if (tk == OP_INC || tk == OP_DEC) {
            gen_postfix_incdec(tk);
            next();
            continue;
        }
        rvalue();
        if (!ty_is_ptr(ex_t)) {
            err("subscript of a non-pointer");
        }
        bt = ex_t;
        emit_push_eax();
        next();
        parse_expr();
        rvalue();
        if (ptr_elem_size(bt) == 4) {
            emit_shl_eax2();
        }
        emit_pop_ecx();
        emit2(0x01, 0xC8);
        expect(']');
        ex_t = bt - 2;
        ex_lv = 1;
    }
}

void parse_unary() {
    int t;
    int op;
    int base;
    int stars;
    int idx;
    int size = 0;
    if (tk == OP_INC || tk == OP_DEC) {
        op = tk;
        next();
        parse_unary();
        gen_prefix_incdec(op);
        return;
    }
    if (kw("sizeof")) {
        next();
        expect('(');
        if (is_type_kw()) {
            base = parse_base();
            stars = parse_stars();
            size = size_scalar(base, stars);
        } else if (tk == TK_ID) {
            idx = find_local(tk_val);
            if (idx >= 0) {
                size = lc_bytes[idx];
            } else {
                idx = find_global(tk_val);
                if (idx < 0) {
                    err("sizeof needs a type or a variable");
                }
                size = gv_bytes[idx];
            }
            next();
        } else {
            err("sizeof needs a type or a variable");
        }
        expect(')');
        emit_mov_eax_imm(size);
        ex_t = 0;
        ex_lv = 0;
        return;
    }
    if (tk == '-') {
        next();
        parse_unary();
        rvalue();
        emit2(0xF7, 0xD8);
        ex_t = 0;
        return;
    }
    if (tk == '!') {
        next();
        parse_unary();
        rvalue();
        emit_test_eax();
        emit2(0x0F, 0x94);
        emit1(0xC0);
        emit2(0x0F, 0xB6);
        emit1(0xC0);
        ex_t = 0;
        return;
    }
    if (tk == '~') {
        next();
        parse_unary();
        rvalue();
        emit2(0xF7, 0xD0);
        ex_t = 0;
        return;
    }
    if (tk == '*') {
        next();
        parse_unary();
        rvalue();
        if (!ty_is_ptr(ex_t)) {
            err("dereference of a non-pointer");
        }
        ex_t = ex_t - 2;
        ex_lv = 1;
        return;
    }
    if (tk == '&') {
        next();
        parse_unary();
        if (!ex_lv) {
            err("cannot take the address of this expression");
        }
        t = ex_t;
        if (ty_is_arr(t)) {
            t = t - TY_ARR;
        }
        ex_t = t + 2;
        ex_lv = 0;
        return;
    }
    parse_postfix();
}

/* Binary operators by precedence climbing. */
void parse_bin(int minp) {
    int op;
    int prec;
    int lt;
    int rt;
    int lfalse;
    int lend;
    parse_unary();
    for (;;) {
        op = tk;
        prec = binprec(op);
        if (prec == 0 || prec < minp) {
            return;
        }
        if (op == OP_AND) {
            rvalue();
            emit_test_eax();
            lfalse = new_label();
            lend = new_label();
            emit_jz(lfalse);
            next();
            parse_bin(prec + 1);
            rvalue();
            emit_test_eax();
            emit_jz(lfalse);
            emit_mov_eax_imm(1);
            emit_jmp(lend);
            set_label(lfalse);
            emit_xor_eax();
            set_label(lend);
            ex_t = 0;
            ex_lv = 0;
        } else if (op == OP_OR) {
            rvalue();
            emit_test_eax();
            lfalse = new_label();
            lend = new_label();
            emit_jnz(lfalse);
            next();
            parse_bin(prec + 1);
            rvalue();
            emit_test_eax();
            emit_jnz(lfalse);
            emit_xor_eax();
            emit_jmp(lend);
            set_label(lfalse);
            emit_mov_eax_imm(1);
            set_label(lend);
            ex_t = 0;
            ex_lv = 0;
        } else {
            rvalue();
            lt = ex_t;
            emit_push_eax();
            next();
            parse_bin(prec + 1);
            rvalue();
            rt = ex_t;
            emit_mov_ecx_eax();
            emit_pop_eax();
            gen_binop(op, lt, rt);
            ex_lv = 0;
        }
    }
}

/* An assignment-level expression: used for arguments and initializers. */
void parse_bin_entry_assign() {
    parse_assign();
}

/* cond ? a : b, with the value of the chosen branch in eax. */
void parse_cond() {
    int lfalse;
    int lend;
    parse_bin(1);
    if (tk != '?') {
        return;
    }
    rvalue();
    emit_test_eax();
    lfalse = new_label();
    lend = new_label();
    emit_jz(lfalse);
    next();
    parse_expr();
    rvalue();
    emit_jmp(lend);
    expect(':');
    set_label(lfalse);
    parse_cond();
    rvalue();
    set_label(lend);
    ex_lv = 0;
}

/* The operator of a compound assignment, or 0 when op is not one. */
int compound_operator(int op) {
    if (op == OP_ADD_EQ) return '+';
    if (op == OP_SUB_EQ) return '-';
    if (op == OP_MUL_EQ) return '*';
    if (op == OP_DIV_EQ) return '/';
    if (op == OP_MOD_EQ) return '%';
    if (op == OP_AND_EQ) return '&';
    if (op == OP_OR_EQ) return '|';
    if (op == OP_XOR_EQ) return '^';
    if (op == OP_SHL_EQ) return OP_SHL;
    if (op == OP_SHR_EQ) return OP_SHR;
    return 0;
}

/* Size of one step for ++ and --: the element for pointers, 1 otherwise. */
int step_of(int t) {
    if (ty_is_ptr(t)) {
        return ptr_elem_size(t);
    }
    return 1;
}

/* ++x or --x: the new value is left in eax. */
void gen_prefix_incdec(int op) {
    int t;
    if (!ex_lv || ty_is_arr(ex_t)) {
        err("++ and -- need a variable");
    }
    t = ex_t;
    emit_push_eax();
    load_at_eax(t);
    if (op == OP_INC) {
        emit1(0x05);
    } else {
        emit1(0x2D);
    }
    emit4(step_of(t));
    emit_pop_ecx();
    store_value(t);
    ex_t = t;
    ex_lv = 0;
}

/* x++ or x--: the old value is left in eax, x holds the new one. */
void gen_postfix_incdec(int op) {
    int t;
    if (!ex_lv || ty_is_arr(ex_t)) {
        err("++ and -- need a variable");
    }
    t = ex_t;
    emit_push_eax();
    load_at_eax(t);
    emit_push_eax();
    if (op == OP_INC) {
        emit1(0x05);
    } else {
        emit1(0x2D);
    }
    emit4(step_of(t));
    emit2(0x8B, 0x4C);
    emit1(0x24);
    emit1(4);
    store_value(t);
    emit_pop_eax();
    emit2(0x83, 0xC4);
    emit1(4);
    ex_t = t;
    ex_lv = 0;
}

void parse_assign() {
    int lt;
    int rt;
    int op;
    int bop;
    parse_cond();
    op = tk;
    if (op == '=') {
        if (!ex_lv) {
            err("left side of '=' is not assignable");
        }
        if (ty_is_arr(ex_t)) {
            err("arrays cannot be assigned");
        }
        lt = ex_t;
        emit_push_eax();
        next();
        parse_assign();
        rvalue();
        emit_pop_ecx();
        store_value(lt);
        ex_t = lt;
        ex_lv = 0;
        return;
    }
    bop = compound_operator(op);
    if (bop) {
        if (!ex_lv || ty_is_arr(ex_t)) {
            err("left side of a compound assignment is not assignable");
        }
        lt = ex_t;
        emit_push_eax();
        load_at_eax(lt);
        emit_push_eax();
        next();
        parse_assign();
        rvalue();
        rt = ex_t;
        emit_mov_ecx_eax();
        emit_pop_eax();
        gen_binop(bop, lt, rt);
        emit_pop_ecx();
        store_value(lt);
        ex_t = lt;
        ex_lv = 0;
    }
}

void parse_expr() {
    parse_assign();
}

/* ================= statements ================= */

void parse_local_decl() {
    int base;
    int stars;
    int d;
    int t;
    int name_off;
    int cnt;
    int size;
    int off;
    base = parse_base();
    for (;;) {
        stars = parse_stars();
        if (tk != TK_ID) {
            err("variable name expected");
        }
        name_off = tk_val;
        next();
        d = stars;
        t = base + 2 * d;
        size = 4;
        cnt = 1;
        if (tk == '[') {
            next();
            if (tk != TK_NUM) {
                err("array size must be a number");
            }
            cnt = tk_val;
            next();
            expect(']');
            t = t + TY_ARR;
            size = (cnt * size_scalar(base, d) + 3) / 4 * 4;
        }
        frame_used = frame_used + size;
        off = 0 - frame_used;
        add_local(name_off, t, off, type_bytes(t, cnt));
        if (tk == '=') {
            if (ty_is_arr(t)) {
                err("array initializers are not supported");
            }
            next();
            emit_lea_local(off);
            emit_push_eax();
            parse_expr();
            rvalue();
            emit_pop_ecx();
            store_value(t);
        }
        if (tk == ',') {
            next();
        } else {
            break;
        }
    }
    expect(';');
}

void parse_statement() {
    int lelse;
    int lend;
    int ltop;
    int lbody;
    int lstep;
    if (tk == '{') {
        next();
        while (tk != '}') {
            if (tk == TK_EOF) {
                err("missing '}'");
            }
            parse_statement();
        }
        next();
        return;
    }
    if (tk == ';') {
        next();
        return;
    }
    if (kw("if")) {
        next();
        expect('(');
        parse_expr();
        rvalue();
        expect(')');
        lelse = new_label();
        emit_test_eax();
        emit_jz(lelse);
        parse_statement();
        if (kw("else")) {
            next();
            lend = new_label();
            emit_jmp(lend);
            set_label(lelse);
            parse_statement();
            set_label(lend);
        } else {
            set_label(lelse);
        }
        return;
    }
    if (kw("while")) {
        next();
        expect('(');
        ltop = new_label();
        lend = new_label();
        set_label(ltop);
        parse_expr();
        rvalue();
        expect(')');
        emit_test_eax();
        emit_jz(lend);
        loop_brk[loop_depth] = lend;
        loop_cont[loop_depth] = ltop;
        loop_depth = loop_depth + 1;
        parse_statement();
        loop_depth = loop_depth - 1;
        emit_jmp(ltop);
        set_label(lend);
        return;
    }
    if (kw("for")) {
        next();
        expect('(');
        if (is_type_kw()) {
            parse_local_decl();
        } else {
            if (tk != ';') {
                parse_expr();
            }
            expect(';');
        }
        ltop = new_label();
        lbody = new_label();
        lstep = new_label();
        lend = new_label();
        set_label(ltop);
        if (tk != ';') {
            parse_expr();
            rvalue();
            emit_test_eax();
            emit_jz(lend);
        }
        expect(';');
        emit_jmp(lbody);
        set_label(lstep);
        if (tk != ')') {
            parse_expr();
            rvalue();
        }
        expect(')');
        emit_jmp(ltop);
        set_label(lbody);
        loop_brk[loop_depth] = lend;
        loop_cont[loop_depth] = lstep;
        loop_depth = loop_depth + 1;
        parse_statement();
        loop_depth = loop_depth - 1;
        emit_jmp(lstep);
        set_label(lend);
        return;
    }
    if (kw("return")) {
        next();
        if (tk != ';') {
            parse_expr();
            rvalue();
        } else {
            emit_xor_eax();
        }
        expect(';');
        emit1(0xC9);
        emit1(0xC3);
        return;
    }
    if (kw("break")) {
        next();
        if (loop_depth == 0) {
            err("break outside a loop");
        }
        emit_jmp(loop_brk[loop_depth - 1]);
        expect(';');
        return;
    }
    if (kw("continue")) {
        next();
        if (loop_depth == 0 || loop_cont[loop_depth - 1] < 0) {
            err("continue outside a loop");
        }
        emit_jmp(loop_cont[loop_depth - 1]);
        expect(';');
        return;
    }
    if (kw("do")) {
        next();
        ltop = new_label();
        lend = new_label();
        lstep = new_label();
        set_label(ltop);
        loop_brk[loop_depth] = lend;
        loop_cont[loop_depth] = lstep;
        loop_depth = loop_depth + 1;
        parse_statement();
        loop_depth = loop_depth - 1;
        set_label(lstep);
        if (!kw("while")) {
            err("expected 'while' after the body of do");
        }
        next();
        expect('(');
        parse_expr();
        rvalue();
        expect(')');
        expect(';');
        emit_test_eax();
        emit_jnz(ltop);
        set_label(lend);
        return;
    }
    if (kw("switch")) {
        parse_switch();
        return;
    }
    if (kw("case")) {
        parse_case();
        return;
    }
    if (kw("default")) {
        next();
        expect(':');
        if (switch_depth == 0) {
            err("default outside a switch");
        }
        if (cur_default >= 0) {
            err("two default labels in one switch");
        }
        cur_default = new_label();
        set_label(cur_default);
        return;
    }
    if (is_type_kw()) {
        parse_local_decl();
        return;
    }
    parse_expr();
    expect(';');
}

/* switch (e) statement. The value stays on the stack during the body; the
   dispatch code after the body compares it with every case label. */
void parse_switch() {
    int ldispatch;
    int lend;
    int base;
    int saved_default;
    int k;
    next();
    expect('(');
    parse_expr();
    rvalue();
    expect(')');
    emit_push_eax();
    ldispatch = new_label();
    lend = new_label();
    emit_jmp(ldispatch);
    base = case_count;
    saved_default = cur_default;
    cur_default = -1;
    loop_brk[loop_depth] = lend;
    if (loop_depth > 0) {
        loop_cont[loop_depth] = loop_cont[loop_depth - 1];
    } else {
        loop_cont[loop_depth] = -1;
    }
    loop_depth = loop_depth + 1;
    switch_depth = switch_depth + 1;
    parse_statement();
    switch_depth = switch_depth - 1;
    loop_depth = loop_depth - 1;
    emit_jmp(lend);
    set_label(ldispatch);
    emit2(0x8B, 0x04);
    emit1(0x24);
    for (k = base; k < case_count; k = k + 1) {
        emit1(0x3D);
        emit4(case_val[k]);
        emit2(0x0F, 0x84);
        fix_rel(case_lbl[k]);
    }
    if (cur_default >= 0) {
        emit_jmp(cur_default);
    } else {
        emit_jmp(lend);
    }
    set_label(lend);
    emit2(0x83, 0xC4);
    emit1(4);
    case_count = base;
    cur_default = saved_default;
}

/* case N: a label of the innermost switch, with N a number or a character. */
void parse_case() {
    int v;
    int neg = 0;
    int l;
    if (switch_depth == 0) {
        err("case outside a switch");
    }
    next();
    if (tk == '-') {
        neg = 1;
        next();
    }
    if (tk != TK_NUM) {
        err("case value must be a constant number");
    }
    v = tk_val;
    if (neg) {
        v = 0 - v;
    }
    next();
    expect(':');
    if (case_count >= MAX_CASE) {
        err("too many case labels");
    }
    l = new_label();
    set_label(l);
    case_val[case_count] = v;
    case_lbl[case_count] = l;
    case_count = case_count + 1;
}

/* ================= output ================= */

void put16(char *out, int pos, int v) {
    out[pos] = v;
    out[pos + 1] = v >> 8;
}

void put32(char *out, int pos, int v) {
    out[pos] = v;
    out[pos + 1] = v >> 8;
    out[pos + 2] = v >> 16;
    out[pos + 3] = v >> 24;
}

void put_phdr(char *out, int at, int offset, int vaddr, int filesz, int memsz, int flags) {
    put32(out, at, 1);
    put32(out, at + 4, offset);
    put32(out, at + 8, vaddr);
    put32(out, at + 12, vaddr);
    put32(out, at + 16, filesz);
    put32(out, at + 20, memsz);
    put32(out, at + 24, flags);
    put32(out, at + 28, PAGE);
}

void check_undefined() {
    int i;
    for (i = 0; i < fn_count; i = i + 1) {
        if ((fn_state[i] & 4) && !(fn_state[i] & 2)) {
            put_str(2, "cc: undefined function ");
            put_str(2, &names[fn_name[i]]);
            put_str(2, "\n");
            sys_exit(1);
        }
    }
}

/* Resolves the label fixups and writes the ELF file. */
void write_output() {
    int i;
    int target;
    int code_total;
    int str_off;
    int gdata_off;
    int total;
    int main_fn;
    char *out;
    main_fn = find_fn(add_name("main"));
    if (main_fn < 0 || !(fn_state[main_fn] & 2)) {
        put_str(2, "cc: no main function\n");
        sys_exit(1);
    }
    check_undefined();
    for (i = 0; i < fx_count; i = i + 1) {
        target = lbl_addr[fx_lbl[i]];
        if (target < 0) {
            err("internal error: unresolved label");
        }
        patch4(fx_pos[i], target - (fx_pos[i] + 4));
    }
    code_total = code_len;
    str_off = (LOAD_OFFSET + code_total + PAGE - 1) / PAGE * PAGE;
    gdata_off = (str_off + strs_len + PAGE - 1) / PAGE * PAGE;
    total = gdata_off + gdata_len;
    if (total > OUT_SIZE) {
        err("program too large");
    }
    out = alloc(total);
    out[0] = 0x7F;
    out[1] = 'E';
    out[2] = 'L';
    out[3] = 'F';
    out[4] = 1;
    out[5] = 1;
    out[6] = 1;
    put16(out, 16, 2);
    put16(out, 18, 3);
    put32(out, 20, 1);
    put32(out, 24, CODE_VADDR + LOAD_OFFSET);
    put32(out, 28, 52);
    put32(out, 32, 0);
    put32(out, 36, 0);
    put16(out, 40, 52);
    put16(out, 42, 32);
    put16(out, 44, 4);
    put16(out, 46, 40);
    put16(out, 48, 0);
    put16(out, 50, 0);
    put_phdr(out, 52, 0, CODE_VADDR, LOAD_OFFSET + code_total, LOAD_OFFSET + code_total, 5);
    put_phdr(out, 84, str_off, STR_VADDR, strs_len, strs_len, 4);
    put_phdr(out, 116, gdata_off, GDATA_VADDR, gdata_len, gdata_len, 6);
    put_phdr(out, 148, 0, BSS_VADDR, 0, gbss_len, 6);
    for (i = 0; i < code_total; i = i + 1) {
        out[LOAD_OFFSET + i] = code[i];
    }
    for (i = 0; i < strs_len; i = i + 1) {
        out[str_off + i] = strs[i];
    }
    for (i = 0; i < gdata_len; i = i + 1) {
        out[gdata_off + i] = gdata[i];
    }
    if (write_file(out_path, out, total) < 0) {
        put_str(2, "cc: cannot write ");
        put_str(2, out_path);
        put_str(2, "\n");
        sys_exit(1);
    }
}

/* ================= driver ================= */

/* Copies the next space-separated word of args into dst; returns the new index. */
int read_word(char *args, int p, char *dst) {
    int n = 0;
    while (args[p] == ' ') {
        p = p + 1;
    }
    while (args[p] != 0 && args[p] != ' ' && n < 255) {
        dst[n] = args[p];
        n = n + 1;
        p = p + 1;
    }
    dst[n] = 0;
    return p;
}

int main() {
    char args[ARGS_SIZE];
    char word[256];
    int p = 0;
    int start;
    int stub_call;
    mem_zero(args, ARGS_SIZE);
    sys_getargs_n(args, ARGS_SIZE);
    in_path[0] = 0;
    str_copy(out_path, "a.out");
    for (;;) {
        while (args[p] == ' ') {
            p = p + 1;
        }
        if (args[p] == 0) {
            break;
        }
        p = read_word(args, p, word);
        if (str_eq(word, "-o")) {
            p = read_word(args, p, out_path);
        } else if (in_path[0] == 0) {
            str_copy(in_path, word);
        } else {
            put_str(2, "cc: unexpected argument\n");
            return 1;
        }
    }
    if (in_path[0] == 0) {
        put_str(2, "usage: cc input.c [-o output]\n");
        return 1;
    }
    start = load_source(in_path);
    if (start < 0) {
        put_str(2, "cc: cannot read ");
        put_str(2, in_path);
        put_str(2, "\n");
        return 1;
    }
    cur = loaded_start;
    src_end = loaded_end;
    line = 1;
    cur_file = add_name(in_path);
    /* Startup: call main, then exit with its return value. */
    stub_call = get_fn(add_name("main"));
    emit_call(fn_label[stub_call]);
    emit2(0x89, 0xC3);
    emit_mov_eax_imm(8);
    emit2(0xCD, 0x80);
    next();
    parse_program();
    write_output();
    return 0;
}
